#!/usr/bin/env bash
# User Workflow 06: FileManager Browsing & XDG Trash Round-Trip
#
# Simulates a user managing files on the desktop:
#   1. Create a realistic directory structure with documents and a subfolder.
#   2. Launch FileManager on that directory and verify it maps and renders.
#   3. Navigate the file list using keyboard (Down/Up) without crashing.
#   4. Trash a file via `sde-trash trash`, verify it moves to XDG Trash with
#      its .trashinfo metadata and appears in `sde-trash list`.
#   5. Restore the file via `sde-trash restore` and verify its original content
#      is intact on disk.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init filemanager-trash
wf_require_bin "$BUILD/bin/FileManager" "FileManager"
TRASH_BIN="$SDE_ROOT/build/tools/sde-trash"
wf_require_bin "$TRASH_BIN" "sde-trash"

BROWSE_DIR="$WF_WORKDIR/Documents"
mkdir -p "$BROWSE_DIR/Projects"
printf 'Important report\n' > "$BROWSE_DIR/report.txt"
printf 'Shopping list\n' > "$BROWSE_DIR/todo.txt"

wf_write_ini "[Placement]
Windows=File Manager:80,50,820,520"

echo "== (1) Boot desktop and launch FileManager =="
wf_start_desktop

wf_launch_app filemanager "$BUILD/bin/FileManager" "$BROWSE_DIR"
wf_expect "FileManager window mapped" wf_wait_window_mapped "File Manager|Documents" 80
sleep 0.7

SHOT_FM="$(wf_screenshot filemanager-open)"
wf_assert_screen_nonblank "$SHOT_FM" "FileManager renders directory contents cleanly"

echo "== (2) Keyboard navigation in FileManager =="
wf_click 460 280
sleep 0.2
wf_key_combo "down"
sleep 0.2
wf_key_combo "down"
sleep 0.2
wf_key_combo "up"
sleep 0.2
wf_expect "FileManager stays alive after keyboard navigation" kill -0 "$WF_LAST_APP_PID"

echo "== (3) Trash and restore a file with sde-trash =="
TARGET="$BROWSE_DIR/todo.txt"
env XDG_DATA_HOME="$XDG_DATA_HOME" LD_LIBRARY_PATH="$BUILD/lib" "$TRASH_BIN" trash "$TARGET"
wf_expect "trashed file removed from original location" test ! -e "$TARGET"
wf_expect "trashed file moved into XDG Trash/files" test -f "$XDG_DATA_HOME/Trash/files/todo.txt"
wf_expect "trash metadata written to XDG Trash/info" test -f "$XDG_DATA_HOME/Trash/info/todo.txt.trashinfo"

trash_list="$(env XDG_DATA_HOME="$XDG_DATA_HOME" LD_LIBRARY_PATH="$BUILD/lib" "$TRASH_BIN" list 2>&1)"
wf_expect "sde-trash list reports todo.txt" grep -qF "todo.txt" <<<"$trash_list"

env XDG_DATA_HOME="$XDG_DATA_HOME" LD_LIBRARY_PATH="$BUILD/lib" "$TRASH_BIN" restore "todo.txt"
wf_expect "restored file back at original location" test -f "$TARGET"
wf_expect "restored file preserves original content" grep -qF "Shopping list" "$TARGET"

wf_finish
