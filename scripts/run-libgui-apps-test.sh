#!/usr/bin/env bash
# ci-tier: full
# The applications that moved from libgui-wayland to the desktop: build the
# compositor first, then the applications, then run each against the real SDE
# compositor headless. The framework builds the shim and its own test programs;
# the desktop builds and tests the applications. (Piano is built here but run by
# run-audio-test.sh, which starts the AudioServer it needs.)
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init libgui-apps
sde_test_export_roots

SERENITY_SRC="${SERENITY_SRC:-$LIBGUI_WAYLAND_ROOT/serenity}"
PDF="$SERENITY_SRC/Tests/LibPDF/complex.pdf"
MODEL="$SERENITY_SRC/Base/home/anon/Documents/3D Models/teapot.obj"

# The compositor first: the applications are tested against the desktop's real
# WindowServer, not a stand-in.
"$SDE_ROOT/scripts/build-window-server.sh" >/dev/null
"$SDE_ROOT/scripts/build-apps.sh" Calculator PDFViewer 3DFileViewer Piano >/dev/null

for app in Calculator PDFViewer 3DFileViewer Piano; do
    if [[ ! -x "$BUILD/bin/$app" ]]; then
        echo "==> $app was not built" >&2
        exit 1
    fi
done

sde_test_compositor LIBWM_WM_PORTAL_PATH="$RUNTIME/wm"

FAULTS='Failed to parse IPC message|SIGSEGV|Segmentation fault|ASSERTION FAILED|VERIFICATION FAILED|Runtime error'

# run_app NAME TITLE TIMEOUT [args ...]
run_app() {
    local name="$1" title="$2" timeout_s="$3"
    shift 3
    local log="$RUNTIME/$name.log"
    local before after
    before="$(grep -c 'toplevel mapped' "$RUNTIME/comp.log" || true)"
    env WAYLAND_DISPLAY="$SOCK" LIBWM_APP_BIN_DIR="$BUILD/bin" LIBWM_TRACE=1 \
        LIBWM_DUMP="$RUNTIME/$name.png" \
        timeout "$timeout_s" "$BUILD/bin/$name" "$@" > "$log" 2>&1 || true
    after="$(grep -c 'toplevel mapped' "$RUNTIME/comp.log" || true)"

    if grep -qiE "$FAULTS" "$log"; then
        echo "  FAIL: $name faulted: $(grep -iE "$FAULTS" "$log" | head -1)"
        tail -8 "$log" | sed 's/^/      /'
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
        return
    fi
    sde_test_expect "$name mapped its window" test "$after" -gt "$before"
    sde_test_expect "$name presented a frame" grep -q 'presented window' "$log"
    # The title may already include the opened document ("complex.pdf - PDF
    # Viewer") when the window maps, so match it anywhere in the title.
    sde_test_expect "$name window title" grep -q "toplevel mapped title='[^']*$title" "$RUNTIME/comp.log"
    sde_test_expect "$name dumped a window" test -s "$RUNTIME/$name.png"
    # A blank window compresses small; a rendered PDF page or 3D scene does not.
    if [[ "$name" == PDFViewer || "$name" == 3DFileViewer ]]; then
        sde_test_expect "$name rendered content" test "$(stat -c%s "$RUNTIME/$name.png")" -gt 3000
    fi
}

run_app Calculator 'Calculator' 5
run_app PDFViewer 'PDF Viewer' 7 "$PDF"
run_app 3DFileViewer '3D File Viewer' 8 "$MODEL"

# 3DFileViewer with no argument opens the sample model from the resource tree.
# install-sde.sh copies Base/home/anon/Documents/3D Models into share/res, and
# /res is relocated to $SERENITY_RES_ROOT on the host. Stage that layout so the
# default path is exercised (the checkout's Base/res does not carry the models).
DEFAULT_RES="$RUNTIME/res-with-models"
mkdir -p "$DEFAULT_RES/3D Models"
for entry in "$SERENITY_RES_ROOT"/*; do
    [[ -e "$entry" || -L "$entry" ]] || continue
    [[ "${entry##*/}" == "3D Models" ]] && continue
    ln -sfn "$entry" "$DEFAULT_RES/${entry##*/}"
done
cp -a "$SERENITY_SRC/Base/home/anon/Documents/3D Models/." "$DEFAULT_RES/3D Models/"

DEFAULT_LOG="$RUNTIME/3DFileViewer-default.log"
env WAYLAND_DISPLAY="$SOCK" LIBWM_APP_BIN_DIR="$BUILD/bin" LIBWM_TRACE=1 \
    LIBWM_DUMP="$RUNTIME/3DFileViewer-default.png" SERENITY_RES_ROOT="$DEFAULT_RES" \
    timeout 8 "$BUILD/bin/3DFileViewer" > "$DEFAULT_LOG" 2>&1 || true
if grep -qiE "$FAULTS" "$DEFAULT_LOG"; then
    echo "  FAIL: 3DFileViewer (default model) faulted: $(grep -iE "$FAULTS" "$DEFAULT_LOG" | head -1)"
    tail -8 "$DEFAULT_LOG" | sed 's/^/      /'
    SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
else
    sde_test_expect "3DFileViewer loads the default model from /res" \
        grep -q 'Wavefront: Loading /res/3D Models/teapot.obj' "$DEFAULT_LOG"
    sde_test_expect "3DFileViewer parsed the default model" \
        grep -q 'mesh has [1-9][0-9]* triangles' "$DEFAULT_LOG"
    sde_test_expect "3DFileViewer rendered the default model" \
        test "$(stat -c%s "$RUNTIME/3DFileViewer-default.png" 2>/dev/null || echo 0)" -gt 3000
fi

sde_test_stop_compositor
sde_test_finish
