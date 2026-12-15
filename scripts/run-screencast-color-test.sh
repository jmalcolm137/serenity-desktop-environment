#!/usr/bin/env bash
# ci-tier: full
# The ScreenCast stream's pixels must match the screen, whichever renderer the
# compositor uses. The memfd path used to create every capture buffer as
# ARGB8888 and announce BGRA/BGRx, ignoring the format the capture source
# advertised: fine under pixman (XRGB8888), but under GLES2 the source offers
# XBGR8888 or 24-bit BGR888, so the frames were swapped or never filled.
#
# It also waited for each frame inside PipeWire's processing cycle. Capture is
# damage-driven, so on a static screen the wait never ended: the consumer got one
# frame (then an unfilled, black buffer) and the stream stopped for good.
#
# For each renderer: paint an orange wallpaper, start a ScreenCast session, pull
# frames with screencast-consumer (CONSUMER_SAMPLE decodes a pixel by the
# negotiated video format), require the first to be orange, then turn the
# wallpaper green after a static pause and require that change to arrive as a
# new frame. A private PipeWire and WirePlumber link the consumer to the stream;
# GLES2 is skipped when the compositor cannot start with it.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"

if [[ "${1:-}" != "--inner" ]]; then
    for tool in pipewire wireplumber convert; do
        if ! command -v "$tool" >/dev/null 2>&1; then
            echo "note: $tool is not installed; skipping the screencast colour test"
            echo "==> screencast-color test SKIPPED"
            exit 0
        fi
    done
    # A private runtime directory, so the test's PipeWire, WirePlumber and
    # compositor sockets never meet a live session's.
    RUN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/sde-screencast-color-run.XXXXXX")"
    chmod 700 "$RUN_DIR"
    set +e
    XDG_RUNTIME_DIR="$RUN_DIR" dbus-run-session -- "$0" --inner
    status=$?
    set -e
    rm -rf "$RUN_DIR"
    exit "$status"
fi

. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init screencast-color
sde_test_export_roots
sde_test_build WindowServer sde-tools

pipewire > "$RUNTIME/pipewire.log" 2>&1 &
PW_PID=$!
sleep 1
wireplumber > "$RUNTIME/wireplumber.log" 2>&1 &
WP_PID=$!
sleep 1
SDE_TEST_CLIENT_PIDS+=("$WP_PID" "$PW_PID")

PORTAL="$SDE_ROOT/build/tools/xdg-desktop-portal-serenity"
CONSUMER="$SDE_ROOT/build/tools/screencast-consumer"
DEST="org.freedesktop.impl.portal.desktop.serenity"
OBJ="/org/freedesktop/portal/desktop"
IFACE="org.freedesktop.impl.portal.ScreenCast"
ORANGE="#ff8000"
# Not #0080ff, which is what a red/blue swap of the orange would look like.
GREEN="#00c040"
convert -size 64x64 xc:'#ff8000' "$RUNTIME/wallpaper.png"
convert -size 64x64 xc:'#00c040' "$RUNTIME/green.png"
call() { gdbus call --session --dest "$DEST" --object-path "$OBJ" --method "$@" 2>&1 || true; }

# Whether the compositor can come up with a renderer here (GLES2 needs EGL).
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

    printf '#!/usr/bin/env bash\necho 0\n' > "$CASE_RUNTIME/access.sh"
    chmod +x "$CASE_RUNTIME/access.sh"
    SDE_STATE_DIR="$CASE_RUNTIME" SDE_PORTAL_ACCESS_DIALOG="$CASE_RUNTIME/access.sh" WAYLAND_DISPLAY="$CASE_SOCK" "$PORTAL" > "$CASE_RUNTIME/portal.log" 2>&1 &
    local portal_pid=$!
    for _ in $(seq 1 50); do
        gdbus call --session --dest "$DEST" --object-path "$OBJ" --method org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1 && break
        sleep 0.1
    done

    local session="/org/freedesktop/portal/desktop/session/$renderer"
    call "$IFACE.CreateSession" /h "$session" app "{}" >/dev/null
    call "$IFACE.SelectSources" /h "$session" app "{'types': <uint32 1>, 'cursor_mode': <uint32 1>}" >/dev/null
    local start
    start="$(call "$IFACE.Start" /h "$session" app "" "{}")"
    if grep -q "'streams'" <<<"$start"; then
        echo "  ok: [$renderer] Start returned a stream"
    else
        echo "  FAIL: [$renderer] Start did not return a stream ($start)"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi

    # The first frame (orange) must arrive at once. After a static pause the
    # wallpaper turns green, and that change must arrive as a new frame: the
    # consumer stops at the first green one. The stream used to block inside
    # PipeWire's processing cycle on a static screen and never deliver again.
    CONSUMER_SAMPLE=320,240 CONSUMER_UNTIL="$GREEN" timeout 20 "$CONSUMER" sde-screencast 50 \
        > "$CASE_RUNTIME/consumer.log" 2>&1 &
    local consumer_pid=$!
    sde_test_wait_log "$CASE_RUNTIME/consumer.log" '^CONSUMER pixel ' 100 || true
    sleep 1.5
    local wallpaper_reply
    wallpaper_reply="$(call org.freedesktop.impl.portal.Wallpaper.SetWallpaper /h app "" "file://$RUNTIME/green.png" "{}")"
    wait "$consumer_pid" 2>/dev/null || true
    kill "$portal_pid" 2>/dev/null || true
    wait "$portal_pid" 2>/dev/null || true

    local pixels first last others
    pixels="$(grep -c '^CONSUMER pixel ' "$CASE_RUNTIME/consumer.log" || true)"
    first="$(grep '^CONSUMER pixel ' "$CASE_RUNTIME/consumer.log" | head -1 | grep -o '#[0-9a-f]*' || true)"
    last="$(grep '^CONSUMER pixel ' "$CASE_RUNTIME/consumer.log" | tail -1 | grep -o '#[0-9a-f]*' || true)"
    others="$(grep '^CONSUMER pixel ' "$CASE_RUNTIME/consumer.log" | grep -v -e "$ORANGE" -e "$GREEN" -c || true)"
    grep -E '^CONSUMER (format|buffers=)' "$CASE_RUNTIME/consumer.log" | sed "s/^/    [$renderer] /" || true
    if [[ "$first" == "$ORANGE" ]]; then
        echo "  ok: [$renderer] the first stream frame keeps the wallpaper's colour ($ORANGE)"
    else
        echo "  FAIL: [$renderer] the first stream frame is '$first', expected $ORANGE"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
    if [[ "$last" == "$GREEN" ]]; then
        echo "  ok: [$renderer] after a static screen, the change arrives as a new frame ($GREEN)"
    else
        echo "  FAIL: [$renderer] no new frame after the screen changed (last '$last', $pixels frame(s); wallpaper: $wallpaper_reply)"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
    if [[ "$others" -ne 0 ]]; then
        echo "  FAIL: [$renderer] $others stream frame(s) were neither $ORANGE nor $GREEN (swapped or unfilled)"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
    if [[ "$SDE_TEST_FAILURES" -ne 0 ]]; then
        grep '^CONSUMER pixel ' "$CASE_RUNTIME/consumer.log" | head -5 || true
        grep -E 'capture formats|add_buffer|negotiated|failed' "$CASE_RUNTIME/portal.log" | head -6 || true
    fi
    sde_test_case_stop
}

echo "=== ScreenCast stream colours ==="
run_renderer pixman
run_renderer gles2
sde_test_finish
