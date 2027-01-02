#!/usr/bin/env python3
"""Validate a generated release tree and optionally publish it to MiaCode OSS."""

import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import subprocess
from tempfile import TemporaryDirectory
import time
import urllib.request
import zipfile


manifest = runpy.run_path(str(Path(__file__).with_name("update-manifest.py")))
BASE = manifest["OSS_BASE_URL"]
LATEST = manifest["manifest_path"](2)
BUCKET = "miacode"


def require(valid, reason):
    if not valid:
        raise ValueError(reason)


def check_signature(public_key, payload, signature):
    with TemporaryDirectory() as tmp:
        key = Path(tmp) / "public.der"
        sig = Path(tmp) / "signature"
        key.write_bytes(base64.b64decode(public_key, validate=True))
        sig.write_bytes(base64.b64decode(signature, validate=True))
        check = subprocess.run(["openssl", "dgst", "-sha256", "-keyform", "DER",
                                "-verify", key, "-signature", sig], input=payload, capture_output=True)
        require(check.returncode == 0, "Invalid Windows release signature")


def validate_tree(root, version):
    """Only upload objects reached through canonical paths from the generated feed."""
    require(re.fullmatch(r"2\.\d+\.\d+", version) and manifest["parse_version"](version),
            "Expected a stable 2.x release version")
    files = {}
    for path in root.rglob("*"):
        require(not path.is_symlink(), "Symlink in release tree")
        if path.is_file():
            files[path.relative_to(root).as_posix()] = path

    planned = {}

    def include(key, size=None, digest=None):
        path = files.get(key)
        require(path and path.stat().st_size > 0, f"Missing or empty file: {key}")
        if key not in planned:
            planned[key] = manifest["sha256_of"](path)
        if size is not None:
            require(path.stat().st_size == int(size) and planned[key] == digest, f"Checksum mismatch: {key}")
        return path

    feed = include(LATEST)
    require(feed.stat().st_size <= manifest["MAX_MANIFEST_BYTES"], "Feed too large")
    data = json.loads(feed.read_bytes())
    require(data["schema"] == 1 and data["major"] == 2 and data["version"] == version
            and set(data["platforms"]) == set(manifest["PLATFORM_KEYS"]), "Incomplete or incorrect feed")
    public_key = os.environ.get("MIACODE_WINDOWS_UPDATE_PUBLIC_KEY", "").strip().encode("ascii")
    for suffix, platform in manifest["PLATFORM_SUFFIXES"].items():
        entry = data["platforms"][platform]
        name = f"MiaCode_{version}{suffix}"
        package = f"release/{version}/{name}"
        require(entry["file"] == name and entry["url"] == f"{BASE}/{package}", f"Invalid {platform} URL")
        include(package, entry["bytes"], entry["sha256"])
        if not platform.startswith("windows-"):
            continue

        directory = f"release/{version}/updates/{platform}"
        descriptor = f"{directory}/manifest.txt"
        require(entry["revisionManifest"] == f"{BASE}/{descriptor}", f"Invalid {platform} manifest URL")
        signed = include(descriptor).read_bytes()
        fields = signed.decode("ascii").splitlines()
        archive = f"{directory}/{name[:-3]}.update.zip"
        listing = f"{directory}/files.txt"
        require(len(fields) == 12 and fields[:3] == ["MiaCode Windows revision v2", platform, version]
                and fields[5] == f"{BASE}/{archive}" and fields[7] == "-" and fields[10] == f"{BASE}/{listing}",
                f"Invalid {platform} revision descriptor")
        with zipfile.ZipFile(include(archive, fields[3], fields[4])) as full:
            embedded = full.read("app/.miacode-release-key")
            public_key = public_key or embedded
            require(embedded == public_key and full.read("app/.miacode-release-version") == f"{version}\n".encode(),
                    f"Incorrect {platform} update key or version")
            inventory = full.read("app/.miacode-release-files")
        check_signature(public_key, b"".join(signed.splitlines(keepends=True)[:-1]), fields[-1])
        require(hashlib.sha256(inventory).hexdigest() == fields[6], f"Invalid {platform} inventory")
        index = include(listing, fields[8], fields[9])
        expected = []
        for line in index.read_text(encoding="utf-8").splitlines():
            metadata, filename = line.split("  ", 1)
            size, digest, _, original = metadata.split()
            require(re.fullmatch("[a-f0-9]{64}", digest), f"Invalid {platform} object name")
            include(f"{directory}/files/{digest}.zip", size, digest)
            expected.append(f"{original}  {filename}\n")
        require(expected and "".join(expected).encode() == inventory, f"Incomplete {platform} file list")
    require(files.keys() == planned.keys(), "Unexpected files in release tree")
    return planned


def status_code(error):
    # SDK OperationError wraps the HTTP status in a ServiceError.
    if hasattr(error, "unwrap"):
        error = error.unwrap()
    return getattr(error, "status_code", None)


class OssStore:
    """All remote writes are confined to put(). The SDK retries transient failures."""

    def __init__(self):
        import alibabacloud_oss_v2 as oss

        self.oss = oss
        cfg = oss.config.load_default()
        cfg.region = "cn-beijing"
        cfg.retry_max_attempts = 3
        cfg.credentials_provider = oss.credentials.StaticCredentialsProvider(
            access_key_id=os.environ["ALIBABA_CLOUD_ACCESS_KEY_ID"],
            access_key_secret=os.environ["ALIBABA_CLOUD_ACCESS_KEY_SECRET"],
            security_token=os.environ["ALIBABA_CLOUD_SECURITY_TOKEN"])
        self.client = oss.Client(cfg)

    def exists(self, key):
        try:
            response = self.client.head_object(self.oss.HeadObjectRequest(bucket=BUCKET, key=key))
            require(response.status_code == 200, "Unexpected HEAD status")
            return True
        except Exception as exc:
            if status_code(exc) == 404:
                return False
            raise

    def put(self, key, source):
        options = ({"content_type": "application/json", "cache_control": "no-cache"}
                   if key == LATEST else {"forbid_overwrite": True})
        with source.open("rb") as stream:
            try:
                self.client.put_object(self.oss.PutObjectRequest(
                    bucket=BUCKET, key=key, body=stream, **options))
            except Exception as exc:
                # A retried upload may already have succeeded. Public readback still has to match.
                if key == LATEST or status_code(exc) != 409:
                    raise


def public_read(key, *, check_headers=False):
    """Check the same anonymous HTTPS endpoint used by the applications."""
    url = f"{BASE}/{key}"
    for attempt in range(3):
        try:
            request = urllib.request.Request(url, headers={"Cache-Control": "no-cache"})
            with urllib.request.urlopen(request, timeout=45) as response:
                require(response.status == 200 and response.url == url, f"Unexpected response: {key}")
                if key != LATEST:
                    return hashlib.file_digest(response, "sha256").hexdigest()
                if check_headers:
                    require(response.headers.get_content_type() == "application/json"
                            and response.headers.get("Cache-Control") == "no-cache", "Wrong feed headers")
                return response.read(manifest["MAX_MANIFEST_BYTES"] + 1)
        except OSError:
            if attempt == 2:
                raise
            time.sleep(2 ** attempt)


def baseline(store, version):
    require(store.exists(LATEST), "Signed HEAD failed or live feed is missing")
    raw = public_read(LATEST)
    require(len(raw) <= manifest["MAX_MANIFEST_BYTES"], "Live feed too large")
    feed = json.loads(raw)
    current = manifest["parse_version"](feed["version"])
    require(feed["major"] == 2 and feed["schema"] == 1 and current and current[0] == 2
            and manifest["compare_versions"](current, manifest["parse_version"](version)) < 0,
            "Invalid or non-increasing live version")
    return raw


def run(root, version, publish=False):
    if publish:
        require(os.getenv("GITHUB_EVENT_NAME") == "push"
                and os.getenv("GITHUB_REF") == f"refs/heads/release/{version}"
                and os.getenv("MIACODE_OSS_PUBLISH") == "true", "Live publication is disabled")
    planned = validate_tree(root, version)
    feed_digest = planned.pop(LATEST)
    store = OssStore()
    previous = baseline(store, version)
    total = sum((root / key).stat().st_size for key in planned)
    print(f"Signed HEAD {LATEST}: HTTP 200. Ready: {version}, 3 platforms, 2 signed manifests, "
          f"{len(planned)} versioned objects ({total} bytes)", flush=True)
    if not publish:
        print(f"DRY RUN: no writes. Would upload release/{version}/ and then {LATEST}")
        return

    def verify(key):
        require(public_read(key) == planned[key], f"Conflicting or damaged object: {key}")

    def missing(key):
        if not store.exists(key):
            return True
        verify(key)
        return False

    def upload(key):
        store.put(key, root / key)
        verify(key)

    # Check all existing objects before extending a partial release.
    with ThreadPoolExecutor(max_workers=8) as pool:
        pending = [key for key, absent in zip(planned, pool.map(missing, planned)) if absent]
        print(f"Uploading {len(pending)} objects, reusing {len(planned) - len(pending)}", flush=True)
        list(pool.map(upload, pending))

    # All release workflows share a concurrency group. Also detect external changes.
    require(baseline(store, version) == previous, "The live feed changed during upload")
    store.put(LATEST, root / LATEST)
    require(hashlib.sha256(public_read(LATEST, check_headers=True)).hexdigest() == feed_digest,
            "Published feed differs from the local feed")
    print(f"Verified publication of {version}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--publish", action="store_true")
    args = parser.parse_args()
    try:
        run(args.directory, args.version, args.publish)
    except Exception as error:
        # Never emit SDK request headers or credential values in CI.
        reason = str(error) if type(error) is ValueError else type(error).__name__
        raise SystemExit(f"OSS release failed: {reason} (HTTP {status_code(error) or '-'})") from None
