#!/usr/bin/env bash
# ci-tier: fast
# Window opacity / alpha-channel regression test (commit a0bfeaf and
# libgui-wayland commit e7b26ae).
#
# 1. Server-decorated alpha client (`libwm-window-opacity-test`):
#    Frame.cpp used to fill `buffers.background` (the scene rect behind the
#    client surface) with opaque palette grey. An alpha client therefore blended
#    against grey instead of what sat behind the window. This test places a
#    server-decorated alpha window directly over a pure red backdrop window and
#    asserts:
#      * 50% translucent blue blends with the red backdrop into purple (not grey),
#        while the server-drawn titlebar remains opaque;
#      * 0% alpha (fully transparent) reveals the pure red backdrop;
#      * disabling the alpha channel restores opaque rendering.
# 2. Real `Terminal` opacity (`[Window] Opacity=100`):
#    Launches Terminal over the red backdrop with Opacity=100 (opaque black),
#    rewrites Terminal.ini with Opacity=100 at runtime, and asserts that
#    Terminal reloads the setting and blends its background against the red
#    backdrop window behind it.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init window-opacity
sde_test_export_roots
sde_test_private_runtime_dir

"$SDE_ROOT/scripts/build-window-server.sh" >/dev/null
"$SDE_ROOT/scripts/build-tests.sh" libwm-window-opacity-test >/dev/null 2>&1 || true
TEST="$SDE_ROOT/build/test/libwm-window-opacity-test"
[[ -x "$TEST" ]] || { echo "SKIP: libwm-window-opacity-test not built"; exit 0; }

SESSION_DIR="$RUNTIME/session"
CONFIG_DIR="$RUNTIME/config"
mkdir -p "$SESSION_DIR/portal" "$CONFIG_DIR"
export LIBWM_SESSION_DIR="$SESSION_DIR"
export LIBWM_CONFIG_DIR="$CONFIG_DIR"

cat > "$RUNTIME/WindowServer.ini" <<'EOF'
[Effects]
AnimateWindows=false
[Placement]
Windows=Opacity Backdrop:100,100,360,240; Opacity Foreground:100,100,260,180; Terminal:100,100,360,240
EOF

sde_test_compositor SDE_XWAYLAND=0 LIBWM_SESSION_DIR="$SESSION_DIR" LIBWM_CONFIG_DIR="$CONFIG_DIR"

echo "=== 1. Server-decorated alpha client blending ==="
APP_STATUS=0
env WAYLAND_DISPLAY="$SOCK" \
    LIBWM_SESSION_DIR="$SESSION_DIR" \
    LIBWM_CONFIG_DIR="$CONFIG_DIR" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    timeout 20 "$TEST" > "$RUNTIME/opacity.log" 2>&1 || APP_STATUS=$?

cat "$RUNTIME/opacity.log"
sde_test_expect "the alpha-blending test client exited cleanly" test "$APP_STATUS" -eq 0
sde_test_check "$RUNTIME/opacity.log" 'OPACITY-TEST: phase1 titlebar=.* content_blend=' "50% translucent blue blended with the red backdrop behind the server frame"
sde_test_check "$RUNTIME/opacity.log" 'OPACITY-TEST: phase2 titlebar=.* transparent_content=' "fully transparent client content revealed the red backdrop while keeping the titlebar opaque"
sde_test_check "$RUNTIME/opacity.log" 'OPACITY-TEST: phase3 opaque_content=' "disabling the alpha channel restored opaque rendering"
sde_test_check "$RUNTIME/opacity.log" 'OPACITY-TEST: phase4 reenabled_alpha_content=' "re-enabling the alpha channel at runtime un-culled and blended with the backdrop"
sde_test_check "$RUNTIME/opacity.log" 'OPACITY-TEST: PASSED' "all LibGUI alpha-channel phases passed"

if [[ -x "$BUILD/bin/Terminal" ]]; then
    echo "=== 2. Terminal live background opacity reload ==="
    cat > "$CONFIG_DIR/Terminal.ini" <<'EOF'
[Window]
Opacity=255
EOF

    env WAYLAND_DISPLAY="$SOCK" \
        LIBWM_SESSION_DIR="$SESSION_DIR" \
        LIBWM_CONFIG_DIR="$CONFIG_DIR" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$TEST" --backdrop-for-terminal "$CONFIG_DIR/Terminal.ini" > "$RUNTIME/terminal-opacity.log" 2>&1 &
    BACKDROP_PID=$!
    SDE_TEST_CLIENT_PIDS+=("$BACKDROP_PID")

    sde_test_wait_log "$RUNTIME/terminal-opacity.log" '^BACKDROP_READY$' 100 || true

    env WAYLAND_DISPLAY="$SOCK" \
        LIBWM_SESSION_DIR="$SESSION_DIR" \
        LIBWM_CONFIG_DIR="$CONFIG_DIR" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$BUILD/bin/Terminal" -e "sleep 30" > "$RUNTIME/terminal.log" 2>&1 &
    TERM_PID=$!
    SDE_TEST_CLIENT_PIDS+=("$TERM_PID")

    BACKDROP_STATUS=0
    for _ in $(seq 1 120); do
        if ! kill -0 "$BACKDROP_PID" 2>/dev/null; then
            wait "$BACKDROP_PID" || BACKDROP_STATUS=$?
            break
        fi
        sleep 0.1
    done
    sde_test_kill "$TERM_PID"
    sde_test_kill "$BACKDROP_PID"

    cat "$RUNTIME/terminal-opacity.log"
    sde_test_expect "Terminal opacity verification exited cleanly" test "$BACKDROP_STATUS" -eq 0
    sde_test_check "$RUNTIME/terminal-opacity.log" 'OPACITY-TEST: terminal opaque sample=' "Terminal started with an opaque background at Opacity=255"
    sde_test_check "$RUNTIME/terminal-opacity.log" 'OPACITY-TEST: terminal translucent sample=' "Terminal reloaded Opacity=100 and blended its background over the red backdrop"
fi

sde_test_stop_compositor
sde_test_no_fault "$RUNTIME/comp.log" "$RUNTIME/opacity.log"
sde_test_finish "$RUNTIME/opacity.log"
