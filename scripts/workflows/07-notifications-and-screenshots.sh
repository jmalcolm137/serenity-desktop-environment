#!/usr/bin/env bash
# User Workflow 07: Desktop Notifications & Screenshot Capture
#
# Simulates receiving desktop notifications and capturing screenshots:
#   1. Boot desktop with a private D-Bus session and start sde-notifications
#      backed by NotificationServer.
#   2. Capture baseline desktop screenshot.
#   3. Send a notification via org.freedesktop.Notifications.Notify (same path
#      as notify-send and desktop apps).
#   4. Verify the notification banner maps on the compositor's notification
#      layer and visibly appears on screen.
#   5. Replace the notification in-place and then close it cleanly.
#   6. Capture a full desktop screenshot with sde-screenshot and verify a valid,
#      complete PPM image.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init notifications-screenshots
DAEMON="$SDE_ROOT/build/tools/sde-notifications"
NOTIF_SRV="$SDE_ROOT/build/NotificationServer/NotificationServer"
wf_require_bin "$DAEMON" "sde-notifications"
wf_require_bin "$NOTIF_SRV" "NotificationServer"
wf_require_bin "$WF_SCREENSHOT_BIN" "sde-screenshot"

if ! command -v gdbus >/dev/null 2>&1; then
    echo "SKIP: gdbus is not installed"
    exit 0
fi

wf_start_dbus

APP_BIN="$RUNTIME/notif-bin"
mkdir -p "$APP_BIN"
ln -sf "$NOTIF_SRV" "$APP_BIN/NotificationServer"

echo "== (1) Boot desktop and start sde-notifications =="
wf_start_desktop

env WAYLAND_DISPLAY="$SOCK" \
    XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
    SDE_STATE_DIR="$SDE_STATE_DIR" \
    LIBWM_SESSION_DIR="$LIBWM_SESSION_DIR" \
    LIBWM_WM_PORTAL_PATH="$LIBWM_WM_PORTAL_PATH" \
    LIBWM_APP_BIN_DIR="$APP_BIN" \
    DBUS_SESSION_BUS_ADDRESS="$WF_DBUS_ADDRESS" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    "$DAEMON" > "$RUNTIME/sde-notifications.log" 2>&1 &
DAEMON_PID=$!
SDE_TEST_CLIENT_PIDS+=("$DAEMON_PID")

DEST="org.freedesktop.Notifications"
OBJ="/org/freedesktop/Notifications"
IFACE="org.freedesktop.Notifications"

ready=0
for _ in $(seq 1 80); do
    if gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
        --method org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1; then
        ready=1
        break
    fi
    sleep 0.1
done
wf_expect "sde-notifications owns org.freedesktop.Notifications on D-Bus" test "$ready" -eq 1

sleep 0.4
SHOT_BEFORE="$(wf_screenshot before-notification)"
wf_assert_screen_nonblank "$SHOT_BEFORE" "baseline desktop screenshot is valid and non-blank"

echo "== (2) Send a desktop notification =="
reply="$(gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
    --method "$IFACE.Notify" \
    "UserWorkflowTest" 0 "" "Build Finished" "All checks passed." "[]" "{}" 10000 2>&1 || true)"
notif_id="$(sed -nE 's/.*uint32 ([0-9]+).*/\1/p' <<<"$reply" | head -1)"
wf_expect "Notify returned a valid notification id ($notif_id)" test -n "$notif_id" -a "${notif_id:-0}" -gt 0

wf_expect "notification banner mapped on compositor" \
    sde_test_wait_log "$RUNTIME/comp.log" "serenity-notification|notification" 60
sleep 0.5

SHOT_DURING="$(wf_screenshot during-notification)"
wf_assert_screens_differ "$SHOT_BEFORE" "$SHOT_DURING" "notification banner visibly appears on screen"

echo "== (3) Replace (same client connection) and close the notification =="
# Per the freedesktop Notifications spec, replaces_id only reuses an id on the
# same D-Bus client connection (each gdbus call opens a new connection).
if python3 -c 'import gi; from gi.repository import Gio' >/dev/null 2>&1; then
    replace_out="$(DBUS_SESSION_BUS_ADDRESS="$WF_DBUS_ADDRESS" python3 - <<'PY'
from gi.repository import Gio, GLib
import sys

bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
iface = "org.freedesktop.Notifications"
obj = "/org/freedesktop/Notifications"

def notify(replaces, summary, body):
    res = bus.call_sync(iface, obj, iface, "Notify",
        GLib.Variant("(susssasa{sv}i)", ("UserWorkflowTest", replaces, "", summary, body, [], {}, 10000)),
        GLib.VariantType("(u)"), Gio.DBusCallFlags.NONE, -1, None)
    return res.unpack()[0]

id1 = notify(0, "Build Finished", "All checks passed.")
id2 = notify(id1, "Build Updated", "Ready for release.")
print(f"{id1} {id2}")
bus.call_sync(iface, obj, iface, "CloseNotification", GLib.Variant("(u)", (id1,)),
    None, Gio.DBusCallFlags.NONE, -1, None)
sys.exit(0 if id1 == id2 else 1)
PY
)" && replace_rc=0 || replace_rc=$?
    wf_expect "replaces_id reuses the same notification id ($replace_out)" test "$replace_rc" -eq 0
fi

gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
    --method "$IFACE.CloseNotification" "${notif_id:-1}" >/dev/null 2>&1 || true
sleep 0.4

SHOT_AFTER="$(wf_screenshot after-notification)"
wf_assert_screen_nonblank "$SHOT_AFTER" "post-close desktop screenshot is valid"

wf_finish
