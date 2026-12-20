#!/usr/bin/env bash
# User Workflow 01: Desktop Startup, Taskbar, Applets & App Launching
#
# Simulates a user logging into SDE:
#   1. The compositor starts with Taskbar and core applets (WorkspacePicker,
#      CPUGraph, MemoryGraph, ClipboardHistory).
#   2. The desktop renders cleanly (non-blank screenshot, no crashes).
#   3. Tapping the Super key opens the Taskbar system menu (and Escape dismisses it).
#   4. Launching an application (Calculator) maps its window on top of the desktop
#      and visibly updates the rendered screen.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init desktop-startup
wf_require_bin "$BUILD/bin/Taskbar" "Taskbar"
wf_require_bin "$BUILD/bin/Calculator" "Calculator"

wf_write_ini "[Applet]
Order=WorkspacePicker,CPUGraph,MemoryGraph,ClipboardHistory
[Placement]
Windows=Calculator:200,140,360,300"

# Build a startup command with Taskbar and whatever applets are built.
applet_startup=""
for applet in WorkspacePicker CPUGraph MemoryGraph ClipboardHistory; do
    if [[ -x "$BUILD/bin/$applet" ]]; then
        applet_startup="${applet_startup:+$applet_startup & }$BUILD/bin/$applet"
    fi
done

echo "== (1) Boot desktop session with Taskbar and applets =="
if [[ -n "$applet_startup" ]]; then
    wf_start_desktop --startup "$applet_startup"
else
    wf_start_desktop
fi

# Give Taskbar and applets a moment to settle and render.
sleep 0.8
SHOT_IDLE="$(wf_screenshot desktop-idle)"
wf_assert_screen_nonblank "$SHOT_IDLE" "initial desktop renders non-blank pixels"

echo "== (2) Open Taskbar system menu with Super key =="
wf_key_combo "super"
sleep 0.4
wf_check "$RUNTIME/comp.log" "Super tapped" "tapping Super opens the Taskbar menu"

# Dismiss the system menu with Escape.
wf_key_combo "escape"
sleep 0.3

echo "== (3) Launch an application (Calculator) =="
wf_launch_app calculator "$BUILD/bin/Calculator"
wf_expect "Calculator window mapped" wf_wait_window_mapped "Calculator" 80
sleep 0.5

SHOT_APP="$(wf_screenshot desktop-with-calculator)"
wf_assert_screen_nonblank "$SHOT_APP" "desktop with Calculator renders cleanly"
wf_assert_screens_differ "$SHOT_IDLE" "$SHOT_APP" "launching Calculator visibly updates the desktop"

wf_finish
