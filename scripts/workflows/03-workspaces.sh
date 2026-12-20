#!/usr/bin/env bash
# User Workflow 03: Multi-Workspace Switching & Organization
#
# Simulates a user organizing windows across virtual workspaces:
#   1. Start on workspace (0,0) and open TextEditor.
#   2. Switch right to workspace (0,1) using Ctrl+Alt+Right; verify the
#      compositor switches and the screen becomes clean (TextEditor hidden).
#   3. Open Calculator on workspace (0,1).
#   4. Switch back left to workspace (0,0) using Ctrl+Alt+Left; verify
#      TextEditor is visible again and ext-workspace-v1 reports active state.
#   5. Live-reconfigure the workspace grid (3x2) and verify immediate update.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init workspaces
wf_require_bin "$BUILD/bin/TextEditor" "TextEditor"
wf_require_bin "$BUILD/bin/Calculator" "Calculator"
WS_TOOL="$SDE_ROOT/build/tools/ext-workspace-test"
wf_require_bin "$WS_TOOL" "ext-workspace-test"

wf_write_ini "[Placement]
Windows=Text Editor:80,60,520,380;Calculator:140,100,360,300"

echo "== (1) Boot desktop and open TextEditor on workspace (0,0) =="
wf_start_desktop

wf_launch_app texteditor "$BUILD/bin/TextEditor"
wf_expect "TextEditor mapped on workspace (0,0)" wf_wait_window_mapped "Text Editor" 80
sleep 0.5
SHOT_WS0="$(wf_screenshot ws0-texteditor)"
wf_assert_screen_nonblank "$SHOT_WS0" "workspace (0,0) with TextEditor renders cleanly"

echo "== (2) Switch to workspace (0,1) with Ctrl+Alt+Right =="
wf_key_combo "ctrl+alt+right"
wf_expect "compositor switched to workspace 0,1" \
    sde_test_wait_log "$RUNTIME/comp.log" "switched to workspace 0,1" 40
sleep 0.4
SHOT_WS1_EMPTY="$(wf_screenshot ws1-empty)"
wf_assert_screens_differ "$SHOT_WS0" "$SHOT_WS1_EMPTY" "switching to empty workspace (0,1) hides workspace (0,0) windows"

echo "== (3) Open Calculator on workspace (0,1) =="
wf_launch_app calculator "$BUILD/bin/Calculator"
wf_expect "Calculator mapped on workspace (0,1)" wf_wait_window_mapped "Calculator" 80
sleep 0.4
SHOT_WS1_CALC="$(wf_screenshot ws1-calculator)"
wf_assert_screens_differ "$SHOT_WS1_EMPTY" "$SHOT_WS1_CALC" "Calculator visibly appears on workspace (0,1)"

echo "== (4) Switch back to workspace (0,0) with Ctrl+Alt+Left =="
wf_key_combo "ctrl+alt+left"
wf_expect "compositor switched back to workspace 0,0" \
    sde_test_wait_log "$RUNTIME/comp.log" "switched to workspace 0,0" 40
sleep 0.4
SHOT_WS0_BACK="$(wf_screenshot ws0-back)"
wf_assert_screens_differ "$SHOT_WS1_CALC" "$SHOT_WS0_BACK" "switching back to workspace (0,0) restores TextEditor view"

ws_state="$(env WAYLAND_DISPLAY="$SOCK" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" "$WS_TOOL" 2>&1 || true)"
wf_expect "ext-workspace-v1 reports workspace (0,0) active" \
    grep -qF "workspace 0 id=0,0 name=1 active=1 coords=0,0" <<<"$ws_state"

echo "== (5) Live workspace grid reconfiguration (3x2) =="
wf_write_ini "[Workspaces]
Rows=3
Columns=2"
wf_expect "compositor applies 3x2 workspace grid live" \
    sde_test_wait_log "$RUNTIME/comp.log" "workspaces 3x2" 40
ws_state2="$(env WAYLAND_DISPLAY="$SOCK" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" "$WS_TOOL" 2>&1 || true)"
wf_expect "ext-workspace-v1 publishes 6 workspaces" \
    grep -qF "ext-workspace-test: 6 workspaces" <<<"$ws_state2"

wf_finish
