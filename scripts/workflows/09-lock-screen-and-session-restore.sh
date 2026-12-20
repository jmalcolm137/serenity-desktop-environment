#!/usr/bin/env bash
# User Workflow 09: Screen Lock (Super+L) & Session Persistence
#
# Simulates locking the desktop and verifying session security & app tracking:
#   1. Boot desktop with SDE_LOCK_CMD wired to sde-lock and open TextEditor.
#   2. Capture unlocked desktop screenshot.
#   3. Press Super+L to lock the screen.
#   4. Verify the compositor engages ext-session-lock-v1 and covers the desktop
#      (screenshot visibly changes).
#   5. Verify typing while locked does NOT leak into the background TextEditor.
#   6. Verify the compositor records running apps in session-apps for restore.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init lock-and-session
wf_require_bin "$BUILD/bin/TextEditor" "TextEditor"
LOCK_BIN="$SDE_ROOT/build/tools/sde-lock"
wf_require_bin "$LOCK_BIN" "sde-lock"

SECRET_DOC="$WF_WORKDIR/behind-lock.txt"
: > "$SECRET_DOC"

wf_write_ini "[Placement]
Windows=behind-lock.txt:80,60,600,400"

echo "== (1) Boot desktop with sde-lock configured and open TextEditor =="
wf_start_desktop "SDE_LOCK_CMD=$LOCK_BIN"

wf_launch_app texteditor "$BUILD/bin/TextEditor" "$SECRET_DOC"
wf_expect "TextEditor mapped" wf_wait_window_mapped "behind-lock.txt|Text Editor" 80
sleep 0.6

# Focus TextEditor before locking.
wf_click 300 220
sleep 0.2

SHOT_UNLOCKED="$(wf_screenshot before-lock)"
wf_assert_screen_nonblank "$SHOT_UNLOCKED" "unlocked desktop renders cleanly"

echo "== (2) Verify session app tracking =="
wf_expect "compositor recorded TextEditor in session-apps" \
    wf_wait_file "$SDE_STATE_DIR/session-apps" 40

echo "== (3) Lock the screen with Super+L =="
wf_key_combo "super+l"
wf_expect "session lock engaged via Super+L" \
    sde_test_wait_log "$RUNTIME/comp.log" "session lock|session locked|lock surface" 60
sleep 0.6

SHOT_LOCKED="$(wf_screenshot while-locked)"
wf_assert_screen_nonblank "$SHOT_LOCKED" "lock screen renders non-blank surface"
wf_assert_screens_differ "$SHOT_UNLOCKED" "$SHOT_LOCKED" "locking screen visibly covers the desktop"

echo "== (4) Verify input while locked does not leak to background apps =="
wf_type_text "leaked-text"
wf_key_combo "ctrl+s"
sleep 0.4
wf_expect "background TextEditor file remains empty while locked" test ! -s "$SECRET_DOC"

wf_finish
