"""Offline release checks. Uses an ephemeral RSA key and an in-memory object store."""

import base64
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock, patch
import zipfile


run = runpy.run_path(str(Path(__file__).with_name("publish-oss.py")))["run"]
BASE = run.__globals__["BASE"]
LATEST = run.__globals__["LATEST"]
VERSION = "2.2.0"
RELEASE = f"release/{VERSION}"
ENABLED = {"GITHUB_EVENT_NAME": "push", "GITHUB_REF": f"refs/heads/{RELEASE}",
           "MIACODE_OSS_PUBLISH": "true"}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def release_tree(work):
    root = work / "output"
    (root / RELEASE).mkdir(parents=True)
    (root / LATEST).parent.mkdir(parents=True)
    private = work / "test.pem"
    subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048",
                    "-out", private], check=True, stderr=subprocess.DEVNULL)
    key = base64.b64encode(subprocess.check_output(
        ["openssl", "pkey", "-in", private, "-pubout", "-outform", "DER"]))
    entries = {}
    for suffix, platform in run.__globals__["manifest"]["PLATFORM_SUFFIXES"].items():
        name = f"MiaCode_{VERSION}{suffix}"
        (root / RELEASE / name).write_bytes(b"7z")
        entries[platform] = {"file": name, "bytes": 2, "sha256": digest(b"7z"),
                             "url": f"{BASE}/{RELEASE}/{name}"}
        if platform == "macos-arm64":
            continue
        prefix = f"{RELEASE}/updates/{platform}"
        directory = root / prefix
        (directory / "files").mkdir(parents=True)
        (directory / "files" / f"{digest(b'zip')}.zip").write_bytes(b"zip")
        inventory = f"{digest(b'app')}  app/MiaCode.exe\n".encode()
        listing = f"3 {digest(b'zip')} 3 ".encode() + inventory
        (directory / "files.txt").write_bytes(listing)
        archive = directory / (name[:-3] + ".update.zip")
        with zipfile.ZipFile(archive, "w") as full:
            full.writestr("app/.miacode-release-key", key)
            full.writestr("app/.miacode-release-version", VERSION + "\n")
            full.writestr("app/.miacode-release-files", inventory)
            full.writestr("app/MiaCode.exe", b"app")
        fields = ["MiaCode Windows revision v2", platform, VERSION, str(archive.stat().st_size),
                  digest(archive.read_bytes()), f"{BASE}/{prefix}/{archive.name}", digest(inventory),
                  "-", str(len(listing)), digest(listing), f"{BASE}/{prefix}/files.txt"]
        payload = ("\n".join(fields) + "\n").encode()
        sig = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", private], input=payload)
        (directory / "manifest.txt").write_bytes(payload + base64.b64encode(sig) + b"\n")
        entries[platform]["revisionManifest"] = f"{BASE}/{prefix}/manifest.txt"
    feed = {"schema": 1, "major": 2, "version": VERSION, "platforms": entries}
    (root / LATEST).write_text(json.dumps(feed), encoding="utf-8")
    return root, key.decode()


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root, key = release_tree(Path(tmp.name))
        self.objects = {LATEST: b'{"schema":1,"major":2,"version":"2.1.0"}'}
        self.writes = []
        self.enterContext(patch.dict(os.environ, ENABLED, MIACODE_WINDOWS_UPDATE_PUBLIC_KEY=key))
        self.saved_store = run.__globals__["OssStore"]
        self.enterContext(patch.dict(run.__globals__, OssStore=lambda: self, public_read=self.read))

    def exists(self, key):
        return key in self.objects

    def put(self, key, source):
        self.writes.append(key)
        self.objects[key] = source.read_bytes()

    def read(self, key, *, check_headers=False):
        data = self.objects[key]
        return data if key == LATEST else digest(data)

    def test_sdk_errors_preserve_object_conflicts(self):
        store = self.saved_store.__new__(self.saved_store)
        store.client = Mock()
        store.oss = Mock()
        service = Mock(status_code=404)
        wrapped = RuntimeError()
        wrapped.unwrap = lambda: service
        store.client.head_object.side_effect = wrapped
        self.assertFalse(store.exists("missing"))
        service.status_code = 403
        with self.assertRaises(RuntimeError):
            store.exists("forbidden")
        service.status_code = 409
        store.client.put_object.side_effect = wrapped
        store.put("already-uploaded", self.root / LATEST)
        self.assertTrue(store.oss.PutObjectRequest.call_args.kwargs["forbid_overwrite"])
        with self.assertRaises(RuntimeError):
            store.put(LATEST, self.root / LATEST)
        self.assertEqual(store.oss.PutObjectRequest.call_args.kwargs["cache_control"], "no-cache")

    def test_dry_run_and_gates(self):
        run(self.root, VERSION)
        for variable, invalid in (("GITHUB_REF", "refs/heads/release/2.2.0-dry-run"),
                                  ("GITHUB_EVENT_NAME", "pull_request"), ("MIACODE_OSS_PUBLISH", "")):
            with patch.dict(os.environ, {variable: invalid}), self.assertRaises(ValueError):
                run(self.root, VERSION, publish=True)
        self.assertFalse(self.writes)

    def test_resume_and_advance_once(self):
        key = next((self.root / RELEASE).glob("*.7z")).relative_to(self.root).as_posix()
        self.objects[key] = b"7z"
        run(self.root, VERSION, publish=True)
        self.assertNotIn(key, self.writes)
        self.assertEqual(self.writes[-1], LATEST)
        with self.assertRaises(ValueError):
            run(self.root, VERSION, publish=True)
        self.assertEqual(self.writes.count(LATEST), 1)

    def test_conflict_and_corruption(self):
        archive = next((self.root / RELEASE).glob("*.7z"))
        self.objects[archive.relative_to(self.root).as_posix()] = b"different"
        with self.assertRaisesRegex(ValueError, "Conflicting"):
            run(self.root, VERSION, publish=True)
        self.assertFalse(self.writes)
        next(self.root.rglob("files.txt")).write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "Checksum mismatch"):
            run(self.root, VERSION)

    def test_failed_version_upload_keeps_feed(self):
        bad = f"{RELEASE}/updates/windows-x64/manifest.txt"
        original = self.put

        def interrupted(key, source):
            if key == bad:
                raise OSError("simulated connection loss")
            original(key, source)

        with patch.object(self, "put", interrupted), self.assertRaises(OSError):
            run(self.root, VERSION, publish=True)
        self.assertNotIn(LATEST, self.writes)
        self.assertEqual(json.loads(self.objects[LATEST])["version"], "2.1.0")

    def test_concurrent_feed_change_stops_publication(self):
        original = self.put

        def concurrent_update(key, source):
            original(key, source)
            self.objects[LATEST] = b'{"schema":1,"major":2,"version":"2.1.1"}'

        with patch.object(self, "put", concurrent_update), self.assertRaisesRegex(ValueError, "feed changed"):
            run(self.root, VERSION, publish=True)
        self.assertNotIn(LATEST, self.writes)
        self.assertEqual(json.loads(self.objects[LATEST])["version"], "2.1.1")

    def test_bad_signature_rejected_before_any_upload(self):
        descriptor = self.root / RELEASE / "updates/windows-arm64/manifest.txt"
        marker = descriptor.read_bytes().splitlines()
        marker[-1] = base64.b64encode(b"bad signature")
        descriptor.write_bytes(b"\n".join(marker) + b"\n")
        with self.assertRaisesRegex(ValueError, "signature"):
            run(self.root, VERSION, publish=True)
        self.assertFalse(self.writes)

    def test_invalid_release(self):
        with patch.dict(os.environ, MIACODE_WINDOWS_UPDATE_PUBLIC_KEY="wrong"):
            with self.assertRaisesRegex(ValueError, "update key"):
                run(self.root, VERSION)
        (self.root / "unexpected").touch()
        with self.assertRaisesRegex(ValueError, "Unexpected files"):
            run(self.root, VERSION)
        self.assertFalse(self.writes)


if __name__ == "__main__":
    unittest.main()
