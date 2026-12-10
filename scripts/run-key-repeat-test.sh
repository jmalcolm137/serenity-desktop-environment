#!/usr/bin/env bash
# Headless key-repeat regression test.
#
# wl_keyboard leaves repeat to the client: the compositor advertises
# [Keyboard] RepeatRate/RepeatDelay as wl_keyboard.repeat_info and forwards one
# press and one release per physical keystroke. Repeating in the compositor as
# well would double the rate in every toolkit that repeats (GTK, Qt, LibWM),
# which is why the compositor's repeat timer was removed (dbb7b00). This test
# holds a key through the wlroots virtual-keyboard protocol and asserts the
# focused client is told the configured rate and delay, receives the held key as
# exactly one press and one release, and that RepeatRate=0 is advertised as 0.
# run-key-repeat-ownership-test.sh covers the client side (LibWM repeats once).
#
# Runs entirely headless (no host compositor, no DRM), so it is CI-friendly.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
LIBGUI_WAYLAND_ROOT="${LIBGUI_WAYLAND_ROOT:-$SDE_ROOT/../libgui-wayland}"
SERENITY="${SERENITY:-$LIBGUI_WAYLAND_ROOT/serenity}"
BUILD="${BUILD:-$LIBGUI_WAYLAND_ROOT/build/lagom}"
WLROOTS_SRC="${WLROOTS_SRC:-$SDE_ROOT/third_party/wlroots}"
COMP="$SDE_ROOT/build/WindowServer/WindowServer"
TOOLS_BUILD="$SDE_ROOT/build/key-repeat-test"
BACKSPACE=14 # evdev KEY_BACKSPACE

"$SDE_ROOT/scripts/build-window-server.sh" >/dev/null

mkdir -p "$TOOLS_BUILD"
XDG_XML="$(pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml"
VK_XML="$WLROOTS_SRC/protocol/virtual-keyboard-unstable-v1.xml"
VP_XML="$WLROOTS_SRC/protocol/wlr-virtual-pointer-unstable-v1.xml"

wayland-scanner client-header "$XDG_XML" "$TOOLS_BUILD/xdg-shell-client-protocol.h"
wayland-scanner private-code  "$XDG_XML" "$TOOLS_BUILD/xdg-shell-protocol.c"
wayland-scanner client-header "$VK_XML" "$TOOLS_BUILD/virtual-keyboard-unstable-v1-client-protocol.h"
wayland-scanner private-code  "$VK_XML" "$TOOLS_BUILD/virtual-keyboard-unstable-v1-protocol.c"
wayland-scanner client-header "$VP_XML" "$TOOLS_BUILD/wlr-virtual-pointer-unstable-v1-client-protocol.h"
wayland-scanner private-code  "$VP_XML" "$TOOLS_BUILD/wlr-virtual-pointer-unstable-v1-protocol.c"

cc -O2 -I "$TOOLS_BUILD" \
    "$SDE_ROOT/Tools/testing/key-repeat-test.c" \
    "$TOOLS_BUILD/xdg-shell-protocol.c" \
    $(pkg-config --cflags --libs wayland-client) \
    -o "$TOOLS_BUILD/key-repeat-test"
cc -O2 -I "$TOOLS_BUILD" \
    "$SDE_ROOT/Tools/testing/virtual-input-test.c" \
    "$TOOLS_BUILD/virtual-keyboard-unstable-v1-protocol.c" \
    "$TOOLS_BUILD/wlr-virtual-pointer-unstable-v1-protocol.c" \
    $(pkg-config --cflags --libs wayland-client xkbcommon) \
    -o "$TOOLS_BUILD/virtual-input-test"

RUNTIME="$(mktemp -d "${TMPDIR:-/tmp}/sde-repeat.XXXXXX")"
chmod 700 "$RUNTIME"
export SDE_STATE_DIR="$RUNTIME"

COMP_PID=""
cleanup() {
    [[ -n "$COMP_PID" ]] && kill "$COMP_PID" 2>/dev/null || true
    [[ -n "$COMP_PID" ]] && wait "$COMP_PID" 2>/dev/null || true
    # D8 (docs/03): unlink the compositor socket(s) this run created.
    rm -f "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"/sde-*-$$* "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"/sde-*-$$*.lock 2>/dev/null || true
    for _ in $(seq 1 60); do kill -0 "${COMP_PID:-${CP:-}}" 2>/dev/null || break; sleep 0.05; done; rm -rf "$RUNTIME"
}
trap cleanup EXIT

# Start a headless compositor with the given [Keyboard] repeat settings, hold the
# key for $hold_ms, and echo "presses first last" summarised from the client.
run_case() {
    local suffix="$1" rate="$2" delay="$3" hold_ms="$4"
    local sock="sde-repeat-$suffix-$$"
    local client_log="$RUNTIME/client-$suffix.log"
    local comp_log="$RUNTIME/comp-$suffix.log"

    cat > "$RUNTIME/input.ini" <<EOF
[Keyboard]
Layouts=us
RepeatDelay=$delay
RepeatRate=$rate
EOF

    env -u WAYLAND_DISPLAY -u DISPLAY \
        WLR_BACKENDS=headless \
        WLR_HEADLESS_OUTPUTS=1 \
        LIBWM_WM_PORTAL_PATH="$RUNTIME/wm-$suffix" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$COMP" -n "$sock" > "$comp_log" 2>&1 &
    COMP_PID=$!
    for _ in $(seq 1 80); do
        [[ -e "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/$sock" ]] && break
        sleep 0.1
    done
    sleep 0.3

    # The client maps a toplevel to get keyboard focus and records key events.
    env WAYLAND_DISPLAY="$sock" "$TOOLS_BUILD/key-repeat-test" \
        --key "$BACKSPACE" --duration "$((hold_ms + 2000))" > "$client_log" 2>&1 &
    local client_pid=$!
    sleep 1

    # Hold the key (no release) long enough for repeat to fire several times.
    # The virtual keyboard is created by this client, so warm up with a harmless
    # Shift press (ignored by the receiver) and a short pause: the focused client
    # needs one round-trip to acquire its wl_keyboard before it can receive keys,
    # otherwise the very first press races the capability change and is dropped.
    env WAYLAND_DISPLAY="$sock" "$TOOLS_BUILD/virtual-input-test" \
        --key 42 press --key 42 release --sleep 400 \
        --key "$BACKSPACE" press --sleep "$hold_ms" --key "$BACKSPACE" release \
        > "$RUNTIME/input-$suffix.log" 2>&1 || true

    wait "$client_pid" 2>/dev/null || true
    kill "$COMP_PID" 2>/dev/null || true
    wait "$COMP_PID" 2>/dev/null || true
    COMP_PID=""

    cat "$client_log" >&2
    local summary info
    summary="$(grep 'key-repeat-test: summary' "$client_log" || true)"
    info="$(grep 'key-repeat-test: repeat_info' "$client_log" | tail -1 || true)"
    local presses releases rate delay
    presses="$(sed -n 's/.*presses=\([0-9]*\).*/\1/p' <<<"$summary")"
    releases="$(sed -n 's/.*releases=\([0-9]*\).*/\1/p' <<<"$summary")"
    rate="$(sed -n 's/.*rate=\([0-9-]*\).*/\1/p' <<<"$info")"
    delay="$(sed -n 's/.*delay=\([0-9-]*\).*/\1/p' <<<"$info")"
    echo "${presses:-0} ${releases:-0} ${rate:-none} ${delay:-none}"
}

fail=0
expect() {
    if [[ "$2" == "$3" ]]; then
        echo "  ok: $1 ($2)"
    else
        echo "  FAIL: $1: got '$2', expected '$3'"
        fail=1
    fi
}

echo "=== (A) the configured rate and delay are advertised; the compositor does not repeat ==="
read -r presses releases rate delay <<<"$(run_case fast 20 200 1500)"
expect "repeat_info rate" "$rate" 20
expect "repeat_info delay" "$delay" 200
# Held for 1.5s at 20/s after a 200ms delay: a compositor-side repeat would
# deliver ~26 presses.
expect "presses for one held keystroke" "$presses" 1
expect "releases for one held keystroke" "$releases" 1

echo "=== (B) RepeatRate=0 is advertised as no repeat ==="
read -r presses releases rate delay <<<"$(run_case off 0 200 1500)"
expect "repeat_info rate" "$rate" 0
expect "presses for one held keystroke" "$presses" 1

if [[ "$fail" -ne 0 ]]; then
    echo "==> key repeat test FAILED"
    exit 1
fi
echo "==> key repeat test PASSED"
