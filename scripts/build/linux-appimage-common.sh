#!/usr/bin/env bash

# Shared AppDir deployment rules for the Linux packaging scripts. Source this
# file from scripts that have already defined ROOT_DIR; the FFmpeg helpers read
# FFMPEG_DEV_DIR when they are called.

# BASS libraries are resolved via applicationDirPath(), so they must be beside
# the executable. usr/lib keeps them visible to the dynamic linker as well.
deploy_bass_libraries() {
  local build_dir="$1"
  local appdir="$2"
  local lib

  for lib in "$build_dir"/bin/libbass*.so*; do
    [[ -e "$lib" ]] || continue
    cp -L "$lib" "$appdir/usr/bin/" 2>/dev/null || true
    cp -L "$lib" "$appdir/usr/lib/" 2>/dev/null || true
  done
}

# FFmpeg 7.1 ABI majors. Qt Multimedia ships its own copies of these sonames;
# the trimmed SDK works for both QtAVPlayer and the Qt media backend (which is
# kept for QMediaDevices audio hotplug), so one small runtime serves both.
PREVIEW_FFMPEG_STEMS=(avcodec avformat avfilter avutil swresample swscale)

patch_preview_ffmpeg_rpaths() {
  local appdir="$1"
  local stem resolved patchelf_bin
  patchelf_bin="$(command -v patchelf || true)"
  [[ -n "$patchelf_bin" ]] || return 0
  for stem in "${PREVIEW_FFMPEG_STEMS[@]}"; do
    resolved="$(readlink -f "$appdir/usr/lib/lib$stem.so" 2>/dev/null || true)"
    if [[ -n "$resolved" && -f "$resolved" ]]; then
      "$patchelf_bin" --set-rpath '$ORIGIN' "$resolved"
    fi
  done
}

deploy_preview_ffmpeg_libraries() {
  local appdir="$1"
  local stem
  [[ -d "${FFMPEG_DEV_DIR:-}/lib" ]] || return 0
  for stem in "${PREVIEW_FFMPEG_STEMS[@]}"; do
    compgen -G "$FFMPEG_DEV_DIR/lib/lib$stem.so.*" >/dev/null || continue
    cp -a "$FFMPEG_DEV_DIR"/lib/lib"$stem".so* "$appdir/usr/lib/"
  done
  # linuxdeploy scans these existing libraries before it rewrites rpaths; give
  # them $ORIGIN first so their intra-family dependencies resolve from usr/lib.
  patch_preview_ffmpeg_rpaths "$appdir"
}

# Qt's Multimedia backend is kept for QMediaDevices audio hotplug. It links its
# own FFmpeg ABI, which must match the preview SDK sonames; a Qt upgrade that
# raises its FFmpeg major would otherwise leave the packaged backend broken.
qt_multimedia_abi_matches_preview() {
  local plugin="$1"
  local library
  [[ -f "$plugin" ]] || return 1
  for library in $(
    readelf -d "$plugin" 2>/dev/null |
      sed -n 's/.*\[\(lib\(av\|sw\)[a-z]*\.so\.[0-9]*\)\].*/\1/p'
  ); do
    compgen -G "$FFMPEG_DEV_DIR/lib/$library" >/dev/null || return 1
  done
  return 0
}

replace_preview_ffmpeg_libraries() {
  local appdir="$1"
  local stem
  [[ -d "${FFMPEG_DEV_DIR:-}/lib" ]] || return 0
  # linuxdeploy may have copied Qt's bundled FFmpeg (same sonames, full feature
  # set) or the host FFmpeg. Replace the whole family with the trimmed SDK.
  for stem in "${PREVIEW_FFMPEG_STEMS[@]}"; do
    rm -f "$appdir/usr/lib/lib$stem.so"*
    cp -a "$FFMPEG_DEV_DIR"/lib/lib"$stem".so* "$appdir/usr/lib/"
  done
  rm -f "$appdir/usr/lib"/libavdevice.so* "$appdir/usr/lib"/libpostproc.so* \
    "$appdir/usr/lib"/libchromaprint.so* "$appdir/usr/lib"/libQt6FFmpegStub-*
  # Libraries copied after linuxdeploy missed its $ORIGIN rewrite.
  patch_preview_ffmpeg_rpaths "$appdir"
}

# linuxdeploy only scans the main executable, so the static export ffmpeg's
# codec libraries (libx264, libmp3lame, libvorbis, libdav1d, ...) must be fed
# to it explicitly or the packaged ffmpeg would fail to start.
EXPORT_FFMPEG_LIBRARY_ARGS=()
collect_export_ffmpeg_libraries() {
  local ffmpeg_path="$1"
  local name arrow path rest
  EXPORT_FFMPEG_LIBRARY_ARGS=()
  [[ -x "$ffmpeg_path" ]] || return 0
  while read -r name arrow path rest; do
    case "$name" in
      linux-vdso.so.*|ld-linux*) continue ;;
      libc.so.*|libm.so.*|libgcc_s.so.*|libstdc++.so.*|libpthread.so.*|libdl.so.*|librt.so.*) continue ;;
    esac
    [[ -f "$path" ]] || continue
    EXPORT_FFMPEG_LIBRARY_ARGS+=(--library "$path")
  done < <(ldd "$ffmpeg_path" 2>/dev/null || true)
}

remove_package_payload() {
  local appdir="$1"
  local assets_root qml_root base
  for assets_root in "$appdir/usr/bin/assets" "$appdir/usr/share/assets"; do
    [[ -d "$assets_root" ]] || continue
    # :/fonts/* and :/data/slide_data.json are embedded in MiaCode via qrc; the
    # loose copies were ~42 MB of duplicated payload.
    rm -rf "$assets_root/fonts" "$assets_root/reference"
  done
  # MiaCode loads its own catalogs from :/i18n/*.qm; Qt's catalogs are unused.
  rm -rf "$appdir/usr/translations"
  qml_root="$appdir/usr/qml"
  if [[ -d "$qml_root" ]]; then
    # main.cpp pins QQuickStyle::setStyle("Basic"); the other Controls styles and
    # the unused QML modules below are dead weight. Designer metadata is never
    # loaded at runtime.
    rm -rf \
      "$qml_root/QtQuick/Controls/designer" \
      "$qml_root/QtQuick/Controls/FluentWinUI3" \
      "$qml_root/QtQuick/Controls/Fusion" \
      "$qml_root/QtQuick/Controls/Imagine" \
      "$qml_root/QtQuick/Controls/Material" \
      "$qml_root/QtQuick/Controls/Universal" \
      "$qml_root/QtQuick/Controls/Windows" \
      "$qml_root/QtQuick/tooling" \
      "$qml_root/QtQuick/LocalStorage" \
      "$qml_root/QtQuick/Particles" \
      "$qml_root/QtQml/XmlListModel"
    # Keep Qt/labs/folderlistmodel: QtQuick.Dialogs' FileDialog/FolderDialog QML
    # imports it for the file list; without it the dialog component cannot load
    # and clicking Open/Save As shows no window at all.
    find "$qml_root" -type f -name 'plugins.qmltypes' -delete
  fi
  for base in \
    Qt6QuickControls2Fusion Qt6QuickControls2FusionStyleImpl \
    Qt6QuickControls2Imagine Qt6QuickControls2ImagineStyleImpl \
    Qt6QuickControls2Material Qt6QuickControls2MaterialStyleImpl \
    Qt6QuickControls2Universal Qt6QuickControls2UniversalStyleImpl \
    Qt6QuickControls2FluentWinUI3StyleImpl Qt6QuickControls2WindowsStyleImpl \
    Qt6QmlLocalStorage Qt6QmlXmlListModel Qt6QuickParticles Qt6Sql; do
    rm -f "$appdir/usr/lib/$base.so"*
  done
}

verify_package_payload() {
  local appdir="$1"
  local stem failures=0 media_plugin="" candidate missing
  for stem in "${PREVIEW_FFMPEG_STEMS[@]}"; do
    if ! compgen -G "$appdir/usr/lib/lib$stem.so.*" >/dev/null; then
      echo "Missing preview FFmpeg library: lib$stem.so" >&2
      failures=1
    fi
  done
  if compgen -G "$appdir/usr/lib/libavcodec.so.58" >/dev/null; then
    echo "Host FFmpeg 4.4 libraries leaked into the package" >&2
    failures=1
  fi
  # x86_64 Qt ships the FFmpeg media backend; the official arm64 build ships
  # GStreamer. Either backend provides QMediaDevices audio enumeration.
  for candidate in libffmpegmediaplugin.so libgstreamermediaplugin.so; do
    if [[ -f "$appdir/usr/plugins/multimedia/$candidate" ]]; then
      media_plugin="$appdir/usr/plugins/multimedia/$candidate"
      break
    fi
  done
  if [[ -z "$media_plugin" ]]; then
    echo "Qt Multimedia backend is missing; audio device enumeration would break" >&2
    failures=1
  fi
  if [[ ! -d "$appdir/usr/qml/Qt/labs/folderlistmodel" ]] ||
      ! compgen -G "$appdir/usr/lib/libQt6LabsFolderListModel.so.*" >/dev/null; then
    echo "Qt.labs.folderlistmodel is missing; FileDialog/FolderDialog would not open" >&2
    failures=1
  fi
  missing="$(
    LD_LIBRARY_PATH="$appdir/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
      ldd "$appdir/usr/bin/MiaCode" 2>/dev/null | grep "not found" || true
  )"
  if [[ -n "$missing" ]]; then
    echo "MiaCode has unresolved runtime dependencies:" >&2
    echo "$missing" >&2
    failures=1
  fi
  if [[ -n "$media_plugin" ]]; then
    missing="$(
      LD_LIBRARY_PATH="$appdir/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
        ldd "$media_plugin" 2>/dev/null | grep "not found" || true
    )"
    if [[ -n "$missing" ]]; then
      echo "Qt Multimedia backend has unresolved dependencies:" >&2
      echo "$missing" >&2
      failures=1
    fi
  fi
  return "$failures"
}
