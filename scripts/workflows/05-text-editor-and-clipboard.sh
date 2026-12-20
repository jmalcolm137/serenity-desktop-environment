#!/usr/bin/env bash
# User Workflow 05: TextEditor Edit/Save & Cross-App Copy-Paste
#
# Simulates a real user writing a document and copying text into another app:
#   1. Open TextEditor on a new file in the user's working directory.
#   2. Type a sentence via virtual keyboard and save with Ctrl+S.
#   3. Verify the saved file on disk matches what the user typed.
#   4. Select all (Ctrl+A) and copy (Ctrl+C) in TextEditor.
#   5. Open a second TextEditor on a second file, paste (Ctrl+V), and save (Ctrl+S).
#   6. Verify the second file on disk contains the copied text (proving real
#      cross-application Wayland clipboard transfer between SerenityOS apps).
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init editor-clipboard
wf_require_bin "$BUILD/bin/TextEditor" "TextEditor"

DOC1="$WF_WORKDIR/notes.txt"
DOC2="$WF_WORKDIR/pasted.txt"
: > "$DOC1"
: > "$DOC2"

wf_write_ini "[Placement]
Windows=notes.txt:40,40,560,400;pasted.txt:640,40,560,400"

echo "== (1) Boot desktop and open TextEditor on notes.txt =="
wf_start_desktop

wf_launch_app editor1 "$BUILD/bin/TextEditor" "$DOC1"
wf_expect "first TextEditor mapped" wf_wait_window_mapped "notes.txt|Text Editor" 80
sleep 0.6

SHOT_OPEN="$(wf_screenshot editor-open)"
wf_assert_screen_nonblank "$SHOT_OPEN" "TextEditor renders cleanly"

echo "== (2) Type text and save with Ctrl+S =="
wf_click 260 220
sleep 0.2
wf_type_text "Serenity desktop user workflow test"
sleep 0.2
wf_key_combo "ctrl+s"
wf_expect "notes.txt saved to disk with typed text" \
    wf_wait_file_contains "$DOC1" "Serenity desktop user workflow test" 60

SHOT_TYPED="$(wf_screenshot editor-typed)"
wf_assert_screens_differ "$SHOT_OPEN" "$SHOT_TYPED" "typing in TextEditor visibly updates the window"

echo "== (3) Select all and copy (Ctrl+A, Ctrl+C) =="
wf_key_combo "ctrl+a"
sleep 0.2
wf_key_combo "ctrl+c"
sleep 0.3

echo "== (4) Open second TextEditor, paste (Ctrl+V), and save (Ctrl+S) =="
wf_launch_app editor2 "$BUILD/bin/TextEditor" "$DOC2"
# TextEditor maps with initial title 'Untitled[*] - Text Editor' before loading
# the file, so wait for wm_id=2 to be created and mapped.
wf_expect "second TextEditor mapped" \
    sde_test_wait_log "$RUNTIME/comp.log" "toplevel wm_id=2" 80
sleep 0.7

# Click inside the second TextEditor (placed at ~108,129) to focus its editor widget.
wf_click 260 260
sleep 0.2
wf_key_combo "ctrl+v"
sleep 0.3
wf_key_combo "ctrl+s"
wf_expect "pasted.txt contains text copied from first TextEditor" \
    wf_wait_file_contains "$DOC2" "Serenity desktop user workflow test" 60

SHOT_BOTH="$(wf_screenshot editor-both)"
wf_assert_screens_differ "$SHOT_TYPED" "$SHOT_BOTH" "opening and pasting into second editor updates screen"

wf_finish
