"""Offline x64 release rehearsal. Uses a disposable key and a tiny editor stand-in."""

import base64
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
import zipfile


ROOT = Path(__file__).resolve().parents[2]
RELEASE = ROOT / "scripts/release/update-manifest.py"
CACHE = Path(os.environ["LOCALAPPDATA"]) / "MiaCode/updates/v2"
BASE = "2.2.0"

# A successful first frame signals the updater. The failure fixture exits without
# a signal. Normal launches report the actual version selected by the launcher.
STUB = r"""
#include <windows.h>
#include <filesystem>
#include <fstream>
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    wchar_t exe[32768]{}, event[256]{};
    GetModuleFileNameW(nullptr, exe, 32768);
    const auto app = std::filesystem::path(exe).parent_path();
    std::ifstream input(app / L".miacode-release-version");
    std::string version;
    std::getline(input, version);
    if (GetEnvironmentVariableW(L"MIACODE_UPDATE_READY", event, 256)) {
        if (std::filesystem::exists(app / L"fail.txt")) return 1;
        HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, event);
        if (!ready || !SetEvent(ready)) return 2;
        CloseHandle(ready);
        for (int n=0; n<150 && !std::filesystem::exists(app.parent_path() / L"manifest.ok"); ++n)
            Sleep(20);
    }
    std::ofstream out("observed.txt", std::ios::binary);
    const auto location = app.parent_path().u8string();
    out << version << "\n" << reinterpret_cast<const char*>(location.c_str());
    return 0;
}
"""


def run(*args, expect=0, **kwargs):
    result = subprocess.run([str(arg) for arg in args], timeout=90, **kwargs)
    if result.returncode != expect:
        raise RuntimeError(f"{args[0]} {args[1]} exited {result.returncode}, expected {expect}")


def build(work, key):
    msvc = runpy.run_path(str(ROOT / "scripts/build/package.py"))["msvc_env"]("x64")
    env = {key.upper(): value for key, value in msvc.items()}
    compiler = shutil.which("cl.exe", path=env["PATH"])
    if not compiler:
        raise RuntimeError("Visual Studio with x64 C++ build tools is required")
    src = ROOT / "src/wrapper"
    miniz = ROOT / "third_party/miniz"
    (work / "stub.cpp").write_text(STUB, encoding="utf-8")
    options = [compiler, "/nologo", "/O2", "/MT", "/std:c++20", "/utf-8", "/EHsc"]
    run(*options, "/c", f'/DMIACODE_WINDOWS_UPDATE_PUBLIC_KEY="{key}"', f"/I{miniz}", f"/I{src.parent}",
        src / "WindowsRevisions.cpp", src / "MiaCodeUpdater.cpp", src / "MiaCodeLauncher.cpp",
        "stub.cpp", cwd=work, env=env)
    run(compiler, "/nologo", "/O2", "/MT", "/c", miniz / "miniz.c", cwd=work, env=env)
    for exe, objects in [("MiaCode", ["MiaCodeLauncher.obj", "WindowsRevisions.obj"]),
                         ("MiaCodeUpdater", ["MiaCodeUpdater.obj", "WindowsRevisions.obj", "miniz.obj"]),
                         ("editor", ["stub.obj"])]:
        run(*options, *objects, f"/Fe{exe}.exe", "/link", "/SUBSYSTEM:WINDOWS", "user32.lib",
            "bcrypt.lib", "crypt32.lib", "shell32.lib", "advapi32.lib", "ole32.lib", "uuid.lib",
            cwd=work, env=env)


def package(work, version, shared, fail=False):
    folder = work / version / f"MiaCode_{version}_win_x64"
    app = folder / "app"
    app.mkdir(parents=True)
    shutil.copyfile(work / "editor.exe", app / "MiaCode.exe")
    for name in ("MiaCode.exe", "MiaCodeUpdater.exe"):
        shutil.copyfile(work / name, folder / name)
    (app / "stable.bin").write_bytes(shared)
    (app / "changing.txt").write_text("changed" if version == "2.2.2" else "original")
    if version == BASE:
        (app / "retired.txt").write_text("removed")
    if fail:
        (app / "fail.txt").touch()
    run(sys.executable, RELEASE, "prepare-windows", "--directory", folder, "--version", version,
        "--public-key", work / "public.txt", "--zip")
    # generate only needs the archive name and digest for the manual browser entry.
    (folder.parent / (folder.name + ".7z")).write_bytes(b"manual download fixture")
    return folder


def publish(work, version, shared, fail=False, patch=True):
    folder = package(work, version, shared, fail)
    oss = work / "oss"
    run(sys.executable, RELEASE, "generate", "--packages", folder.parent, "--out", oss,
        "--base-url", "https://example.invalid", "--current-version", BASE,
        "--allow-partial", "--released-at", "2026-01-01", "--version", version,
        "--windows-signing-key", work / "test.pem",
        *(["--windows-base", work / BASE] if patch else []), stdout=subprocess.DEVNULL)
    latest = json.loads((oss / "update/2/latest.json").read_text(encoding="utf-8"))
    entry = latest["platforms"]["windows-x64"]
    assert latest["version"] == version and entry["url"].endswith(".7z")
    manifest = oss / entry["revisionManifest"].removeprefix("https://example.invalid/")
    if patch:
        with zipfile.ZipFile(next(manifest.parent.glob("*.patch.zip"))) as archive:
            assert "app/stable.bin" not in archive.namelist()
            assert "app/.miacode-release-files" in archive.namelist()
    return manifest.parent


def observe(work, version):
    observed = work / "observed.txt"
    for _ in range(200):
        if observed.exists():
            lines = observed.read_text(encoding="utf-8").splitlines()
            if len(lines) == 2:
                assert lines[0] == version, (lines, version)
                observed.unlink()
                return Path(lines[1])
        time.sleep(0.05)
    raise RuntimeError(f"Missing launch receipt for {version}")


def rehearse(work):
    run("openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048",
        "-out", work / "test.pem", stderr=subprocess.DEVNULL)
    key = base64.b64encode(subprocess.check_output(
        ["openssl", "pkey", "-in", str(work / "test.pem"), "-pubout", "-outform", "DER"])).decode()
    (work / "public.txt").write_text(key, encoding="ascii")
    build(work, key)
    shared = os.urandom(128 * 1024)
    root = package(work, BASE, shared)
    updater = root / "MiaCodeUpdater.exe"
    launcher = root / "MiaCode.exe"
    (root / "app/local-note.txt").write_text("preserve")
    (root / "app/shortcuts.json").write_text("original")
    prior = publish(work, "2.2.1", shared)
    initial = publish(work, "2.2.2", shared)
    normal = publish(work, "2.3.0", shared)
    broken = publish(work, "2.4.0", shared, fail=True, patch=False)
    (work / "test.pem").unlink()

    def launch(version):
        run(launcher, "--debug", cwd=work)
        return observe(work, version)

    def apply(release, version, *, corrupt_base=False, patch=True):
        with TemporaryDirectory(prefix="task-", dir=CACHE) as temporary:
            task = Path(temporary)
            manifest = task / "manifest.txt"
            archive = task / "package.zip"
            manifest.write_bytes((release / "manifest.txt").read_bytes().replace(b"https:", b"http:"))
            run(updater, "--verify-manifest", task, expect=1)
            shutil.copyfile(release / "manifest.txt", manifest)
            run(updater, "--verify-manifest", task, expect=10 if patch else 0)
            if patch:
                archive.write_bytes(b"bad zip")
                run(updater, "--prepare-patch", task, expect=1)
                shutil.copyfile(next(release.glob("*.patch.zip")), archive)
                if corrupt_base:
                    stable = root / "app/stable.bin"
                    stable.write_bytes(b"wrong base")
                    run(updater, "--prepare-patch", task, expect=1)
                    stable.write_bytes(shared)
                else:
                    run(updater, "--prepare-patch", task)
            if not patch or corrupt_base:
                shutil.copyfile(next(release.glob("*.update.zip")), archive)
                run(updater, "--prepare", task)
            assert not (task / "revision/app/retired.txt").exists()
            response = subprocess.run([updater, "--install", task, "0"], cwd=work, capture_output=True, timeout=45)
            if response.stderr:
                print(response.stderr.decode(errors="replace"))
            response.check_returncode()
            return observe(work, version)

    CACHE.mkdir(parents=True, exist_ok=True)
    assert launch(BASE) == root
    oldest = apply(prior, "2.2.1")
    first = apply(initial, "2.2.2")
    assert (first / "app/changing.txt").read_text() == "changed"
    assert launch("2.2.2") == first
    shortcuts = first.parent / "state/shortcuts.json"
    assert shortcuts.read_text() == "original"
    shortcuts.write_text("edited")
    print("PASS: signed cumulative patch, skipped version, tamper rejection, restart")
    second = apply(normal, "2.3.0", corrupt_base=True)
    assert not oldest.exists(), "retired third revision was not removed"
    assert (second / "app/changing.txt").read_text() == "original"
    assert (second / "app/stable.bin").read_bytes() == shared
    assert launch("2.3.0") == second
    print("PASS: invalid local dependency rejected, full recovery, target file restoration, history cleanup")
    assert apply(broken, "2.3.0", patch=False) == second
    assert launch("2.3.0") == second
    (second / "manifest.ok").rename(second / "manifest.trial")
    assert launch("2.2.2") == first
    (second / "manifest.trial").rename(second / "manifest.ok")
    (second / "app/stable.bin").write_bytes(b"damage")
    assert launch("2.2.2") == first
    (first / "manifest.ok").write_bytes(b"bad signature")
    assert launch(BASE) == root
    assert (root / "app/local-note.txt").read_text() == "preserve"
    assert (root / "app/retired.txt").exists()
    assert shortcuts.read_text() == "edited"
    print("PASS: early exit, interrupted trial, corrupt cache, historical and portable fallback")
    for directory in (first, second):
        if directory.resolve().parent.parent != CACHE.resolve() or not directory.name.startswith("rev-"):
            raise RuntimeError("Unexpected test cache directory")
        shutil.rmtree(directory)
    (first.parent / "install.lock").unlink()
    shortcuts.unlink()
    shortcuts.parent.rmdir()
    first.parent.rmdir()


if __name__ == "__main__":
    with TemporaryDirectory(prefix="MiaCode update QA ") as temp:
        rehearse(Path(temp))
