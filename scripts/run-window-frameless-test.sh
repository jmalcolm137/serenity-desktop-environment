#!/usr/bin/env bash
# ci-tier: fast
# Window::set_frameless / serenity_toplevel.set_frameless regression test
# (commit 9d176d7 and libgui-wayland commit 6e2465b).
#
# 1. Controlled LibGUI client (`libwm-window-frameless-test`):
#    * a window created with `set_frameless(true)` before `show()` maps without
#      a server-side titlebar or border;
#    * a normal window starts with a server-drawn titlebar and border;
#    * a frameless window can place itself with Window::move_to() (the new
#      serenity_toplevel.set_position request; CatDog roams with it);
#    * calling `set_frameless(true)` at runtime hides the server-side frame and
#      zeroes its insets so client content fills from (0, 0);
#    * clicking in the former titlebar band reaches the client widget instead of
#      being intercepted by `hit_test_frame()`;
#    * calling `set_frameless(false)` at runtime restores the server-drawn frame.
# 2. Real `Eyes -h` (`--hide-window`) demo:
#    Launches `Eyes -h` over a pure red backdrop window and asserts that the
#    compositor honours `frameless=true` and the top-left corner (where a
#    server-side titlebar would otherwise sit) reveals the red backdrop while
#    the eye itself renders normally.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init window-frameless
sde_test_export_roots
sde_test_private_runtime_dir

"$SDE_ROOT/scripts/build-window-server.sh" >/dev/null
"$SDE_ROOT/scripts/build-tests.sh" libwm-window-frameless-test >/dev/null 2>&1 || true
TEST="$SDE_ROOT/build/test/libwm-window-frameless-test"
[[ -x "$TEST" ]] || { echo "SKIP: libwm-window-frameless-test not built"; exit 0; }
VI="$(sde_test_vi)"

SESSION_DIR="$RUNTIME/session"
mkdir -p "$SESSION_DIR/portal"
export LIBWM_SESSION_DIR="$SESSION_DIR"

cat > "$RUNTIME/WindowServer.ini" <<'EOF'
[Effects]
AnimateWindows=false
[Placement]
Windows=Frameless Backdrop:100,100,240,180; Frameless Target:100,100,240,180; Frameless Initial:400,100,200,150; Eyes:100,100,150,100
EOF

sde_test_compositor SDE_XWAYLAND=0 LIBWM_SESSION_DIR="$SESSION_DIR"

echo "=== 1. LibGUI initial frameless, runtime set_frameless toggle, and hit-test ==="
env WAYLAND_DISPLAY="$SOCK" \
    LIBWM_SESSION_DIR="$SESSION_DIR" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    "$TEST" > "$RUNTIME/frameless.log" 2>&1 &
TEST_PID=$!
SDE_TEST_CLIENT_PIDS+=("$TEST_PID")

if sde_test_wait_log "$RUNTIME/frameless.log" '^FRAMELESS_READY_FOR_CLICK$' 100; then
    # Click at (180, 110) — offset (80, 10) inside "Frameless Target" (100, 100, 240, 180),
    # right inside the former 22px titlebar band.
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --move 180 110 --sleep 80 \
        --button 0x110 press --sleep 60 --button 0x110 release --linger 200 \
        >/dev/null 2>&1 || true
fi

APP_STATUS=0
for _ in $(seq 1 100); do
    if ! kill -0 "$TEST_PID" 2>/dev/null; then
        wait "$TEST_PID" || APP_STATUS=$?
        break
    fi
    sleep 0.1
done
sde_test_kill "$TEST_PID"

cat "$RUNTIME/frameless.log"
sde_test_expect "the frameless test client exited cleanly" test "$APP_STATUS" -eq 0
sde_test_check "$RUNTIME/frameless.log" 'FRAMELESS-TEST: step1 ' "initial framed and initial frameless windows rendered as expected"
sde_test_check "$RUNTIME/frameless.log" 'FRAMELESS-TEST: move position=600,300' "a frameless window moved itself with Window::move_to()"
sde_test_check "$RUNTIME/frameless.log" 'FRAMELESS-TEST: step2 ' "set_frameless(true) at runtime hid the server-side frame"
sde_test_check "$RUNTIME/frameless.log" 'FRAMELESS-TEST: client mousedown at 80,10' "a click in the former titlebar band reached the frameless client widget"
sde_test_check "$RUNTIME/frameless.log" 'FRAMELESS-TEST: step3 ' "set_frameless(false) at runtime restored the server-side frame"
sde_test_check "$RUNTIME/frameless.log" 'FRAMELESS-TEST: PASSED' "all LibGUI frameless checks passed"
sde_test_check "$RUNTIME/comp.log" 'toplevel wm_id=[0-9]+ decoration mode=client-side' "the compositor logged client-side (frameless) decoration mode"
sde_test_check "$RUNTIME/comp.log" 'toplevel wm_id=[0-9]+ decoration mode=server-side' "the compositor logged server-side (framed) decoration mode"

if [[ -x "$BUILD/bin/Eyes" ]]; then
    echo "=== 2. Eyes -h (--hide-window) frameless rendering ==="
    env WAYLAND_DISPLAY="$SOCK" \
        LIBWM_SESSION_DIR="$SESSION_DIR" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$TEST" --backdrop-for-eyes > "$RUNTIME/eyes-frameless.log" 2>&1 &
    BACKDROP_PID=$!
    SDE_TEST_CLIENT_PIDS+=("$BACKDROP_PID")

    sde_test_wait_log "$RUNTIME/eyes-frameless.log" '^EYES_BACKDROP_READY$' 100 || true

    env WAYLAND_DISPLAY="$SOCK" \
        LIBWM_SESSION_DIR="$SESSION_DIR" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$BUILD/bin/Eyes" -h > "$RUNTIME/eyes.log" 2>&1 &
    EYES_PID=$!
    SDE_TEST_CLIENT_PIDS+=("$EYES_PID")

    EYES_STATUS=0
    for _ in $(seq 1 100); do
        if ! kill -0 "$BACKDROP_PID" 2>/dev/null; then
            wait "$BACKDROP_PID" || EYES_STATUS=$?
            break
        fi
        sleep 0.1
    done
    sde_test_kill "$EYES_PID"
    sde_test_kill "$BACKDROP_PID"

    cat "$RUNTIME/eyes-frameless.log"
    sde_test_expect "Eyes -h frameless verification exited cleanly" test "$EYES_STATUS" -eq 0
    sde_test_check "$RUNTIME/eyes-frameless.log" 'FRAMELESS-TEST: eyes_h top_corner=' "Eyes -h rendered without a server-side titlebar over the red backdrop"
fi

sde_test_stop_compositor
sde_test_no_fault "$RUNTIME/comp.log" "$RUNTIME/frameless.log"
sde_test_finish "$RUNTIME/frameless.log"
