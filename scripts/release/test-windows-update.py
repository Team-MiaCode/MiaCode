"""Offline x64 release rehearsal. Uses a disposable key and a tiny editor stand-in."""

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import time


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
    run(*options, "/c", "/DMIACODE_WINDOWS_UPDATES", f'/DMIACODE_WINDOWS_UPDATE_PUBLIC_KEY="{key}"',
        f"/I{miniz}", f"/I{src.parent}",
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
    (app / "changing.txt").write_text("modified" if version == "2.2.2" else "original")
    if version == "2.3.0":
        for name in ("new.txt", "副本 1.txt"):
            (app / name).write_bytes(b"new content")
        (app / "empty.txt").touch()
    if version == BASE:
        (app / "retired.txt").write_text("removed")
    if fail:
        (app / "fail.txt").touch()
    run(sys.executable, RELEASE, "prepare-windows", "--directory", folder, "--version", version,
        "--public-key", work / "public.txt", "--zip")
    # generate only needs the archive name and digest for the manual browser entry.
    (folder.parent / (folder.name + ".7z")).write_bytes(b"manual download fixture")
    return folder


def publish(work, version, shared, fail=False, full_only=False):
    folder = package(work, version, shared, fail)
    oss = work / "oss"
    run(sys.executable, RELEASE, "generate", "--packages", folder.parent, "--out", oss,
        "--base-url", "https://example.invalid", "--current-version", BASE,
        "--allow-partial", "--released-at", "2026-01-01", "--version", version,
        "--windows-signing-key", work / "test.pem",
        *(["--windows-full-only"] if full_only else []), stdout=subprocess.DEVNULL)
    latest = json.loads((oss / "update/2/latest.json").read_text(encoding="utf-8"))
    entry = latest["platforms"]["windows-x64"]
    assert latest["version"] == version and entry["url"].endswith(".7z")
    manifest = oss / entry["revisionManifest"].removeprefix("https://example.invalid/")
    assert (manifest.parent / "files.txt").is_file() == (not full_only)
    return manifest.parent


def download_files(release, task, updater, source):
    listing = task / "files.txt"
    listing.write_bytes(b"damaged")
    run(updater, "--plan-files", task, source, expect=1)
    shutil.copyfile(release / "files.txt", listing)
    run(updater, "--plan-files", task, source)
    requested = set()
    for line in (task / "plan.txt").read_text().splitlines():
        size, digest = line.split()
        assert digest not in requested
        requested.add(digest)
        name = digest + ".zip"
        obj = release / "files" / name
        assert obj.stat().st_size == int(size)
        shutil.copyfile(obj, task / name)
    expected = set()
    for line in listing.read_text(encoding="utf-8").splitlines():
        metadata, name = line.split("  ", 1)
        _, packed, _, original = metadata.split()
        path = source / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != original:
            expected.add(packed)
    assert requested == expected and requested
    return requested


def check_jump(work, start, release):
    root = work / start / f"MiaCode_{start}_win_x64"
    updater = root / "MiaCodeUpdater.exe"
    with TemporaryDirectory(prefix="task-", dir=CACHE) as temporary:
        task = Path(temporary)
        shutil.copyfile(release / "manifest.txt", task / "manifest.txt")
        run(updater, "--verify-manifest", task, expect=11)
        requested = download_files(release, task, updater, root)
        run(updater, "--prepare-files", task, root)
        app = task / "revision/app"
        assert (app / ".miacode-release-version").read_text().strip() == "2.3.0"
        assert not (app / "retired.txt").exists() and (app / "changing.txt").read_text() == "original"
        assert (app / "副本 1.txt").read_bytes() == (app / "new.txt").read_bytes() == b"new content"
        assert (app / "empty.txt").stat().st_size == 0
        print(f"PASS: {start} -> 2.3.0, {len(requested)} distinct changed objects, no full ZIP")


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


def rehearse(work, nightly_launcher=None):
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
    broken = publish(work, "2.4.0", shared, fail=True, full_only=True)
    later = publish(work, "2.5.0", shared)
    (work / "test.pem").unlink()

    def launch(version):
        run(launcher, "--debug", cwd=work)
        return observe(work, version)

    def apply(release, version, source, *, corrupt=False, full_only=False):
        with TemporaryDirectory(prefix="task-", dir=CACHE) as temporary:
            task = Path(temporary)
            manifest = task / "manifest.txt"
            archive = task / "package.zip"
            manifest.write_bytes((release / "manifest.txt").read_bytes().replace(b"https:", b"http:"))
            run(updater, "--verify-manifest", task, expect=1)
            shutil.copyfile(release / "manifest.txt", manifest)
            run(updater, "--verify-manifest", task, expect=0 if full_only else 11)
            if not full_only:
                requested = download_files(release, task, updater, source)
                if corrupt:
                    (task / (next(iter(requested)) + ".zip")).write_bytes(b"bad zip")
                run(updater, "--prepare-files", task, source, expect=1 if corrupt else 0)
            if full_only or corrupt:
                shutil.copyfile(next(release.glob("*.update.zip")), archive)
                run(updater, "--prepare", task)
            assert not (task / "revision/app/retired.txt").exists()
            response = subprocess.run([updater, "--install", task, "0"], cwd=work, capture_output=True, timeout=45)
            if response.stderr:
                print(response.stderr.decode(errors="replace"))
            response.check_returncode()
            return observe(work, version)

    CACHE.mkdir(parents=True, exist_ok=True)
    for start in (BASE, "2.2.1", "2.2.2"):
        check_jump(work, start, normal)
    assert launch(BASE) == root
    oldest = apply(prior, "2.2.1", root)
    first = apply(initial, "2.2.2", oldest)
    assert (first / "app/changing.txt").read_text() == "modified"
    assert launch("2.2.2") == first
    if nightly_launcher:
        # Both launchers see the same portable editor, metadata and confirmed cache.
        nightly = root / "Nightly.exe"
        shutil.copyfile(nightly_launcher, nightly)
        run(nightly, cwd=work, env=dict(os.environ, MIACODE_SKIP_PREFLIGHT="1"))
        assert observe(work, BASE) == root
        assert launch("2.2.2") == first
        print("PASS: Nightly ignores the confirmed revision and leaves it available to Release")
    shortcuts = first.parent / "state/shortcuts.json"
    assert shortcuts.read_text() == "original"
    shortcuts.write_text("edited")
    print("PASS: signed file update, reuse of confirmed revision, tamper rejection, restart")
    second = apply(normal, "2.3.0", first, corrupt=True)
    assert not oldest.exists(), "retired third revision was not removed"
    assert (second / "app/changing.txt").read_text() == "original"
    assert (second / "app/stable.bin").read_bytes() == shared
    assert launch("2.3.0") == second
    print("PASS: invalid object rejected, full recovery, target file restoration, history cleanup")
    assert apply(broken, "2.3.0", second, full_only=True) == second
    assert launch("2.3.0") == second
    with TemporaryDirectory(prefix="task-", dir=CACHE) as temporary:
        task = Path(temporary)
        shutil.copyfile(later / "manifest.txt", task / "manifest.txt")
        requested = download_files(later, task, updater, second)
        assert len(requested) == 1, "only the version marker changed after full recovery"
        run(updater, "--prepare-files", task, second)
        assert not (task / "revision/app/new.txt").exists()
        print("PASS: 2.3.0 full recovery -> 2.5.0 file update using the confirmed tree")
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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nightly-launcher", type=Path, help="also test the built Windows Nightly launcher")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="MiaCode update QA ") as temp:
        rehearse(Path(temp), args.nightly_launcher)
