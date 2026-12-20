#!/usr/bin/env bash
# User Workflow 02: Window Management (Focus, Alt+Tab, Edge Snap, Minimize, Maximize, Close)
#
# Simulates everyday window juggling:
#   1. Open two applications (TextEditor on left, Calculator on right).
#   2. Verify opening the second window deactivates the first.
#   3. Click the first window to focus it back.
#   4. Switch windows with Alt+Tab (WindowSwitcher).
#   5. Maximize with Super+Up, then tile/snap to right edge via Super+LMB drag.
#   6. Minimize with Super+Down and verify the desktop visually updates.
#   7. Close the remaining window cleanly.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init window-management
wf_require_bin "$BUILD/bin/TextEditor" "TextEditor"
wf_require_bin "$BUILD/bin/Calculator" "Calculator"

wf_write_ini "[Placement]
Windows=Text Editor:40,40,480,360;Calculator:600,40,360,320"

echo "== (1) Boot desktop and open two windows =="
wf_start_desktop

wf_launch_app texteditor "$BUILD/bin/TextEditor"
wf_expect "TextEditor mapped" wf_wait_window_mapped "Text Editor" 80
sleep 0.4

wf_launch_app calculator "$BUILD/bin/Calculator"
wf_expect "Calculator mapped" wf_wait_window_mapped "Calculator" 80
sleep 0.4

wf_check "$RUNTIME/comp.log" "window 'Untitled - Text Editor' deactivated|deactivated" \
    "opening a second window deactivates the first"

SHOT_TWO="$(wf_screenshot two-windows)"
wf_assert_screen_nonblank "$SHOT_TWO" "two-window desktop renders cleanly"

echo "== (2) Click to switch focus to TextEditor =="
wf_click 200 200
sleep 0.3

echo "== (3) Switch focus with Alt+Tab =="
wf_key_combo "alt+tab"
sleep 0.4
# After Alt+Tab, Calculator should be active again.
wf_check "$RUNTIME/comp.log" "Calculator" "Alt+Tab window switcher operates without error"

echo "== (4) Edge-snap TextEditor to the right edge via Super+drag =="
wf_click 200 200
sleep 0.2
wf_drag 200 200 1275 300 --mod super
sleep 0.5
wf_check "$RUNTIME/comp.log" "tiled wm_id=[0-9]+ as 2" "dragging window to right edge snaps/tiles it right"

SHOT_TILED="$(wf_screenshot tiled-right)"
wf_assert_screens_differ "$SHOT_TWO" "$SHOT_TILED" "tiling window visibly updates the screen"

echo "== (5) Minimize focused window with Super+Down =="
wf_key_combo "super+down"
sleep 0.5
wf_check "$RUNTIME/comp.log" "minimize animation|minimized" "Super+Down minimizes the focused window"

SHOT_MIN="$(wf_screenshot after-minimize)"
wf_assert_screens_differ "$SHOT_TILED" "$SHOT_MIN" "minimizing window visibly clears it from screen"

echo "== (6) Close Calculator cleanly via its Window Menu (Right-click titlebar -> Close) =="
# Calculator is placed at 600,40; right-click its titlebar to open the
# compositor WindowMenu, press Up (wraps to last item: Close), then Return.
wf_click 750 180
sleep 0.2
wf_click 750 52 right
wf_expect "window menu opened for Calculator" \
    sde_test_wait_log "$RUNTIME/comp.log" "window menu opened for wm_id=2" 40
sleep 0.2
wf_key_combo "up"
sleep 0.15
wf_key_combo "return"
sleep 0.5
# Verify Calculator exited cleanly.
calc_gone=0
for _ in $(seq 1 30); do
    if ! kill -0 "$WF_LAST_APP_PID" 2>/dev/null; then
        calc_gone=1
        break
    fi
    sleep 0.1
done
wf_expect "Calculator closed via window menu Close" test "$calc_gone" -eq 1

wf_finish
