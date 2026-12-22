#!/usr/bin/env bash
# Build the static, GPL `ffmpeg` executable used by video export.
#
# Export runs a separate process and keeps libx264 as the software H.264 path,
# so this binary is GPL and never links into MiaCode or the LGPL preview SDK.
# It is built from source with only the encoders, filters, muxers and decoders
# the export pipeline invokes; the BtbN general-purpose build it replaces was
# 139 MB (about 38 MB compressed) for the same functionality.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/ffmpeg/linux-ffmpeg-config.sh
source "$ROOT_DIR/scripts/ffmpeg/linux-ffmpeg-config.sh"

FFMPEG_DIR="${MIACODE_LINUX_FFMPEG_DIR:-$ROOT_DIR/third_party/ffmpeg/linux}"
FFMPEG_PATH="$FFMPEG_DIR/ffmpeg"
BUILD_DIR="${MIACODE_LINUX_FFMPEG_BUILD_DIR:-$ROOT_DIR/build/ffmpeg-linux-export}"
JOBS="${MIACODE_FFMPEG_BUILD_JOBS:-$(nproc 2>/dev/null || echo 4)}"
STAMP_NAME=".miacode-ffmpeg-stamp"
FINGERPRINT="$(ffmpeg_linux_config_fingerprint \
    "$ROOT_DIR/scripts/ffmpeg/linux-ffmpeg-config.sh" \
    "$ROOT_DIR/scripts/ffmpeg/ensure-linux-ffmpeg.sh")"
MAX_BINARY_BYTES=$((40 * 1024 * 1024))

export_ffmpeg_resolves() {
    [[ -x "$FFMPEG_PATH" ]] || return 1
    local ldd_output
    ldd_output="$(ldd "$FFMPEG_PATH" 2>&1 || true)"
    [[ "$ldd_output" != *"not found"* ]]
}

if [[ -f "$FFMPEG_DIR/$STAMP_NAME" ]] && [[ "$(cat "$FFMPEG_DIR/$STAMP_NAME")" == "$FINGERPRINT" ]] &&
    export_ffmpeg_resolves; then
    echo "Linux export ffmpeg is up to date at $FFMPEG_PATH"
    exit 0
fi

for tool in nasm pkg-config gcc make file ldd; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Required build tool not found: $tool" >&2
        exit 1
    fi
done
for module in x264 vorbis dav1d; do
    if ! pkg-config --exists "$module"; then
        echo "Missing development package: pkg-config $module" >&2
        echo "Install libx264-dev, libvorbis-dev and libdav1d-dev." >&2
        exit 1
    fi
done
# FFmpeg checks lame by header + library (libmp3lame >= 3.98.3), not by
# pkg-config, and Debian/Ubuntu's libmp3lame-dev ships no lame.pc.
if ! pkg-config --exists lame && [[ ! -f /usr/include/lame/lame.h ]]; then
    echo "Missing development package: libmp3lame-dev (lame/lame.h)" >&2
    exit 1
fi

SOURCE_DIR="$(ffmpeg_linux_source_dir "$ROOT_DIR")"

configure_args=(
    --prefix="$BUILD_DIR/install"
    --disable-everything
    --disable-doc
    --disable-debug
    --disable-autodetect
    --disable-shared
    --enable-static
    --disable-postproc
    --disable-ffplay
    --disable-ffprobe
    --enable-gpl
    --enable-libx264
    --enable-libmp3lame
    --enable-libvorbis
    --enable-libdav1d
    --enable-zlib
    --disable-network
    --enable-protocol=file,pipe
    --enable-indev=lavfi
    "--enable-decoder=$(join_components "${LINUX_FFMPEG_EXPORT_DECODERS[@]}")"
    "--enable-parser=$(join_components "${LINUX_FFMPEG_COMMON_PARSERS[@]}")"
    "--enable-demuxer=$(join_components "${LINUX_FFMPEG_EXPORT_DEMUXERS[@]}")"
    "--enable-muxer=$(join_components "${LINUX_FFMPEG_EXPORT_MUXERS[@]}")"
    "--enable-encoder=$(join_components "${LINUX_FFMPEG_EXPORT_ENCODERS[@]}")"
    "--enable-filter=$(join_components "${LINUX_FFMPEG_EXPORT_FILTERS[@]}")"
    "--enable-bsf=$(join_components "${LINUX_FFMPEG_COMMON_BITSTREAM_FILTERS[@]}"),aac_adtstoasc"
)

echo "Configuring the trimmed Linux export ffmpeg ($LINUX_FFMPEG_VERSION, GPL)"
rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
(
    cd "$BUILD_DIR"
    "$SOURCE_DIR/configure" "${configure_args[@]}" >configure.log 2>&1
) || {
    echo "FFmpeg export configure failed; see $BUILD_DIR/configure.log" >&2
    tail -n 40 "$BUILD_DIR/configure.log" >&2 || true
    exit 1
}

echo "Building the Linux export ffmpeg (-j$JOBS)"
make -C "$BUILD_DIR" -j"$JOBS" >"$BUILD_DIR/build.log" 2>&1 || {
    echo "FFmpeg export build failed; see $BUILD_DIR/build.log" >&2
    tail -n 40 "$BUILD_DIR/build.log" >&2 || true
    exit 1
}
make -C "$BUILD_DIR" install >"$BUILD_DIR/install.log" 2>&1

BUILT_BINARY="$BUILD_DIR/install/bin/ffmpeg"
if [[ ! -x "$BUILT_BINARY" ]]; then
    echo "FFmpeg export build did not produce $BUILT_BINARY" >&2
    exit 1
fi

require_output_token() {
    local output="$1"
    local token="$2"
    local category="$3"
    if ! grep -Eq "(^|[[:space:]])${token}([[:space:]]|$)" <<<"$output"; then
        echo "FFmpeg is missing required ${category}: ${token}" >&2
        return 1
    fi
}

validate_binary() {
    local binary_path="$1"

    local description expected_arch
    description="$(file -L "$binary_path")"
    case "$(uname -m)" in
        x86_64|amd64) expected_arch="x86-64" ;;
        aarch64|arm64) expected_arch="ARM aarch64" ;;
        *) expected_arch="" ;;
    esac
    if ! grep -q "ELF 64-bit" <<<"$description" ||
        { [[ -n "$expected_arch" ]] && ! grep -q "$expected_arch" <<<"$description"; }; then
        echo "FFmpeg is not a Linux $expected_arch ELF binary: $description" >&2
        return 1
    fi

    local runtime_dependencies
    runtime_dependencies="$(ldd "$binary_path" 2>&1)"
    if grep -q "not found" <<<"$runtime_dependencies"; then
        echo "FFmpeg has unresolved runtime dependencies:" >&2
        grep "not found" <<<"$runtime_dependencies" >&2
        return 1
    fi
    # The export executable must stay self-contained for FFmpeg itself; it may
    # only link the external codec libraries it was built against.
    if grep -Eq 'lib(avcodec|avdevice|avfilter|avformat|avutil|postproc|swresample|swscale)\.so' \
        <<<"$runtime_dependencies"; then
        echo "FFmpeg unexpectedly depends on shared FFmpeg libraries:" >&2
        echo "$runtime_dependencies" >&2
        return 1
    fi

    local version_line
    version_line="$("$binary_path" -hide_banner -version 2>/dev/null | head -n 1)"
    if ! grep -Eq '^ffmpeg version 7\.1([.-]|$)' <<<"$version_line"; then
        echo "Unexpected FFmpeg version: ${version_line:-<empty>}" >&2
        return 1
    fi

    local encoders filters protocols formats decoders
    encoders="$("$binary_path" -hide_banner -encoders 2>/dev/null)"
    filters="$("$binary_path" -hide_banner -filters 2>/dev/null)"
    protocols="$("$binary_path" -hide_banner -protocols 2>/dev/null)"
    formats="$("$binary_path" -hide_banner -formats 2>/dev/null)"
    decoders="$("$binary_path" -hide_banner -decoders 2>/dev/null)"

    local encoder_name
    for encoder_name in libx264 aac libmp3lame libvorbis flac ffv1 bmp png gif rawvideo; do
        require_output_token "$encoders" "$encoder_name" "encoder" || return 1
    done
    for filter_name in \
        scale crop pad fps format overlay fade color setpts tpad alphamerge trim \
        null split palettegen paletteuse atrim asetpts aresample aformat amix concat \
        volume loudnorm anullsrc anull; do
        require_output_token "$filters" "$filter_name" "filter" || return 1
    done
    for protocol_name in file pipe; do
        require_output_token "$protocols" "$protocol_name" "protocol" || return 1
    done
    for format_name in mp4 matroska wav mp3 ogg flac image2 image2pipe gif null rawvideo lavfi; do
        require_output_token "$formats" "$format_name" "format" || return 1
    done
    for decoder_name in h264 hevc vp9 libdav1d ffv1 wrapped_avframe png aac mp3 flac; do
        require_output_token "$decoders" "$decoder_name" "decoder" || return 1
    done

    # Exercise the exact probe the encoder selection runs before exporting.
    if ! "$binary_path" -hide_banner -loglevel error -y \
        -f lavfi -i "color=c=black:s=64x64:r=10:d=0.2" \
        -an -frames:v 2 -pix_fmt yuv420p -c:v libx264 -f null - >/dev/null 2>&1; then
        echo "FFmpeg failed the libx264 encoder runtime probe" >&2
        return 1
    fi

    local size_bytes
    size_bytes="$(stat -c%s "$binary_path")"
    if ((size_bytes > MAX_BINARY_BYTES)); then
        echo "FFmpeg export binary is unexpectedly large: $size_bytes bytes" >&2
        return 1
    fi
    echo "Validated Linux export ffmpeg: $binary_path ($(numfmt --to=iec "$size_bytes" 2>/dev/null || echo "$size_bytes bytes"))"
    echo "  $version_line"
}

TEMPORARY_PATH="$FFMPEG_DIR/ffmpeg.part"
mkdir -p "$FFMPEG_DIR"
cp "$BUILT_BINARY" "$TEMPORARY_PATH"
chmod +x "$TEMPORARY_PATH"
validate_binary "$TEMPORARY_PATH"
mv -f "$TEMPORARY_PATH" "$FFMPEG_PATH"
printf '%s\n' "$FINGERPRINT" >"$FFMPEG_DIR/$STAMP_NAME"

echo "Prepared Linux export ffmpeg at $FFMPEG_PATH"
