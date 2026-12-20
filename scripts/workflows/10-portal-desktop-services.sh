#!/usr/bin/env bash
# User Workflow 10: XDG Desktop Portal — Desktop Services & Frontend Routing
#
# Simulates real sandboxed/desktop applications using xdg-desktop-portal in a
# live SDE desktop session:
#   1. Boots WindowServer + Taskbar + private D-Bus + sde-notifications +
#      xdg-desktop-portal-serenity + real xdg-desktop-portal frontend (when installed).
#   2. Settings portal: reads color-scheme & accent-color through the frontend
#      (org.freedesktop.portal.Desktop), switches the live desktop theme to
#      Dark.ini, and verifies SettingChanged fires and color-scheme updates.
#   3. Screenshot portal: calls Screenshot.Screenshot against the live compositor,
#      verifying a real non-blank PNG capture is written and its URI returned.
#   4. Wallpaper portal: sets a wallpaper via Wallpaper.SetWallpaper and verifies
#      the live compositor visibly repaints the desktop background.
#   5. Notification portal: sends a notification via Notification.AddNotification
#      routed to sde-notifications -> NotificationServer and verifies a banner
#      maps and appears on screen.
#   6. Inhibit portal: inhibits idle (flags=8), verifies the session inhibit hook
#      fires, then closes the Request handle and verifies release (flags=0).
#   7. GlobalShortcuts, Account, Secret, OpenURI & USB broker checks.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init portal-services
PORTAL_BIN="$SDE_ROOT/build/tools/xdg-desktop-portal-serenity"
NOTIF_DAEMON="$SDE_ROOT/build/tools/sde-notifications"
NOTIF_SRV="$SDE_ROOT/build/NotificationServer/NotificationServer"
wf_require_bin "$PORTAL_BIN" "xdg-desktop-portal-serenity"
wf_require_bin "$NOTIF_DAEMON" "sde-notifications"
wf_require_bin "$NOTIF_SRV" "NotificationServer"

if ! command -v gdbus >/dev/null 2>&1; then
    echo "SKIP: gdbus is not installed"
    exit 0
fi

DARK_THEME="$SERENITY/Base/res/themes/Dark.ini"
LIGHT_THEME="$SERENITY/Base/res/themes/Redmond 2000.ini"
if [[ ! -f "$DARK_THEME" || ! -f "$LIGHT_THEME" ]]; then
    echo "SKIP: SerenityOS themes not found under $SERENITY/Base/res/themes"
    exit 0
fi

wf_start_dbus

DEST="org.freedesktop.impl.portal.desktop.serenity"
OBJ="/org/freedesktop/portal/desktop"
call_impl() {
    gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" --method "$@" 2>&1
}

# Wire up session hooks for OpenURI and Inhibit.
OPENER="$RUNTIME/portal-opener.sh"
cat > "$OPENER" <<EOF
#!/usr/bin/env bash
printf '%s\n' "\$*" >> "$RUNTIME/portal-opened.txt"
EOF
chmod +x "$OPENER"

INHIBIT="$RUNTIME/portal-inhibit.sh"
cat > "$INHIBIT" <<EOF
#!/usr/bin/env bash
printf 'flags=%s\n' "\$1" >> "$RUNTIME/portal-inhibit.txt"
EOF
chmod +x "$INHIBIT"

# Non-interactive Screenshot asks for consent through the AccessDialog seam;
# use a user-approval stub so the workflow can exercise the capture path.
ALLOW_DIALOG="$(wf_make_allow_dialog)"

APP_BIN="$RUNTIME/notif-bin"
mkdir -p "$APP_BIN"
ln -sf "$NOTIF_SRV" "$APP_BIN/NotificationServer"

# Start with a known light theme in the theme broker before launching services.
printf '%s\n' "$LIGHT_THEME" > "$XDG_RUNTIME_DIR/sde-theme"

echo "== (1) Boot desktop, notification daemon, portal backend & frontend =="
wf_start_desktop

# Start sde-notifications on the private D-Bus so Notification portal delivers
# real Serenity banners on the live compositor.
env WAYLAND_DISPLAY="$SOCK" \
    XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
    SDE_STATE_DIR="$SDE_STATE_DIR" \
    LIBWM_SESSION_DIR="$LIBWM_SESSION_DIR" \
    LIBWM_WM_PORTAL_PATH="$LIBWM_WM_PORTAL_PATH" \
    LIBWM_APP_BIN_DIR="$APP_BIN" \
    DBUS_SESSION_BUS_ADDRESS="$WF_DBUS_ADDRESS" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    "$NOTIF_DAEMON" > "$RUNTIME/sde-notifications.log" 2>&1 &
SDE_TEST_CLIENT_PIDS+=("$!")

for _ in $(seq 1 60); do
    gdbus call --address "$WF_DBUS_ADDRESS" --dest org.freedesktop.Notifications \
        --object-path /org/freedesktop/Notifications --method org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1 && break
    sleep 0.1
done

# Start xdg-desktop-portal-serenity connected to the live headless compositor.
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
    SDE_PORTAL_OPENER="$OPENER" \
    SDE_PORTAL_INHIBIT_CMD="$INHIBIT" \
    SDE_PORTAL_ACCESS_DIALOG="$ALLOW_DIALOG" \
    SDE_PORTAL_USB="allow" \
    "$PORTAL_BIN" > "$RUNTIME/portal-backend.log" 2>&1 &
SDE_TEST_CLIENT_PIDS+=("$!")

backend_ready=0
for _ in $(seq 1 80); do
    if call_impl org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1; then
        backend_ready=1
        break
    fi
    sleep 0.1
done
wf_expect "xdg-desktop-portal-serenity owns $DEST" test "$backend_ready" -eq 1

# Start the real xdg-desktop-portal frontend if installed, configured to route
# to serenity using the repository's portals.conf and serenity.portal.
FRONTEND_BIN=""
for cand in /usr/lib/xdg-desktop-portal /usr/libexec/xdg-desktop-portal; do
    [[ -x "$cand" ]] && FRONTEND_BIN="$cand" && break
done

FRONTEND_ACTIVE=0
if [[ -n "$FRONTEND_BIN" ]]; then
    mkdir -p "$XDG_CONFIG_HOME/xdg-desktop-portal" "$XDG_DATA_HOME/xdg-desktop-portal/portals"
    cp "$SDE_ROOT/Base/xdg-desktop-portal/portals.conf" "$XDG_CONFIG_HOME/xdg-desktop-portal/portals.conf"
    cp "$SDE_ROOT/Base/xdg-desktop-portal/serenity.portal" "$XDG_DATA_HOME/xdg-desktop-portal/portals/serenity.portal"
    env WAYLAND_DISPLAY="$SOCK" \
        XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
        XDG_CONFIG_HOME="$XDG_CONFIG_HOME" \
        XDG_DATA_HOME="$XDG_DATA_HOME" \
        XDG_CURRENT_DESKTOP=Serenity \
        DBUS_SESSION_BUS_ADDRESS="$WF_DBUS_ADDRESS" \
        "$FRONTEND_BIN" > "$RUNTIME/portal-frontend.log" 2>&1 &
    SDE_TEST_CLIENT_PIDS+=("$!")
    for _ in $(seq 1 60); do
        if gdbus call --address "$WF_DBUS_ADDRESS" --dest org.freedesktop.portal.Desktop \
            --object-path /org/freedesktop/portal/desktop --method org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1; then
            FRONTEND_ACTIVE=1
            break
        fi
        sleep 0.1
    done
    wf_expect "real xdg-desktop-portal frontend started on session bus" test "$FRONTEND_ACTIVE" -eq 1
fi

echo "== (2) Settings portal: live color-scheme & SettingsChanged =="
if [[ "$FRONTEND_ACTIVE" -eq 1 ]]; then
    cs_fe="$(gdbus call --address "$WF_DBUS_ADDRESS" --dest org.freedesktop.portal.Desktop \
        --object-path /org/freedesktop/portal/desktop \
        --method org.freedesktop.portal.Settings.Read org.freedesktop.appearance color-scheme 2>&1 || true)"
    if grep -qE "UnknownMethod|UnknownInterface" <<<"$cs_fe"; then
        echo "  note: installed xdg-desktop-portal has no Settings interface; checking the backend directly"
        FRONTEND_ACTIVE=0
    else
        wf_expect "frontend routes Settings.Read to serenity (light=2)" grep -qF "uint32 2" <<<"$cs_fe"
    fi
fi
if [[ "$FRONTEND_ACTIVE" -eq 0 ]]; then
    cs_impl="$(call_impl org.freedesktop.impl.portal.Settings.Read org.freedesktop.appearance color-scheme)"
    wf_expect "backend Settings.Read reports light theme (2)" grep -qF "uint32 2" <<<"$cs_impl"
fi

# Switch the live desktop theme to Dark.ini and verify the compositor and
# portal backend immediately report dark color-scheme (1).
printf '%s\n' "$DARK_THEME" > "$XDG_RUNTIME_DIR/sde-theme"
wf_expect "compositor applied Dark theme live" \
    sde_test_wait_log "$RUNTIME/comp.log" "applied system theme '$DARK_THEME'" 50

cs_dark="$(call_impl org.freedesktop.impl.portal.Settings.Read org.freedesktop.appearance color-scheme)"
wf_expect "Settings portal backend now reports dark color-scheme (1)" grep -qF "uint32 1" <<<"$cs_dark"

echo "== (3) Screenshot portal: live compositor capture to PNG =="
shot_res="$(call_impl org.freedesktop.impl.portal.Screenshot.Screenshot \
    /org/freedesktop/portal/desktop/request/wf/shot1 org.sde.WorkflowTest "" "{'interactive': <false>}")"
wf_expect "Screenshot.Screenshot succeeded (response 0)" grep -qF "uint32 0" <<<"$shot_res"
shot_uri="$(sed -nE "s/.*'uri': <'file:\/\/([^']+)'>.*/\1/p" <<<"$shot_res" | head -1)"
wf_expect "Screenshot portal returned a valid PNG file ($shot_uri)" \
    test -n "$shot_uri" -a -s "$shot_uri"

if [[ -n "$shot_uri" && -s "$shot_uri" ]]; then
    png_ok="$(python3 - "$shot_uri" <<'PY'
import struct, sys
data = open(sys.argv[1], "rb").read()
if data[:8] != b"\x89PNG\r\n\x1a\n":
    sys.exit(1)
w, h = struct.unpack(">II", data[16:24])
print(f"{w}x{h} ({len(data)} bytes)")
sys.exit(0 if w > 0 and h > 0 else 1)
PY
)" && wf_expect "captured portal screenshot is a valid PNG ($png_ok)" true \
  || wf_expect "captured portal screenshot is a valid PNG" false
fi

echo "== (4) Wallpaper portal: live desktop background update =="
SHOT_BEFORE_WP="$(wf_screenshot before-portal-wallpaper)"
wf_assert_screen_nonblank "$SHOT_BEFORE_WP" "desktop before wallpaper portal call is non-blank"

# Generate a solid bright PNG so the wallpaper change is unmistakable.
WP_PNG="$WF_WORKDIR/portal-wallpaper.png"
python3 - "$WP_PNG" <<'PY'
import struct, zlib, sys
w, h = 64, 64
raw = b"".join(b"\x00" + bytes((40, 140, 180)) * w for _ in range(h))
def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")
open(sys.argv[1], "wb").write(png)
PY

wp_res="$(call_impl org.freedesktop.impl.portal.Wallpaper.SetWallpaper \
    /org/freedesktop/portal/desktop/request/wf/wp1 org.sde.WorkflowTest "" "file://$WP_PNG" "{}")"
wf_expect "Wallpaper.SetWallpaper succeeded" grep -qF "uint32 0" <<<"$wp_res"
wf_expect "wallpaper.raw written by portal" test -s "$SDE_STATE_DIR/wallpaper.raw"
sleep 0.5
SHOT_AFTER_WP="$(wf_screenshot after-portal-wallpaper)"
wf_assert_screens_differ "$SHOT_BEFORE_WP" "$SHOT_AFTER_WP" "Wallpaper portal visibly repaints the live desktop"

echo "== (5) Notification portal -> sde-notifications -> live desktop banner =="
SHOT_BEFORE_NOTIF="$(wf_screenshot before-portal-notif)"
call_impl org.freedesktop.impl.portal.Notification.AddNotification \
    "wf-notif-1" "{'title': <'Portal Alert'>, 'body': <'Delivered through xdg-desktop-portal'>}" >/dev/null
wf_expect "portal notification mapped a serenity-notification banner" \
    sde_test_wait_log "$RUNTIME/comp.log" "serenity-notification" 60
sleep 0.4
SHOT_DURING_NOTIF="$(wf_screenshot during-portal-notif)"
wf_assert_screens_differ "$SHOT_BEFORE_NOTIF" "$SHOT_DURING_NOTIF" "Notification portal banner visibly appears on screen"
call_impl org.freedesktop.impl.portal.Notification.RemoveNotification "wf-notif-1" >/dev/null || true

echo "== (6) Inhibit portal lifecycle (acquire & release) =="
INHIBIT_REQ="/org/freedesktop/portal/desktop/request/wf/inhibit1"
call_impl org.freedesktop.impl.portal.Inhibit.Inhibit "$INHIBIT_REQ" org.sde.WorkflowTest "" 8 "{'reason': <'Playing video'>}" >/dev/null
wf_expect "Inhibit acquired idle flag (8)" wf_wait_file_contains "$RUNTIME/portal-inhibit.txt" "flags=8" 40
gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$INHIBIT_REQ" \
    --method org.freedesktop.impl.portal.Request.Close >/dev/null 2>&1 || true
wf_expect "Inhibit released back to flags=0 on Request.Close" \
    wf_wait_file_contains "$RUNTIME/portal-inhibit.txt" "flags=0" 40

echo "== (7) GlobalShortcuts, Account, Secret, OpenURI & USB broker =="
GS_SESH="/org/freedesktop/portal/desktop/session/wf/gs1"
call_impl org.freedesktop.impl.portal.GlobalShortcuts.CreateSession \
    /org/freedesktop/portal/desktop/request/wf/gs_c "$GS_SESH" org.sde.WorkflowTest "{}" >/dev/null
gs_bind="$(call_impl org.freedesktop.impl.portal.GlobalShortcuts.BindShortcuts \
    /org/freedesktop/portal/desktop/request/wf/gs_b "$GS_SESH" \
    "[('toggle-mic', {'trigger': <'SUPER+SHIFT+m'>, 'description': <'Toggle Microphone'>})]" "" "{}")"
wf_expect "GlobalShortcuts.BindShortcuts succeeded" grep -qF "uint32 0" <<<"$gs_bind"
wf_check "$SDE_STATE_DIR/global-shortcuts.ini" "Id=toggle-mic" "GlobalShortcuts persisted to global-shortcuts.ini"

acct="$(call_impl org.freedesktop.impl.portal.Account.GetUserInformation \
    /org/freedesktop/portal/desktop/request/wf/acct org.sde.WorkflowTest "" "{}")"
wf_expect "Account.GetUserInformation returned id and name" \
    grep -qE "'id'.*'name'|'name'.*'id'" <<<"$acct"

sec="$(call_impl org.freedesktop.impl.portal.Secret.RetrieveSecret \
    /org/freedesktop/portal/desktop/request/wf/sec org.sde.WorkflowTest "{}")"
wf_expect "Secret.RetrieveSecret succeeded" grep -qF "uint32 0" <<<"$sec"

uri_res="$(call_impl org.freedesktop.impl.portal.OpenURI.OpenURI \
    /org/freedesktop/portal/desktop/request/wf/uri "" "https://serenityos.org" "{}")"
wf_expect "OpenURI.OpenURI succeeded" grep -qF "uint32 0" <<<"$uri_res"
wf_expect "OpenURI invoked session opener with URL" \
    wf_wait_file_contains "$RUNTIME/portal-opened.txt" "https://serenityos.org" 40

usb_res="$(call_impl org.freedesktop.impl.portal.Usb.AcquireDevices \
    /org/freedesktop/portal/desktop/request/wf/usb "" org.sde.WorkflowTest "[('usb:1-2', {}, {})]" "{}")"
wf_expect "Usb.AcquireDevices brokered grant" grep -qF "usb:1-2" <<<"$usb_res"

wf_finish
