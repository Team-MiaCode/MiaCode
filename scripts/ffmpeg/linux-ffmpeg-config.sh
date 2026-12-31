#!/usr/bin/env bash
# Shared contract for the two Linux FFmpeg builds, sourced by
# ensure-linux-ffmpeg-dev.sh (LGPL preview decode SDK for QtAVPlayer) and
# ensure-linux-ffmpeg.sh (GPL export CLI). Both build from one pinned release
# so the preview libraries and the export binary always agree on the ABI.
#
# Editing rule: the decoder/demuxer lists are a conservative superset. A spare
# component costs tens of KB; omitting one silently breaks a user's PV.

LINUX_FFMPEG_VERSION="7.1.1"
LINUX_FFMPEG_ARCHIVE="ffmpeg-${LINUX_FFMPEG_VERSION}.tar.xz"
LINUX_FFMPEG_URL="https://ffmpeg.org/releases/${LINUX_FFMPEG_ARCHIVE}"
LINUX_FFMPEG_SHA256="733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1"

# Shared decode profile. The preview SDK keeps only these; the export CLI adds
# its encoders/muxers and the extra decoders its intermediate files need.
LINUX_FFMPEG_COMMON_DECODERS=(
    # video
    h264 hevc vp8 vp9 av1 libdav1d
    vc1 wmv1 wmv2 wmv3 msmpeg4v2 msmpeg4v3
    theora flv vp6 vp6f
    mpeg4 mpeg2video mpeg1video mjpeg prores rawvideo
    png gif
    # audio; QtAVPlayer opens the audio stream even while MiaCode keeps it muted
    aac mp3 ac3 eac3 opus vorbis flac
    pcm_s16le pcm_s24le pcm_f32le
)

LINUX_FFMPEG_COMMON_PARSERS=(
    h264 hevc vp8 vp9 av1
    mpeg4video mpegvideo mjpeg png vc1
    aac ac3 mpegaudio flac opus vorbis
)

LINUX_FFMPEG_COMMON_DEMUXERS=(
    mov matroska avi flv mpegts mpegps asf
    mp3 wav ogg flac aac image2 gif
)

LINUX_FFMPEG_COMMON_BITSTREAM_FILTERS=(
    h264_mp4toannexb hevc_mp4toannexb extract_extradata vp9_superframe
)

# Filters the preview filtergraph contract needs: QtAVPlayer resolves the
# buffer/buffersink endpoints itself; these are the conversions it can insert.
LINUX_FFMPEG_PREVIEW_FILTERS=(
    format scale fps setpts null copy
    aformat aresample asetpts anull
)

# VA-API decode. Missing hardware acceleration falls back to the software
# decoders above, so this is an optimization rather than a requirement.
LINUX_FFMPEG_PREVIEW_HWACCELS=(
    h264_vaapi hevc_vaapi vp8_vaapi vp9_vaapi av1_vaapi mjpeg_vaapi
)

# The export CLI also reads back its own intermediates (FFV1 in Matroska, the
# GIF palette, raw RGBA pipes) and the lavfi sources used by the encoder probe.
LINUX_FFMPEG_EXPORT_DECODERS=(
    "${LINUX_FFMPEG_COMMON_DECODERS[@]}"
    ffv1 wrapped_avframe pcm_u8 bmp tiff webp
)

LINUX_FFMPEG_EXPORT_ENCODERS=(
    libx264 aac libmp3lame libvorbis flac
    pcm_s16le pcm_s24le ffv1 bmp png mjpeg gif rawvideo
)

LINUX_FFMPEG_EXPORT_DEMUXERS=(
    "${LINUX_FFMPEG_COMMON_DEMUXERS[@]}"
    rawvideo
)

LINUX_FFMPEG_EXPORT_MUXERS=(
    mp4 mov ipod matroska avi
    wav mp3 ogg flac
    image2 image2pipe gif null rawvideo
)

LINUX_FFMPEG_EXPORT_FILTERS=(
    "${LINUX_FFMPEG_PREVIEW_FILTERS[@]}"
    crop pad overlay fade color tpad alphamerge trim split
    palettegen paletteuse
    atrim asetpts aformat amix concat volume loudnorm anullsrc
)

join_components() {
    local IFS=,
    printf '%s' "$*"
}

ffmpeg_linux_require_command() {
    local command_name="$1"
    if ! command -v "$command_name" >/dev/null 2>&1; then
        echo "Required command not found: $command_name" >&2
        return 1
    fi
}

# Download and verify the pinned source archive once, then reuse the extracted
# tree for both build profiles. Prints the source directory on stdout.
ffmpeg_linux_source_dir() {
    local root_dir="$1"
    local cache="${MIACODE_FFMPEG_SOURCE_CACHE:-${MIACODE_LINUX_FFMPEG_CACHE_DIR:-$root_dir/build/ffmpeg-src}}"
    local archive="$cache/$LINUX_FFMPEG_ARCHIVE"
    local extracted="$cache/ffmpeg-$LINUX_FFMPEG_VERSION"

    ffmpeg_linux_require_command curl || return 1
    ffmpeg_linux_require_command sha256sum || return 1
    ffmpeg_linux_require_command tar || return 1

    mkdir -p "$cache"
    if [[ ! -s "$archive" ]]; then
        echo "Downloading FFmpeg $LINUX_FFMPEG_VERSION from $LINUX_FFMPEG_URL" >&2
        rm -f "$archive.part"
        curl \
            --fail \
            --location \
            --http1.1 \
            --retry 5 \
            --retry-all-errors \
            --retry-delay 2 \
            --output "$archive.part" \
            "$LINUX_FFMPEG_URL" >&2
        mv -f "$archive.part" "$archive"
    fi
    if ! printf '%s  %s\n' "$LINUX_FFMPEG_SHA256" "$archive" | sha256sum --check --status; then
        echo "FFmpeg source checksum mismatch: $archive" >&2
        rm -f "$archive"
        return 1
    fi

    if [[ ! -x "$extracted/configure" ]]; then
        rm -rf "$extracted"
        tar -xJf "$archive" -C "$cache"
    fi
    printf '%s\n' "$extracted"
}

# Stable fingerprint of the configuration inputs so a changed component list or
# script triggers a rebuild instead of silently reusing an older SDK.
ffmpeg_linux_config_fingerprint() {
    local files=("$@")
    cat "${files[@]}" | sha256sum | awk '{print $1}'
}
