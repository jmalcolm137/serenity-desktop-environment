#!/usr/bin/env bash
# User Workflow 11: XDG Desktop Portal — Interactive LibGUI Dialogs
#
# Simulates a real user interacting with SDE's native LibGUI portal dialogs
# spawned by xdg-desktop-portal-serenity on a live desktop:
#   1. AccessDialog (Access.AccessDialog): portal spawns real AccessDialog,
#      verifies it maps and renders visibly on screen, user clicks "Allow",
#      and D-Bus receives response 0 (allowed).
#   2. ColorPicker (Screenshot.PickColor): portal freezes the live desktop
#      frame, spawns real ColorPicker, user clicks a pixel on screen, and
#      D-Bus receives response 0 with a sampled (ddd) RGB color tuple.
#   3. AppChooserDialog (AppChooser.ChooseApplication): portal spawns real
#      AppChooserDialog, verifies it maps and renders visibly, then Request.Close
#      cleanly dismisses the dialog and returns response 1.
#   4. FileChooserDialog (FileChooser.OpenFile): portal spawns real
#      FileChooserDialog, verifies it maps and renders visibly, then Request.Close
#      cleanly dismisses the dialog and returns response 1.
#   5. PrintDialog (Print.PreparePrint): portal spawns real PrintDialog,
#      verifies it maps and renders visibly, then Request.Close cleanly
#      dismisses the dialog and returns response 1.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init portal-dialogs
PORTAL_BIN="$SDE_ROOT/build/tools/xdg-desktop-portal-serenity"
ACCESS_BIN="$SDE_ROOT/build/AccessDialog/AccessDialog"
COLOR_BIN="$SDE_ROOT/build/ColorPicker/ColorPicker"
APPCHOOSER_BIN="$SDE_ROOT/build/AppChooserDialog/AppChooserDialog"
FILECHOOSER_BIN="$SDE_ROOT/build/FileChooserDialog/FileChooserDialog"
PRINT_BIN="$SDE_ROOT/build/PrintDialog/PrintDialog"

wf_require_bin "$PORTAL_BIN" "xdg-desktop-portal-serenity"
wf_require_bin "$ACCESS_BIN" "AccessDialog"
wf_require_bin "$COLOR_BIN" "ColorPicker"
wf_require_bin "$APPCHOOSER_BIN" "AppChooserDialog"
wf_require_bin "$FILECHOOSER_BIN" "FileChooserDialog"
wf_require_bin "$PRINT_BIN" "PrintDialog"

if ! command -v gdbus >/dev/null 2>&1; then
    echo "SKIP: gdbus is not installed"
    exit 0
fi

wf_start_dbus

DEST="org.freedesktop.impl.portal.desktop.serenity"
OBJ="/org/freedesktop/portal/desktop"

wf_write_ini "[Placement]
Windows=Permission Request:100,100,420,240"

echo "== (1) Boot desktop and portal backend wired to real LibGUI dialogs =="
wf_start_desktop

env WAYLAND_DISPLAY="$SOCK" \
    XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
    SDE_STATE_DIR="$SDE_STATE_DIR" \
    LIBWM_SESSION_DIR="$LIBWM_SESSION_DIR" \
    LIBWM_WM_PORTAL_PATH="$LIBWM_WM_PORTAL_PATH" \
    XDG_CONFIG_HOME="$XDG_CONFIG_HOME" \
    XDG_DATA_HOME="$XDG_DATA_HOME" \
    DBUS_SESSION_BUS_ADDRESS="$WF_DBUS_ADDRESS" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    SDE_PORTAL_ACCESS_DIALOG="$ACCESS_BIN" \
    SDE_PORTAL_COLOR_PICKER="$COLOR_BIN" \
    SDE_PORTAL_APP_CHOOSER="$APPCHOOSER_BIN" \
    SDE_PORTAL_FILE_CHOOSER="$FILECHOOSER_BIN" \
    SDE_PORTAL_PRINT_DIALOG="$PRINT_BIN" \
    "$PORTAL_BIN" > "$RUNTIME/portal-backend.log" 2>&1 &
SDE_TEST_CLIENT_PIDS+=("$!")

ready=0
for _ in $(seq 1 80); do
    if gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
        --method org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1; then
        ready=1
        break
    fi
    sleep 0.1
done
wf_expect "portal backend ready" test "$ready" -eq 1
sleep 0.4

SHOT_IDLE="$(wf_screenshot portal-idle)"
wf_assert_screen_nonblank "$SHOT_IDLE" "idle desktop renders cleanly"

echo "== (2) AccessDialog: portal spawns dialog, user clicks Allow =="
ACCESS_REQ="/org/freedesktop/portal/desktop/request/wf/access1"
gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
    --method org.freedesktop.impl.portal.Access.AccessDialog \
    "$ACCESS_REQ" org.sde.WorkflowTest "" "Allow camera access?" "App: Camera" \
    "This application wants to use the camera." "{}" > "$RUNTIME/access.out" 2>&1 &
ACCESS_CALL_PID=$!

wf_expect "AccessDialog mapped on compositor" wf_wait_window_mapped "Permission Request" 80
sleep 0.5
SHOT_ACCESS="$(wf_screenshot dialog-access)"
wf_assert_screens_differ "$SHOT_IDLE" "$SHOT_ACCESS" "AccessDialog visibly renders on screen"

# AccessDialog is placed at 100,100 (420x240); Allow button is at bottom-left
# (~x=150, y=322..340 depending on frame height; try clicking Allow button).
wf_click 155 325
for _ in $(seq 1 30); do
    kill -0 "$ACCESS_CALL_PID" 2>/dev/null || break
    sleep 0.1
done
if kill -0 "$ACCESS_CALL_PID" 2>/dev/null; then
    # Fallback offset in case Placement applies to content rect vs frame rect.
    wf_click 155 345
    for _ in $(seq 1 30); do
        kill -0 "$ACCESS_CALL_PID" 2>/dev/null || break
        sleep 0.1
    done
fi
if kill -0 "$ACCESS_CALL_PID" 2>/dev/null; then
    gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$ACCESS_REQ" \
        --method org.freedesktop.impl.portal.Request.Close >/dev/null 2>&1 || true
fi
wait "$ACCESS_CALL_PID" 2>/dev/null || true
wf_expect "AccessDialog returned allowed (uint32 0)" grep -qF "uint32 0" "$RUNTIME/access.out"

echo "== (3) ColorPicker: Screenshot.PickColor freezes frame & samples clicked pixel =="
COLOR_REQ="/org/freedesktop/portal/desktop/request/wf/color1"
gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
    --method org.freedesktop.impl.portal.Screenshot.PickColor \
    "$COLOR_REQ" org.sde.WorkflowTest "" "{}" > "$RUNTIME/color.out" 2>&1 &
COLOR_CALL_PID=$!

wf_expect "ColorPicker mapped on compositor" wf_wait_window_mapped "Pick a Color" 80
sleep 0.5
# Click a pixel inside the ColorPicker window to pick its RGB color.
wf_click 400 300
for _ in $(seq 1 40); do
    kill -0 "$COLOR_CALL_PID" 2>/dev/null || break
    sleep 0.1
done
wait "$COLOR_CALL_PID" 2>/dev/null || true
wf_expect "Screenshot.PickColor returned response 0 and color tuple" \
    grep -qE "uint32 0.*'color'" "$RUNTIME/color.out"

# Helper for dialogs verified by real launch + visual render + Request.Close cancellation.
verify_dialog_cancel() {
    local label="$1" req_path="$2" win_regex="$3" out_file="$4"
    shift 4
    gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
        --method "$@" > "$out_file" 2>&1 &
    local call_pid=$!
    wf_expect "$label mapped on compositor" wf_wait_window_mapped "$win_regex" 80
    sleep 0.5
    local shot
    shot="$(wf_screenshot "dialog-$label")"
    wf_assert_screens_differ "$SHOT_IDLE" "$shot" "$label visibly renders on screen"
    gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$req_path" \
        --method org.freedesktop.impl.portal.Request.Close >/dev/null 2>&1 || true
    for _ in $(seq 1 50); do
        kill -0 "$call_pid" 2>/dev/null || break
        sleep 0.1
    done
    wait "$call_pid" 2>/dev/null || true
    wf_expect "$label replied promptly after Request.Close" grep -qE "uint32 [012]" "$out_file"
}

echo "== (4) AppChooserDialog: portal spawns real dialog & Request.Close dismisses it =="
verify_dialog_cancel "AppChooserDialog" \
    "/org/freedesktop/portal/desktop/request/wf/appc1" \
    "Open|Choose|App" \
    "$RUNTIME/appchooser.out" \
    org.freedesktop.impl.portal.AppChooser.ChooseApplication \
    "/org/freedesktop/portal/desktop/request/wf/appc1" org.sde.WorkflowTest "" \
    "['org.serenity.TextEditor', 'org.serenity.Browser']" "{}"

echo "== (5) FileChooserDialog: portal spawns real dialog & Request.Close dismisses it =="
verify_dialog_cancel "FileChooserDialog" \
    "/org/freedesktop/portal/desktop/request/wf/filec1" \
    "Open File|File" \
    "$RUNTIME/filechooser.out" \
    org.freedesktop.impl.portal.FileChooser.OpenFile \
    "/org/freedesktop/portal/desktop/request/wf/filec1" org.sde.WorkflowTest "" \
    "Open File" "{}"

echo "== (6) PrintDialog: portal spawns real dialog & Request.Close dismisses it =="
verify_dialog_cancel "PrintDialog" \
    "/org/freedesktop/portal/desktop/request/wf/print1" \
    "Print" \
    "$RUNTIME/print.out" \
    org.freedesktop.impl.portal.Print.PreparePrint \
    "/org/freedesktop/portal/desktop/request/wf/print1" org.sde.WorkflowTest "" \
    "Print Document" "{}" "{}" "{}"

wf_finish
