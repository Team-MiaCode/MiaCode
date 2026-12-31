#!/usr/bin/env bash
# Build the LGPL, decode-only FFmpeg shared SDK that QtAVPlayer links on Linux.
#
# This replaces the distribution FFmpeg (Ubuntu's libavcodec-dev and its
# librsvg/x265/codec2/flite dependency chain, ~180 MB installed) with the six
# trimmed libraries MiaCode actually uses, matching the Windows x64 preview SDK
# and the macOS SDK layout: include/ + lib/ under third_party/ffmpeg/linux/dev.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/ffmpeg/linux-ffmpeg-config.sh
source "$ROOT_DIR/scripts/ffmpeg/linux-ffmpeg-config.sh"

DEV_DIR="${MIACODE_LINUX_FFMPEG_DEV_DIR:-$ROOT_DIR/third_party/ffmpeg/linux/dev}"
BUILD_DIR="${MIACODE_LINUX_FFMPEG_DEV_BUILD_DIR:-$ROOT_DIR/build/ffmpeg-linux-preview}"
JOBS="${MIACODE_FFMPEG_BUILD_JOBS:-$(nproc 2>/dev/null || echo 4)}"
STAMP_NAME=".miacode-ffmpeg-dev-stamp"
FINGERPRINT="$(ffmpeg_linux_config_fingerprint \
    "$ROOT_DIR/scripts/ffmpeg/linux-ffmpeg-config.sh" \
    "$ROOT_DIR/scripts/ffmpeg/ensure-linux-ffmpeg-dev.sh")"

required_libraries=(
    libavcodec.so.61
    libavformat.so.61
    libavfilter.so.10
    libavutil.so.59
    libswresample.so.5
    libswscale.so.8
)

preview_sdk_resolves() {
    local ldd_output
    [[ -d "$DEV_DIR/lib" ]] || return 1
    ldd_output="$(
        LD_LIBRARY_PATH="$DEV_DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
            find "$DEV_DIR/lib" -type f -name 'lib*.so.*' -exec ldd {} + 2>/dev/null || true
    )"
    [[ "$ldd_output" != *"not found"* ]]
}

if [[ -f "$DEV_DIR/$STAMP_NAME" ]] && [[ "$(cat "$DEV_DIR/$STAMP_NAME")" == "$FINGERPRINT" ]] &&
    preview_sdk_resolves; then
    echo "Linux preview FFmpeg SDK is up to date at $DEV_DIR"
    exit 0
fi

for tool in nasm pkg-config gcc make readelf; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Required build tool not found: $tool" >&2
        exit 1
    fi
done
for module in dav1d libva; do
    if ! pkg-config --exists "$module"; then
        echo "Missing development package: pkg-config $module (libdav1d-dev / libva-dev)" >&2
        exit 1
    fi
done

SOURCE_DIR="$(ffmpeg_linux_source_dir "$ROOT_DIR")"

# Decode-only profile: no encoders, no program binaries, no avdevice (QtAVPlayer
# compiles its lone registration call out via QT_AVPLAYER_NO_AVDEVICE).
configure_args=(
    --prefix="$BUILD_DIR/install"
    --disable-everything
    --disable-doc
    --disable-debug
    --disable-autodetect
    --disable-programs
    --disable-avdevice
    --disable-postproc
    --disable-network
    --enable-shared
    --disable-static
    --enable-zlib
    --enable-vaapi
    --enable-libdav1d
    --enable-protocol=file
    "--enable-decoder=$(join_components "${LINUX_FFMPEG_COMMON_DECODERS[@]}")"
    "--enable-parser=$(join_components "${LINUX_FFMPEG_COMMON_PARSERS[@]}")"
    "--enable-demuxer=$(join_components "${LINUX_FFMPEG_COMMON_DEMUXERS[@]}")"
    "--enable-bsf=$(join_components "${LINUX_FFMPEG_COMMON_BITSTREAM_FILTERS[@]}")"
    "--enable-filter=$(join_components "${LINUX_FFMPEG_PREVIEW_FILTERS[@]}")"
    "--enable-hwaccel=$(join_components "${LINUX_FFMPEG_PREVIEW_HWACCELS[@]}")"
)

echo "Configuring the trimmed Linux preview FFmpeg SDK (LGPL decode-only)"
rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
(
    cd "$BUILD_DIR"
    "$SOURCE_DIR/configure" "${configure_args[@]}" >configure.log 2>&1
) || {
    echo "FFmpeg preview configure failed; see $BUILD_DIR/configure.log" >&2
    tail -n 40 "$BUILD_DIR/configure.log" >&2 || true
    exit 1
}

echo "Building the Linux preview FFmpeg SDK (-j$JOBS)"
make -C "$BUILD_DIR" -j"$JOBS" >"$BUILD_DIR/build.log" 2>&1 || {
    echo "FFmpeg preview build failed; see $BUILD_DIR/build.log" >&2
    tail -n 40 "$BUILD_DIR/build.log" >&2 || true
    exit 1
}
make -C "$BUILD_DIR" install >"$BUILD_DIR/install.log" 2>&1

# Install headers and the versioned libraries, then strip anything the build
# left with a symbol table so the SDK matches what the package ships.
STAGED="$BUILD_DIR/install"
for library in "${required_libraries[@]}"; do
    if ! compgen -G "$STAGED/lib/$library*" >/dev/null; then
        echo "FFmpeg preview build did not produce $library" >&2
        exit 1
    fi
done
if [[ -e "$STAGED/lib/libavdevice.so" ]] || compgen -G "$STAGED/lib/libavdevice.so.*" >/dev/null; then
    echo "FFmpeg preview SDK unexpectedly contains avdevice" >&2
    exit 1
fi

rm -rf "$DEV_DIR"
mkdir -p "$DEV_DIR"
cp -R "$STAGED/include" "$DEV_DIR/include"
cp -R "$STAGED/lib" "$DEV_DIR/lib"
find "$DEV_DIR/lib" -type f -name 'lib*.so.*' -exec strip --strip-unneeded {} + 2>/dev/null || true

if ! preview_sdk_resolves; then
    echo "FFmpeg preview SDK libraries have unresolved runtime dependencies:" >&2
    LD_LIBRARY_PATH="$DEV_DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
        find "$DEV_DIR/lib" -type f -name 'lib*.so.*' -exec ldd {} + 2>/dev/null | grep "not found" >&2 || true
    exit 1
fi

printf '%s\n' "$FINGERPRINT" >"$DEV_DIR/$STAMP_NAME"
echo "Linux preview FFmpeg SDK ready: $DEV_DIR ($(du -sh "$DEV_DIR" | cut -f1))"
