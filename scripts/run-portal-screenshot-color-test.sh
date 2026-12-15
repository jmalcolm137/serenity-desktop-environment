#!/usr/bin/env bash
# ci-tier: full
# The Screenshot portal's PNG must match what is on screen, colour for colour,
# whichever renderer the compositor uses. Under pixman the compositor offers
# XRGB8888 (BGRA in memory); under GLES2 it offers an RGB-ordered layout
# (XBGR8888, or BGR888 on llvmpipe). The portal used to wrap every frame as BGRA,
# so GLES2 screenshots had red and blue swapped, or failed with
# "Invalid stride".
#
# For each renderer: paint an orange wallpaper, capture it through the portal and
# through sde-screenshot (which already honours the format), and require both to
# be orange. GLES2 is skipped when the compositor cannot start with it.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"

if [[ "${1:-}" != "--inner" ]]; then
    exec dbus-run-session -- "$0" --inner
fi

. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init portal-screenshot-color
sde_test_export_roots
sde_test_build WindowServer sde-tools

if ! command -v convert >/dev/null 2>&1; then
    echo "SKIP: ImageMagick (convert) is not installed"
    exit 0
fi

PORTAL="$SDE_ROOT/build/tools/xdg-desktop-portal-serenity"
SHOT="$SDE_ROOT/build/tools/sde-screenshot"
DEST="org.freedesktop.impl.portal.desktop.serenity"
OBJ="/org/freedesktop/portal/desktop"
ORANGE="srgb(255,128,0)"
convert -size 64x64 xc:'#ff8000' "$RUNTIME/wallpaper.png"

pixel() { convert "$1" -alpha off -format '%[pixel:p{320,240}]' info: 2>/dev/null || true; }

# Whether the compositor can come up with a renderer here (GLES2 needs EGL, which
# a bare CI runner may not have). sde_test_case_compositor exits on failure, so
# probe separately.
renderer_available() {
    local sock="$SOCK-probe-$1" pid ok=1
    setsid env -u WAYLAND_DISPLAY -u DISPLAY WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 \
        WLR_RENDERER="$1" LIBGL_ALWAYS_SOFTWARE=1 SDE_STATE_DIR="$RUNTIME/probe-$1" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" LD_LIBRARY_PATH="$BUILD/lib" \
        "$COMP" -n "$sock" > "$RUNTIME/probe-$1.log" 2>&1 &
    pid=$!
    sde_test_wait_socket "$sock" 50 && ok=0
    kill -TERM -- "-$pid" 2>/dev/null || kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    rm -f "$XDG_RUNTIME_DIR/$sock" "$XDG_RUNTIME_DIR/$sock.lock"
    return "$ok"
}

run_renderer() {
    local renderer="$1"
    if [[ "$renderer" == gles2 ]] && ! renderer_available gles2; then
        echo "  note: the compositor cannot start with WLR_RENDERER=gles2 here; skipping"
        return 0
    fi
    sde_test_case "$renderer"
    sde_test_case_compositor "WLR_RENDERER=$renderer" "LIBGL_ALWAYS_SOFTWARE=1" \
        "SDE_WALLPAPER=$RUNTIME/wallpaper.png" "SDE_WALLPAPER_MODE=stretch"
    sleep 0.8

    WAYLAND_DISPLAY="$CASE_SOCK" "$SHOT" "$CASE_RUNTIME/direct.ppm" > "$CASE_RUNTIME/direct.log" 2>&1 || true
    local direct=""
    [[ -s "$CASE_RUNTIME/direct.ppm" ]] && direct="$(pixel "$CASE_RUNTIME/direct.ppm")"

    printf '#!/usr/bin/env bash\necho 0\n' > "$CASE_RUNTIME/access.sh"
    chmod +x "$CASE_RUNTIME/access.sh"
    SDE_STATE_DIR="$CASE_RUNTIME" SDE_PORTAL_ACCESS_DIALOG="$CASE_RUNTIME/access.sh" WAYLAND_DISPLAY="$CASE_SOCK" "$PORTAL" > "$CASE_RUNTIME/portal.log" 2>&1 &
    local portal_pid=$!
    for _ in $(seq 1 50); do
        gdbus call --session --dest "$DEST" --object-path "$OBJ" --method org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1 && break
        sleep 0.1
    done
    local reply path portal_pixel=""
    reply="$(gdbus call --session --dest "$DEST" --object-path "$OBJ" \
        --method org.freedesktop.impl.portal.Screenshot.Screenshot /h app "" "{}" 2>&1 || true)"
    path="$(grep -oE "file://[^' ]+" <<<"$reply" | head -1 || true)"
    path="${path#file://}"
    [[ -n "$path" && -f "$path" ]] && portal_pixel="$(pixel "$path")"
    kill "$portal_pid" 2>/dev/null || true
    wait "$portal_pid" 2>/dev/null || true

    if [[ "$direct" == "$ORANGE" ]]; then
        echo "  ok: [$renderer] the compositor shows the orange wallpaper ($direct)"
    else
        echo "  FAIL: [$renderer] sde-screenshot saw '$direct', expected $ORANGE"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
    if [[ "$portal_pixel" == "$ORANGE" ]]; then
        echo "  ok: [$renderer] the portal screenshot keeps the channel order ($portal_pixel)"
    else
        echo "  FAIL: [$renderer] the portal screenshot is '$portal_pixel' ($reply), expected $ORANGE"
        tail -5 "$CASE_RUNTIME/portal.log" 2>/dev/null || true
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
    sde_test_case_stop
}

run_renderer pixman
run_renderer gles2
sde_test_finish
