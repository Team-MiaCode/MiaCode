#!/usr/bin/env bash
# Start a packaged Linux AppImage under Xvfb with a stripped environment and
# fail unless the UI process is still running after the startup window.
#
# The environment is cleared so the build tree's Qt SDK, QML import paths, plugin
# paths and LD_LIBRARY_PATH cannot mask a missing library in the package. This is
# the "clean Ubuntu host" check the package must pass before release.
set -euo pipefail

APPIMAGE="${1:-}"
if [[ -z "$APPIMAGE" || ! -x "$APPIMAGE" ]]; then
    echo "Usage: $0 <path-to-AppImage>" >&2
    exit 2
fi
STARTUP_SECONDS="${MIACODE_APPIMAGE_SMOKE_SECONDS:-45}"

for tool in xvfb-run xauth timeout; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Required tool not found: $tool (install xvfb and xauth)" >&2
        exit 2
    fi
done

SMOKE_DIR="$(mktemp -d)"
trap 'rm -rf "$SMOKE_DIR"' EXIT
mkdir -p "$SMOKE_DIR/home" "$SMOKE_DIR/runtime"
chmod 700 "$SMOKE_DIR/runtime"

# xvfb-run exports DISPLAY for this script; env -i then starts the AppImage with
# only the variables a desktop session would normally provide.
cat >"$SMOKE_DIR/run-appimage.sh" <<'RUN'
#!/usr/bin/env bash
set -e
exec env -i \
    HOME="$SMOKE_HOME" \
    XDG_RUNTIME_DIR="$SMOKE_RUNTIME" \
    LANG=C.UTF-8 \
    PATH=/usr/local/bin:/usr/bin:/bin \
    DISPLAY="$DISPLAY" \
    XAUTHORITY="$XAUTHORITY" \
    LIBGL_ALWAYS_SOFTWARE=1 \
    APPIMAGE_EXTRACT_AND_RUN=1 \
    "$SMOKE_APPIMAGE" --debug
RUN
chmod +x "$SMOKE_DIR/run-appimage.sh"

LOG="$SMOKE_DIR/miacode-smoke.log"
set +e
SMOKE_HOME="$SMOKE_DIR/home" \
    SMOKE_RUNTIME="$SMOKE_DIR/runtime" \
    SMOKE_APPIMAGE="$APPIMAGE" \
    timeout "${STARTUP_SECONDS}s" \
    xvfb-run -a -s "-screen 0 1280x800x24" \
    "$SMOKE_DIR/run-appimage.sh" >"$LOG" 2>&1
status=$?
set -e

echo "--- AppImage smoke log ---"
cat "$LOG"
echo "--------------------------"

# A GUI process that is still running when timeout fires (124) passed startup.
if [[ "$status" -ne 124 ]]; then
    echo "AppImage exited before the ${STARTUP_SECONDS}s startup window (status=$status)" >&2
    exit 1
fi
if grep -Eqi \
    'cannot open shared object|undefined symbol|segmentation fault|QQmlApplicationEngine failed to load component|Failed to load component' \
    "$LOG"; then
    echo "AppImage logged a startup failure" >&2
    exit 1
fi
echo "AppImage started and stayed running under Xvfb"
