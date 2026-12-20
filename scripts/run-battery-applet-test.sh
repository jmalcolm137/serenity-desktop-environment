#!/usr/bin/env bash
# Headless BatteryApplet test.
#
# The applet reads the Linux power-supply class (sysfs). To make the result
# deterministic we point it at a fixture directory with --power-supply-root. The
# compositor runs headless and spawns the applet, so this is CI-friendly.
#
# It asserts:
#   * the reader reports the fixture battery (capacity and state), and the
#     "no battery" case when the directory is empty;
#   * the applet maps as the "serenity-applet:Battery" layer surface;
#   * the compositor places it in the Taskbar's applet area (the fallback
#     bottom-right of the usable area, since no Taskbar runs here).
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
LIBGUI_WAYLAND_ROOT="${LIBGUI_WAYLAND_ROOT:-$SDE_ROOT/../libgui-wayland}"
SERENITY="${SERENITY:-$LIBGUI_WAYLAND_ROOT/serenity}"
BUILD="${BUILD:-$LIBGUI_WAYLAND_ROOT/build/lagom}"
COMP="$SDE_ROOT/build/WindowServer/WindowServer"
APPLET="$SDE_ROOT/build/BatteryApplet/BatteryApplet"

"$SDE_ROOT/scripts/build-window-server.sh" >/dev/null
"$SDE_ROOT/scripts/build-battery-applet.sh" >/dev/null

RUNTIME="$(mktemp -d "${TMPDIR:-/tmp}/sde-battery.XXXXXX")"
export SDE_STATE_DIR="$RUNTIME"
chmod 700 "$RUNTIME"

# A writable backlight fixture so the brightness slider and keyboard keys can be
# checked headlessly (the real /sys/class/backlight needs logind).
BACKLIGHT="$RUNTIME/backlight"
mkdir -p "$BACKLIGHT/intel_backlight"
echo raw > "$BACKLIGHT/intel_backlight/type"
echo 1000 > "$BACKLIGHT/intel_backlight/max_brightness"
echo 500 > "$BACKLIGHT/intel_backlight/brightness"
trap 'for _ in $(seq 1 60); do kill -0 "${COMP_PID:-${CP:-}}" 2>/dev/null || break; sleep 0.05; done; rm -rf "$RUNTIME"; rm -f "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"/sde-*-$$* "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"/sde-*-$$*.lock 2>/dev/null || true' EXIT

fail=0
check() {
    if grep -qF "$1" "$2"; then
        echo "  ok: $1"
    else
        echo "  MISSING ($2): $1"
        fail=1
    fi
}
check_absent() {
    if grep -qF "$1" "$2"; then
        echo "  UNEXPECTED ($2): $1"
        fail=1
    else
        echo "  ok (absent): $1"
    fi
}

# Runs the applet against `fixture` and prints the compositor log path.
run_case() {
    local fixture="$1"
    local log="$2"
    local sock="sde-battery-$$-$RANDOM"

    env -u WAYLAND_DISPLAY -u DISPLAY \
        WLR_BACKENDS=headless \
        WLR_HEADLESS_OUTPUTS=1 \
        LIBWM_WM_PORTAL_PATH="$RUNTIME/wm" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$COMP" -n "$sock" -s "$APPLET --power-supply-root $fixture --backlight-root $BACKLIGHT" > "$log" 2>&1 &
    local comp_pid=$!

    for _ in $(seq 1 50); do
        [[ -e "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/$sock" ]] && break
        sleep 0.1
    done
    sleep 3

    pkill -P "$comp_pid" 2>/dev/null || true
    kill "$comp_pid" 2>/dev/null || true
    wait "$comp_pid" 2>/dev/null || true
}

# A charging battery: 42% (2.1 Ah of 5.0 Ah), 5:48 until full at 0.5 A.
FIXTURE="$RUNTIME/power_supply"
mkdir -p "$FIXTURE/BAT0"
echo Battery > "$FIXTURE/BAT0/type"
echo 1 > "$FIXTURE/BAT0/present"
echo 42 > "$FIXTURE/BAT0/capacity"
echo Charging > "$FIXTURE/BAT0/status"
echo TestBattery > "$FIXTURE/BAT0/model_name"
echo 2100000 > "$FIXTURE/BAT0/charge_now"
echo 5000000 > "$FIXTURE/BAT0/charge_full"
echo 500000 > "$FIXTURE/BAT0/current_now"

run_case "$FIXTURE" "$RUNTIME/charging.log"
echo "--- charging fixture ---"
grep -E "BatteryApplet|serenity-applet" "$RUNTIME/charging.log" || true
echo "=== BatteryApplet: charging fixture ==="
check "BatteryApplet: 1 batteries, 42%, Charging" "$RUNTIME/charging.log"
check "layer surface namespace='serenity-applet:Battery' layer=top" "$RUNTIME/charging.log"
check "AppletManager: applet area size 50x19 (1 applets: Battery,)" "$RUNTIME/charging.log"

# A worn battery that reports Full. Some drivers derive `capacity` from the
# design capacity (79% here), but the state of charge is 100%.
FULL="$RUNTIME/full"
mkdir -p "$FULL/BAT0"
echo Battery > "$FULL/BAT0/type"
echo 1 > "$FULL/BAT0/present"
echo 79 > "$FULL/BAT0/capacity"
echo Full > "$FULL/BAT0/status"
echo TestBattery > "$FULL/BAT0/model_name"
echo 3427000 > "$FULL/BAT0/charge_now"
echo 3412000 > "$FULL/BAT0/charge_full"
run_case "$FULL" "$RUNTIME/full.log"
echo "--- full fixture ---"
grep -E "BatteryApplet|serenity-applet" "$RUNTIME/full.log" || true
echo "=== BatteryApplet: full battery ==="
check "BatteryApplet: 1 batteries, 100%, Fully charged" "$RUNTIME/full.log"

# An empty directory: no battery.
EMPTY="$RUNTIME/empty"
mkdir -p "$EMPTY"
run_case "$EMPTY" "$RUNTIME/empty.log"
echo "--- empty fixture ---"
grep -E "BatteryApplet|serenity-applet" "$RUNTIME/empty.log" || true
echo "=== BatteryApplet: no battery ==="
check "BatteryApplet: no battery" "$RUNTIME/empty.log"
check "layer surface namespace='serenity-applet:Battery' layer=top" "$RUNTIME/empty.log"

# No power-supply class at all (a plug-in desktop, a container): the applet must
# treat that as mains power, say so once rather than every poll, and still map.
ABSENT="$RUNTIME/absent"   # deliberately never created
run_case "$ABSENT" "$RUNTIME/absent.log"
echo "--- absent power-supply class ---"
grep -E "BatteryApplet|serenity-applet" "$RUNTIME/absent.log" || true
echo "=== BatteryApplet: no power-supply class ==="
check "no power-supply class at" "$RUNTIME/absent.log"
# Once, not once per poll: the message used to be logged on every 5s refresh.
occurrences="$(grep -c "no power-supply class at" "$RUNTIME/absent.log" 2>/dev/null || echo 0)"
if [[ "$occurrences" -le 1 ]]; then
    echo "  ok: the missing power-supply class is reported once (not per poll)"
else
    echo "  MISSING: reported $occurrences times"
    fail=1
fi
check "layer surface namespace='serenity-applet:Battery' layer=top" "$RUNTIME/absent.log"
# The old wording read as a fault; a desktop on mains is not one.
if grep -q "unable to read the power-supply class" "$RUNTIME/absent.log"; then
    echo "  MISSING: still reports the desktop case as an error"
    fail=1
else
    echo "  ok: the desktop case is not reported as an error"
fi

# An applet may start while the display is blanked (DPMS off). With no enabled
# output the compositor clears the primary output; it used to refuse the layer
# surface and the client died with "unknown wl_surface". It must instead accept
# the surface and configure it when the output comes back.
"$SDE_ROOT/scripts/build-tools.sh" >/dev/null
SDE_DPMS="$SDE_ROOT/build/tools/sde-dpms"
DPMS_SOCK="sde-battery-dpms-$$-$RANDOM"
DPMS_LOG="$RUNTIME/dpms.log"
DPMS_APPLET_LOG="$RUNTIME/dpms-applet.log"
env -u WAYLAND_DISPLAY -u DISPLAY \
    WLR_BACKENDS=headless \
    WLR_HEADLESS_OUTPUTS=1 \
    LIBWM_WM_PORTAL_PATH="$RUNTIME/wm" \
    SDE_BACKLIGHT_ROOT="$BACKLIGHT" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    "$COMP" -n "$DPMS_SOCK" > "$DPMS_LOG" 2>&1 &
dpms_comp_pid=$!
for _ in $(seq 1 50); do
    [[ -e "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/$DPMS_SOCK" ]] && break
    sleep 0.1
done
env WAYLAND_DISPLAY="$DPMS_SOCK" "$SDE_DPMS" off >/dev/null 2>&1 || true
sleep 0.5
env WAYLAND_DISPLAY="$DPMS_SOCK" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    LIBWM_TRACE=1 \
    "$APPLET" --power-supply-root "$FIXTURE" --backlight-root "$BACKLIGHT" > "$DPMS_APPLET_LOG" 2>&1 &
dpms_applet_pid=$!
sleep 2
if kill -0 "$dpms_applet_pid" 2>/dev/null; then
    echo "  ok: the applet stays up while the display is off"
else
    echo "  MISSING: the applet died while the display was off"
    fail=1
fi
env WAYLAND_DISPLAY="$DPMS_SOCK" "$SDE_DPMS" on >/dev/null 2>&1 || true
sleep 2
echo "=== BatteryApplet: starting while DPMS-off ==="
check "BatteryApplet: 1 batteries, 42%, Charging" "$DPMS_APPLET_LOG"
check "BatteryApplet: backlight intel_backlight at 50%" "$DPMS_APPLET_LOG"
check "layer surface namespace='serenity-applet:Battery' layer=top" "$DPMS_LOG"
check "layer configure 50x16" "$DPMS_APPLET_LOG"
check_absent "unknown wl_surface" "$DPMS_APPLET_LOG"

VI="$("$SDE_ROOT/scripts/build-virtual-input.sh" 2>/dev/null | tail -1)"
read -r BX BY <<< "$(sed -n "s/.*'Battery' [0-9]*x[0-9]*+\([0-9]*\),\([0-9]*\).*/\1 \2/p" "$DPMS_LOG" | tail -1)"
if [[ -n "${BX:-}" && -n "${BY:-}" && -x "$VI" ]]; then
    # The brightness keys are global hardware controls, independent of focus:
    # KEY_BRIGHTNESSUP (evdev 225) -> 50% + 5% = 55%, then KEY_BRIGHTNESSDOWN
    # (evdev 224) -> 50% again.
    echo 500 > "$BACKLIGHT/intel_backlight/brightness"
    env WAYLAND_DISPLAY="$DPMS_SOCK" "$VI" --extent 1280 720 \
        --key 225 press --sleep 40 --key 225 release --linger 200 >/dev/null 2>&1 || true
    sleep 0.3
    if [[ "$(cat "$BACKLIGHT/intel_backlight/brightness")" == 550 ]]; then
        echo "  ok: brightness-up key raises the backlight (50% -> 55%)"
    else
        echo "  FAIL: brightness-up key left backlight at $(cat "$BACKLIGHT/intel_backlight/brightness"), expected 550"
        fail=1
    fi
    env WAYLAND_DISPLAY="$DPMS_SOCK" "$VI" --extent 1280 720 \
        --key 224 press --sleep 40 --key 224 release --linger 200 >/dev/null 2>&1 || true
    sleep 0.3
    if [[ "$(cat "$BACKLIGHT/intel_backlight/brightness")" == 500 ]]; then
        echo "  ok: brightness-down key lowers the backlight (55% -> 50%)"
    else
        echo "  FAIL: brightness-down key left backlight at $(cat "$BACKLIGHT/intel_backlight/brightness"), expected 500"
        fail=1
    fi

    # Left-click the applet, click the brightness slider at 80% of its track,
    # and check the backlight follows (50% -> 80% = raw 800 of 1000).
    env WAYLAND_DISPLAY="$DPMS_SOCK" "$VI" --extent 1280 720 \
        --move "$((BX + 8))" "$((BY + 8))" --sleep 100 \
        --button 0x110 press --sleep 60 --button 0x110 release --linger 300 \
        >/dev/null 2>&1 || true
    sleep 0.5
    read -r PX PY PW PH <<< "$(sed -n "s/.*popup shown at \([0-9-]*\),\([0-9-]*\) (\([0-9]*\)x\([0-9]*\)).*/\1 \2 \3 \4/p" "$DPMS_APPLET_LOG" | tail -1)"
    if [[ -n "${PX:-}" && -n "${PY:-}" && -n "${PW:-}" && -n "${PH:-}" ]]; then
        # Slider rect is (10, PH-30) size (PW-20, 20); its jump-to-cursor track
        # maps local x = 10 + fraction * (PW-40) to min + (max-min)*fraction.
        SX=$((PX + 10 + 10 + (PW - 40) * 80 / 100))
        SY=$((PY + PH - 20))
        echo 500 > "$BACKLIGHT/intel_backlight/brightness"
        env WAYLAND_DISPLAY="$DPMS_SOCK" "$VI" --extent 1280 720 \
            --move "$SX" "$SY" --sleep 100 --button 0x110 press --sleep 60 --button 0x110 release --linger 200 \
            >/dev/null 2>&1 || true
        sleep 0.4
        slider_raw="$(cat "$BACKLIGHT/intel_backlight/brightness")"
        if (( slider_raw >= 750 && slider_raw <= 850 )); then
            echo "  ok: brightness slider changes the backlight (raw 500 -> $slider_raw at ~80%)"
        else
            echo "  FAIL: brightness slider left backlight at $slider_raw (popup $PX,$PY ${PW}x${PH}; clicked $SX,$SY)"
            fail=1
        fi

        # While the popup is open, an external brightness change (a key press)
        # must reach the slider promptly, not wait for the 5 s battery poll.
        echo 800 > "$BACKLIGHT/intel_backlight/brightness"
        sleep 0.3
        env WAYLAND_DISPLAY="$DPMS_SOCK" "$VI" --extent 1280 720 \
            --key 224 press --sleep 40 --key 224 release --linger 200 >/dev/null 2>&1 || true
        for _ in $(seq 1 15); do
            grep -qF "BatteryApplet: backlight intel_backlight at 75%" "$DPMS_APPLET_LOG" && break
            sleep 0.1
        done
        if grep -qF "BatteryApplet: backlight intel_backlight at 75%" "$DPMS_APPLET_LOG" && [[ "$(cat "$BACKLIGHT/intel_backlight/brightness")" == 750 ]]; then
            echo "  ok: the open popup slider follows a brightness-key change promptly (80% -> 75%)"
        else
            echo "  FAIL: the open popup did not update promptly after the brightness key"
            fail=1
        fi
    else
        echo "  FAIL: could not find the Battery popup geometry in the applet log"
        fail=1
    fi

    # Right-clicking the applet must open its context menu next to the applet in
    # the bottom-right applet area, not near (0, 0) at the top-left of the screen.
    env WAYLAND_DISPLAY="$DPMS_SOCK" "$VI" --extent 1280 720 \
        --move "$((BX + 8))" "$((BY + 8))" --sleep 100 \
        --button 0x111 press --sleep 60 --button 0x111 release --linger 300 \
        >/dev/null 2>&1 || true
    sleep 0.5
    echo "=== BatteryApplet: right-click context menu position ==="
    grep -E "menu layer .* created" "$DPMS_APPLET_LOG" || true
    read -r MX MY <<< "$(sed -n "s/.*menu layer [0-9]* created ([0-9]*x[0-9]*) at \([0-9]*\),\([0-9]*\).*/\1 \2/p" "$DPMS_APPLET_LOG" | tail -1)"
    if [[ -n "${MX:-}" && -n "${MY:-}" ]] && (( MX > 900 && MY > 550 )); then
        echo "  ok: context menu opened near the applet at $MX,$MY (applet at $BX,$BY)"
    else
        echo "  FAIL: context menu opened at ${MX:-none},${MY:-none} (expected near applet at $BX,$BY)"
        fail=1
    fi
fi
kill "$dpms_applet_pid" 2>/dev/null || true
wait "$dpms_applet_pid" 2>/dev/null || true
pkill -P "$dpms_comp_pid" 2>/dev/null || true
kill "$dpms_comp_pid" 2>/dev/null || true
wait "$dpms_comp_pid" 2>/dev/null || true

if [[ "$fail" -ne 0 ]]; then
    echo "==> BatteryApplet test FAILED"
    exit 1
fi
echo "==> BatteryApplet test PASSED"
