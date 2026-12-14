# FFmpeg distribution

MiaCode keeps preview decoding and video export in separate license domains.

## Preview SDK

QtAVPlayer links the project FFmpeg SDK dynamically on every desktop platform.
Linux uses the same layout as Windows/macOS; the host FFmpeg through pkg-config
is only a fallback for development machines without the provisioned SDK.

| Target | SDK | Runtime |
|---|---|---|
| Windows x64 | source-built FFmpeg 8.1.2 decode profile | six trimmed `av*.dll` files |
| Windows arm64 | pinned BtbN FFmpeg 8.1 LGPL shared build | six `av*.dll` files |
| macOS arm64 | source-built FFmpeg 8.1.2 LGPL profile | six arm64 `dylib` files |
| Linux x64 | source-built FFmpeg 7.1.1 LGPL decode profile | six `libav*.so` files |
| Linux arm64 | source-built FFmpeg 7.1.1 LGPL decode profile | six arm64 `libav*.so` files |

The preview SDK enables LGPL components, file playback and the platform hardware
decoder. `avdevice` and `postproc` stay outside the package. Windows x64 uses
`scripts/ffmpeg/trim/trim-allowlist.psd1` to keep
the runtime near the existing 15–20 MB target. Linux x64/arm64 use the component list
in `scripts/ffmpeg/linux-ffmpeg-config.sh` and the same decoding profile so the
six libraries stay around 9 MB instead of linking the distribution FFmpeg
(Ubuntu's `libavcodec-dev` is self-contained but its librsvg/x265/codec2/flite
dependency chain is ~180 MB). The macOS build uses `--disable-autodetect` and
produces an arm64-only SDK.

Provisioning commands:

```powershell
scripts\ffmpeg\trim\build-trimmed-ffmpeg.ps1
scripts\ffmpeg\ensure-windows-ffmpeg-dev.ps1 -Arch arm64
```

```bash
bash scripts/ffmpeg/ensure-macos-ffmpeg-dev.sh
bash scripts/ffmpeg/ensure-linux-ffmpeg-dev.sh
```

## Export executable

Export runs a separate static `ffmpeg` process. The packaged executable keeps
`libx264` as the software H.264 fallback and therefore follows GPL terms. Its
runtime does not link into MiaCode or the LGPL preview SDK.

| Target | Source package |
|---|---|
| Windows x64 | Gyan.dev FFmpeg 7.1.1 essentials |
| Windows arm64 | pinned BtbN FFmpeg 8.1 GPL build |
| macOS arm64 | pinned FFmpeg 8.1.2 arm64 build |
| Linux x64 | source-built FFmpeg 7.1.1 GPL profile |
| Linux arm64 | source-built FFmpeg 7.1.1 GPL profile |

The `ensure-<platform>-ffmpeg` scripts own download URLs and hashes. Linux builds
from the pinned source archive with only the encoders, filters, muxers and
decoders the export pipeline invokes (about 11 MB instead of the 139 MB BtbN
build). Packages carry `ffmpeg` without `ffprobe`.

## CI cache boundary

GitHub Actions caches `third_party/ffmpeg/<platform>` using the FFmpeg scripts
as the cache key. An FFmpeg configuration change creates a new media cache;
application commits reuse the prepared SDK and export executable.
