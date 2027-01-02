# Release Checklist

## Version

- [ ] Update `MIACODE_VERSION_MAJOR`, `MIACODE_VERSION_MINOR`, `MIACODE_VERSION_PATCH`, and `MIACODE_VERSION_PRERELEASE` in [CMakeLists.txt](../../CMakeLists.txt).
- [ ] Confirm the About dialog and package filename use the same version.
- [ ] Add release notes to [CHANGELOG.md](../../CHANGELOG.md).

## Clean Build

- [ ] Start from a clean clone or a clean working tree.
- [ ] Confirm required Qt modules are available: `Core`, `Gui`, `Widgets`, `OpenGL`, `Qml`, `Quick`, `Multimedia`.
- [ ] Confirm FFmpeg runtime/dev SDK provisioning scripts still point at the intended versions.

## Windows Package

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build\build-win.ps1 -Toolchain msvc -BuildDir build-msvc              # x64
powershell -ExecutionPolicy Bypass -File .\scripts\build\build-win.ps1 -Toolchain msvc-arm64 -BuildDir build-msvc-arm64 # arm64
```

- [ ] Confirm the toolchain data file (`scripts/build/windows-toolchain.psd1`) still
      points at the intended Qt version, FFmpeg component versions and package contents.
- [ ] Verify `dist/MiaCode_<version>_win_x64` and `dist/MiaCode_<version>_win_arm64`.
- [ ] Verify `dist/MiaCode_<version>_win_x64.7z` and `dist/MiaCode_<version>_win_arm64.7z`.
- [ ] Launch the packaged app from `dist/`, not from the build tree.
- [ ] Confirm the arm64 package starts on a machine without the VC++ runtime installed
      (the redistributable DLLs ship inside `app\`).
- [ ] Test opening a sample chart, preview playback, video background decode, SFX playback, and export.

## Checksums

Generate checksums for uploaded artifacts:

```powershell
Get-FileHash .\dist\MiaCode_*_win_x64.7z, .\dist\MiaCode_*_win_arm64.7z -Algorithm SHA256
```

```bash
shasum -a 256 dist/*.zip
```

## License And Notices

- [ ] Review [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md).
- [ ] Confirm package contents match the non-commercial distribution notes.
- [ ] Confirm BASS files are present only in the intended non-commercial release package.
- [ ] Confirm FFmpeg build flags and license notes match the packaged binaries.

## Distribution Channels

[package.yml](../../.github/workflows/package.yml) is the **Nightly** workflow. Branch
pushes and manual runs build Nightly packages. It also exposes the shared build used
by [release.yml](../../.github/workflows/release.yml).

Manually dispatch the **Release** workflow to build all three platforms with
`channel: release`. Actions retains the `.7z` packages and Windows update ZIPs
for 14 days. Before packaging, CI checks the version in
`CMakeLists.txt` against the release branch name, the selected tag, or the
`expected_version` input when manually building from another branch. Website
publication uses the OSS procedure below.

Both channels use Release compiler optimization. The About dialog displays the
embedded distribution channel, independently of the compiler configuration and version
prerelease suffix.

Local CMake configurations default to `MIACODE_RELEASE_CHANNEL=nightly`. For a Release
package, configure with `-DMIACODE_RELEASE_CHANNEL=release` and build with
`--config Release`. The packaging entry scripts accept the environment variable
`MIACODE_RELEASE_CHANNEL=release`; Windows standalone packaging reads the channel from
`generated/AppVersion.h`. Nightly package names contain `_nightly`; Release names use
`MiaCode_<version>_<os>_<arch>.7z`.

- [ ] Confirm the selected ref carries the intended version in `CMakeLists.txt`.
- [ ] Add the `## <version>` section to `CHANGELOG.md` for the manifest's `zh_CN` notes.
- [ ] Build release packages and download the three platform artifacts.
- [ ] Check out the exact commit that built the release artifacts. Before tagging it,
      run `python scripts/release/update-manifest.py verify --tag <version>`.
- [ ] Publish the packages and update manifest through the OSS procedure below.

## Update Manifest

The in-app update check reads one fixed URL per major version:

```
https://miacode.oss-cn-beijing.aliyuncs.com/update/<major>/latest.json
```

Both channels check the same feed for their major version. The status bar and
browser download remain available in Nightly. Only Windows Release builds can
install an update or launch a cached revision. A Nightly launcher always starts
its bundled editor. The package filename and the compiler optimization level
do not select the update channel.

- [ ] A Windows Nightly artifact contains only the portable `.7z`. Check that
      `MiaCodeUpdater.exe` and `app/.miacode-release-*` are absent even when
      reusing a Release build directory with a public key.
- [ ] With a newer signed release in the feed, Nightly still offers the browser
      download. A configured Windows Release also offers one-click installation.
      Only Release-channel packages are published to this feed.

The client accepts `schema` 1 and ignores anything higher. It requires `schema`, `major`
and `version` to be whole numbers / a parseable semver, and a `platforms` entry for its
own key that is an object carrying a non-empty `file` and an **https** `url`. Anything
else is treated as "nothing to offer", so a malformed manifest is silently inert rather
than loud. The update dialog shows the notes in-app; its download button opens the
platform `url` in the browser.

```json
{
  "schema": 1,
  "major": 2,
  "version": "2.1.0",
  "releasedAt": "2026-09-20",
  "mandatory": false,
  "notes": { "zh_CN": "...", "en_US": "..." },
  "platforms": {
    "macos-arm64":   { "file": "...7z", "bytes": 0, "sha256": "...", "url": "https://..." },
    "windows-x64":   { "file": "...7z", "bytes": 0, "sha256": "...", "url": "https://..." },
    "windows-arm64": { "file": "...7z", "bytes": 0, "sha256": "...", "url": "https://..." }
  }
}
```

Platform keys must match `.github/workflows/package.yml`'s matrix exactly
(`macos-arm64`, `windows-x64`, `windows-arm64`); a key the client cannot match reads as
"no package for this platform".

### Publishing a version

For Windows one-click updates, use the signed command in
[Windows one-click updates](#windows-one-click-updates) in place of step 2.
The unsigned example below offers browser downloads only.

1. Download the **Release** workflow artifacts, or build locally with
   `MIACODE_RELEASE_CHANNEL=release` (see [Distribution Channels](#distribution-channels)).
   Packages carry the release name `MiaCode_<version>_<os>_<arch>.7z`.
2. Lay out the upload with
   [scripts/release/update-manifest.py](../../scripts/release/update-manifest.py):

   ```bash
   python3 scripts/release/update-manifest.py generate \
     --packages dist --out dist/oss \
     --released-at "$(date -u +%F)" --changelog CHANGELOG.md --allow-partial
   ```

   The version defaults to the one CMakeLists.txt builds. The output mirrors the bucket
   root, and size and hash are computed from the archives copied next to the manifest:

   ```
   dist/oss/release/<version>/MiaCode_<version>_<os>_<arch>.7z
   dist/oss/update/<major>/latest.json
   ```

3. Upload `dist/oss/` to the bucket root, **packages first, manifest last**, so a client
   never reads a manifest whose package is not there yet. Archives under
   `release/<version>/` are never overwritten.
4. Set the HTTP headers of `update/<major>/latest.json` (OSS console → the object →
   设置文件元数据 / file metadata) after **every** upload of it, since an overwrite may
   drop them:
   - `Content-Type`: `application/json`
   - `Cache-Control`: `no-cache`, so a CDN or proxy never serves a stale manifest
   - leave the rest empty. The default OSS domain still answers
     `Content-Disposition: attachment`, which the client ignores.
5. Check the live manifest:

   ```bash
   curl -sI https://miacode.oss-cn-beijing.aliyuncs.com/update/2/latest.json
   ```

   It must answer `200` with `Cache-Control: no-cache`, and the body must match
   `dist/oss/update/<major>/latest.json`.

**The manifest only ever moves forward**, because a client has no way to downgrade:
`generate` reads the live manifest and refuses a version that does not outrank it (pass
`--current-version` to supply it yourself). A missing manifest (HTTP 404) counts as
nothing published; any other read failure stops the run. It also refuses nightly-named
archives, archives of another version, and a manifest past the 64 KiB the client
accepts. Leave out `--allow-partial` when every platform is expected.

`python3 scripts/release/update-manifest.py selfcheck` asserts the version rules against
the same cases as `src/tools/update/UpdateVersionSpec.cpp`; run it after touching either
side, since the C++ and Python comparisons are separate implementations.

### Windows one-click updates

The Windows Release portable `.7z` carries a stable launcher and updater. Install the new
portable build once, keep its directory in place and start the top-level
`MiaCode.exe` as a normal user. An older v2 helper still understands the signed
full ZIP, but using per-file downloads requires a portable build with the new
helper. Replacing the pinned key also requires a new portable build.

1. Set the GitHub Actions repository variable `MIACODE_WINDOWS_UPDATE_PUBLIC_KEY`
   to the single-line Base64 DER SubjectPublicKeyInfo of the RSA release key.
   Pass the same value locally with `-DMIACODE_WINDOWS_UPDATE_PUBLIC_KEY=<value>`.
   Keep the private PEM and its backup outside the checkout and OSS. Reuse the key
   for each release. Authenticode for the helper is independent and optional
   (`-UpdaterCertificateThumbprint` on `package-win.ps1`).
2. For **every** stable numeric version, run the **Release** workflow on the
   matching commit. Download and extract the Actions artifacts into a fresh
   `dist/packages` directory, keeping each Windows `.7z` and `.update.zip` side by
   side. Keep the macOS `.7z` if publishing all platforms. Only the new version
   is needed. There is no baseline archive or patch chain.
3. On the signing machine, use the checkout that built the packages. This example
   assumes the signing key is in the local deployment directory.

   ```powershell
   $version = python scripts/release/update-manifest.py version
   python scripts/release/update-manifest.py generate `
     --packages dist/packages --out "dist/oss-$version" `
     --released-at (Get-Date -Format yyyy-MM-dd) --changelog CHANGELOG.md `
     --windows-signing-key "$env:LOCALAPPDATA\MiaCode-Deploy\signing\release.pem"
   ```

   Use a fresh output directory. Add `--allow-partial` only when deliberately
   omitting platforms. Their entries will be absent from the new feed.
   Use `--windows-full-only` with the signing key to offer a signed full update
   without individual objects. Omitting the signing key produces manual links only.

4. Upload the **contents** of the output directory, preserving the paths below.
   Repeat the update subtree for each Windows architecture. Upload the entire
   version directory first. Verify public HTTPS GETs and exact bytes, then
   publish `latest.json` last with the cache settings above. Keep historical
   version directories immutable. Publish a higher version to correct a release.

   ```text
   release/<version>/
     MiaCode_<version>_win_x64.7z
     updates/windows-x64/
       manifest.txt
       MiaCode_<version>_win_x64.update.zip
       files.txt
       files/<compressed-sha256>.zip
   update/<major>/latest.json
   ```

The signed v2 manifest authenticates the architecture, target version, full ZIP,
installed inventory hash and file list. The file list gives compressed size and
SHA-256, original size and SHA-256, and the relative path. Each distinct file
has one ZIP containing a member named `payload`. Keep the `files/` folder next
to `files.txt`. Ordinary static HTTPS downloads suffice.

The native helper hashes files in the **running** portable or confirmed version.
Missing and changed content is downloaded once per digest. Unchanged files are
copied into a fresh tree. Removed files are left behind. When the missing objects
and index would cost at least as much as the full ZIP, or the list, download or
assembly fails, the client uses the full ZIP once. A bad manifest signature stops
the update. The assembled tree must match the same authenticated inventory on
either path.

Each installation has a cache under `%LOCALAPPDATA%\MiaCode\updates\v2`, keyed by
portable path, original version and public key. Budget space for the new tree,
its download and two confirmed revisions. The editor signals readiness after the
first main-window frame. Only then is `manifest.trial` promoted to `manifest.ok`.
An unconfirmed trial never replaces the last good version. The launcher verifies
confirmed revisions newest first and can always return to the portable copy.
Elevated launches use the portable copy only.

Run `python scripts/release/test-windows-update.py` on a normal x64 Windows
account with MSVC and OpenSSL. Add `--nightly-launcher <path-to-nightly-MiaCodeLauncher.exe>`
to check that Nightly bypasses a confirmed Release revision in the same directory.
The test signs fixtures with a disposable key and
exercises independent portable versions, cached revisions, corrupt downloads,
full recovery and rollback using a small stand-in editor. Before rollout, also
check the live feed, read-only installation, cancelled unsaved-chart prompt and
real first-frame confirmation on each architecture.
