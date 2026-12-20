#!/usr/bin/env bash
# User Workflow 08: Appearance — Live Theme Switching & Wallpaper Update
#
# Simulates a user customizing their desktop appearance:
#   1. Boot desktop with Taskbar and a TextEditor window using the default theme.
#   2. Capture screenshot of the default theme.
#   3. Switch the system theme live to Dark.ini via the theme broker.
#   4. Verify the compositor applies the Dark theme, persists [Theme] into
#      WindowServer.ini, broadcasts it to Taskbar, and visibly changes the
#      rendered desktop pixels.
#   5. Apply a wallpaper (raw SDWP format) and verify the desktop background
#      visibly updates.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init appearance
wf_require_bin "$BUILD/bin/Taskbar" "Taskbar"
wf_require_bin "$BUILD/bin/TextEditor" "TextEditor"

DARK_THEME="$SERENITY/Base/res/themes/Dark.ini"
if [[ ! -f "$DARK_THEME" ]]; then
    echo "SKIP: Dark.ini theme not found ($DARK_THEME)"
    exit 0
fi

wf_write_ini "[Placement]
Windows=Text Editor:80,60,540,360"

echo "== (1) Boot desktop with default theme =="
wf_start_desktop LIBWM_TRACE=1

wf_launch_app texteditor "$BUILD/bin/TextEditor"
wf_expect "TextEditor mapped" wf_wait_window_mapped "Text Editor" 80
sleep 0.6

SHOT_DEFAULT="$(wf_screenshot theme-default)"
wf_assert_screen_nonblank "$SHOT_DEFAULT" "default theme desktop renders cleanly"

echo "== (2) Switch system theme live to Dark =="
printf '%s\n' "$DARK_THEME" > "$XDG_RUNTIME_DIR/sde-theme"
wf_expect "compositor applied Dark theme live" \
    sde_test_wait_log "$RUNTIME/comp.log" "applied system theme '$DARK_THEME'" 50
sleep 0.6

wf_check "$SDE_STATE_DIR/WindowServer.ini" "Name=Dark" "Dark theme name persisted to WindowServer.ini"
wf_check "$SDE_STATE_DIR/WindowServer.ini" "Path=$DARK_THEME" "Dark theme path persisted to WindowServer.ini"

SHOT_DARK="$(wf_screenshot theme-dark)"
wf_assert_screens_differ "$SHOT_DEFAULT" "$SHOT_DARK" "switching to Dark theme visibly repaints the desktop"

echo "== (3) Apply a custom wallpaper live =="
# Generate a distinct 64x64 teal-stripe raw SDWP wallpaper (BGRA8888 = format 2).
python3 - "$SDE_STATE_DIR/wallpaper.raw" <<'PY'
import struct, sys
w, h = 64, 64
pitch = w * 4
buf = bytearray(pitch * h)
for y in range(h):
    for x in range(w):
        off = y * pitch + x * 4
        if ((x // 8) + (y // 8)) % 2 == 0:
            buf[off:off+4] = bytes((0x90, 0x70, 0x20, 0xff)) # BGRA
        else:
            buf[off:off+4] = bytes((0x50, 0x35, 0x10, 0xff))
with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<IIIII", 0x53445750, 2, w, h, pitch))
    f.write(buf)
PY
printf 'tile' > "$SDE_STATE_DIR/wallpaper.mode"
sleep 0.6

SHOT_WALL="$(wf_screenshot with-wallpaper)"
wf_assert_screens_differ "$SHOT_DARK" "$SHOT_WALL" "applying wallpaper visibly updates the desktop background"

wf_finish
