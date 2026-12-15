#!/usr/bin/env bash
# ci-tier: fast
# The compositor's org.freedesktop.a11y.Manager (KeyboardMonitor +
# PointerLocator), the Wayland screen-reader keyboard path.
#
# A fake screen reader owns org.gnome.Orca.KeyboardMonitor on a private session
# bus, calls the compositor's methods, and receives KeyEvent signals. A focused
# LibGUI window reports the keys it receives, so the test can assert both halves:
#   * WatchKeyboard reports the key and still delivers it to the app;
#   * SetKeyGrabs reports the key and does not deliver it to the app;
#   * a caller that does not own the Orca name gets AccessDenied;
#   * QueryPointer identifies the window under the pointer.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init a11y-keyboard-monitor
sde_test_export_roots
sde_test_private_runtime_dir

if ! command -v dbus-daemon >/dev/null; then
    echo "SKIP: dbus-daemon is not installed"
    exit 0
fi

"$SDE_ROOT/scripts/build-window-server.sh" >/dev/null
"$SDE_ROOT/scripts/build-target.sh" a11y-keyboard-monitor-test >/dev/null
"$SDE_ROOT/scripts/build-tests.sh" libwm-keyboard-monitor-test >/dev/null 2>&1 || true

TOOL="$SDE_ROOT/build/a11y-test/a11y-keyboard-monitor-test"
APP="$SDE_ROOT/build/test/libwm-keyboard-monitor-test"
VI="$(sde_test_vi)"
[[ -x "$TOOL" ]] || { echo "SKIP: $TOOL was not built"; exit 0; }
[[ -x "$APP" ]] || { echo "SKIP: $APP was not built"; exit 0; }

DBUS_INFO="$(dbus-daemon --session --fork --print-address=1 --print-pid=1)"
DBUS_SESSION_BUS_ADDRESS="$(sed -n '1p' <<<"$DBUS_INFO")"
export DBUS_SESSION_BUS_ADDRESS
DBUS_PID="$(sed -n '2p' <<<"$DBUS_INFO")"
sde_test_cleanup_extra() { kill "$DBUS_PID" 2>/dev/null || true; }

sde_test_compositor SDE_XWAYLAND=0

APP_LOG="$RUNTIME/app.log"
env WAYLAND_DISPLAY="$SOCK" LIBWM_APP_BIN_DIR="$BUILD/bin" \
    DBUS_SESSION_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS" \
    "$APP" > "$APP_LOG" 2>&1 &
APP_PID=$!
SDE_TEST_CLIENT_PIDS+=("$APP_PID")

sde_test_wait_log "$RUNTIME/comp.log" "toplevel mapped title='Keyboard Monitor Test'" 100 || true
# Give the app focus (a new toplevel is focused on map, but let the seat settle).
sleep 0.5

# Each call creates a new virtual keyboard. The focused app must bind its new
# wl_keyboard before it can receive keys, so warm up with a harmless Shift (as
# the other input tests do); otherwise, under load, the press raced the
# capability change and only the release arrived.
inject_key() {
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --key 42 press --key 42 release --sleep 400 \
        --key 30 press --sleep 60 --key 30 release --linger 100 >/dev/null 2>&1 || true
}

# Presses of the injected key only (evdev KEY_A is the app's key=73): the Shift
# warm-up is not grabbed, so it reaches the app and must not be counted.
app_key_downs() { grep -c 'APP KEY down key=73 ' "$APP_LOG" 2>/dev/null || true; }

wait_ready() {
    local log="$1"
    for _ in $(seq 1 100); do
        grep -q '^READY$' "$log" 2>/dev/null && return 0
        sleep 0.05
    done
    return 1
}

run_screen_reader() {
    local log="$1"
    shift
    env DBUS_SESSION_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS" "$TOOL" "$@" > "$log" 2>&1 &
    READER_PID=$!
    wait_ready "$log" || true
}

echo "=== WatchKeyboard: reported and still delivered ==="
WATCH_LOG="$RUNTIME/watch.log"
run_screen_reader "$WATCH_LOG" --watch 3000
sleep 0.2
BEFORE_DOWN="$(app_key_downs)"
inject_key
wait "$READER_PID" 2>/dev/null || true
# The app logs asynchronously; give it time to catch up.
for _ in $(seq 1 30); do
    [[ "$(app_key_downs)" -gt "$BEFORE_DOWN" ]] && break
    sleep 0.1
done
AFTER_DOWN="$(app_key_downs)"

sde_test_expect "the screen reader saw the key press" grep -q 'KEY released=0 .*keysym=97 ' "$WATCH_LOG"
sde_test_expect "the screen reader saw the key release" grep -q 'KEY released=1 .*keysym=97 ' "$WATCH_LOG"
sde_test_expect "the app also received the watched key" test "$((AFTER_DOWN - BEFORE_DOWN))" -ge 1

echo "=== SetKeyGrabs: reported, not delivered ==="
GRAB_LOG="$RUNTIME/grab.log"
run_screen_reader "$GRAB_LOG" --grab 3000 97
sleep 0.2
BEFORE_GRAB="$(app_key_downs)"
inject_key
wait "$READER_PID" 2>/dev/null || true
sleep 1 # time for a (wrongly) delivered key to reach the app's log
AFTER_GRAB="$(app_key_downs)"

sde_test_expect "the screen reader saw the grabbed key" grep -q 'KEY released=0 .*keysym=97 ' "$GRAB_LOG"
sde_test_expect "the app did not receive the grabbed key" test "$((AFTER_GRAB - BEFORE_GRAB))" -eq 0

echo "=== access control ==="
DENIED_LOG="$RUNTIME/denied.log"
env DBUS_SESSION_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS" "$TOOL" --denied > "$DENIED_LOG" 2>&1 || true
sde_test_expect "a caller without the Orca name is denied" grep -q 'AccessDenied' "$DENIED_LOG"

echo "=== PointerLocator ==="
env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 --move 300 200 --sleep 50 --linger 100 >/dev/null 2>&1 || true
POINTER_LOG="$RUNTIME/pointer.log"
env DBUS_SESSION_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS" "$TOOL" --pointer > "$POINTER_LOG" 2>&1 || true
sde_test_expect "QueryPointer returned a pid" grep -qE '^POINTER .* pid=[1-9][0-9]*$' "$POINTER_LOG"
sde_test_expect "QueryPointer returned window-relative coordinates" grep -qE '^POINTER x=[0-9.]+ y=[0-9.]+ pid=' "$POINTER_LOG"

sde_test_no_fault "$RUNTIME/comp.log" "$APP_LOG"
sde_test_finish "$APP_LOG" "$WATCH_LOG" "$GRAB_LOG" "$DENIED_LOG" "$POINTER_LOG"
