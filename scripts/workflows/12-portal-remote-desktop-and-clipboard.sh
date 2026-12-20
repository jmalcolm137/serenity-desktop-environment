#!/usr/bin/env bash
# User Workflow 12: XDG Desktop Portal — RemoteDesktop, Clipboard & ScreenCast
#
# Simulates a remote-desktop / screen-sharing client connecting to a live SDE
# desktop through xdg-desktop-portal-serenity:
#   1. Starts a RemoteDesktop session with Keyboard + Pointer devices, opts
#      into Clipboard.RequestClipboard, and starts the session with persist_mode=2
#      (verifying clipboard_enabled=true, devices=3, and restore_data returned).
#   2. Opens a real TextEditor on disk and drives it purely through the
#      RemoteDesktop portal D-Bus API (NotifyPointerMotionAbsolute,
#      NotifyPointerButton, NotifyKeyboardKeycode) to click, type "ok", and save
#      with Ctrl+S — verifying the file on disk receives the remote keystrokes.
#   3. Exercises Clipboard portal (SetSelection, invalid MIME/serial guards).
#   4. Verifies ScreenCast portal properties (AvailableSourceTypes,
#      AvailableCursorModes), CreateSession, and SelectSources (including
#      launching the real ScreenCastChooser LibGUI dialog and dismissing it
#      cleanly via Request.Close).
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/workflows/lib.sh
. "$SDE_ROOT/scripts/workflows/lib.sh"

wf_init portal-remote-screencast
PORTAL_BIN="$SDE_ROOT/build/tools/xdg-desktop-portal-serenity"
CHOOSER_BIN="$SDE_ROOT/build/ScreenCastChooser/ScreenCastChooser"
wf_require_bin "$PORTAL_BIN" "xdg-desktop-portal-serenity"
wf_require_bin "$BUILD/bin/TextEditor" "TextEditor"

if ! command -v gdbus >/dev/null 2>&1; then
    echo "SKIP: gdbus is not installed"
    exit 0
fi

wf_start_dbus

# RemoteDesktop.Start asks for user consent through the AccessDialog seam; use
# a user-approval stub so the workflow can exercise the remote-input path.
ALLOW_DIALOG="$(wf_make_allow_dialog)"

DEST="org.freedesktop.impl.portal.desktop.serenity"
OBJ="/org/freedesktop/portal/desktop"
call_impl() {
    gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" --method "$@" 2>&1
}

DOC="$WF_WORKDIR/remote-typed.txt"
: > "$DOC"

wf_write_ini "[Placement]
Windows=remote-typed.txt:80,60,600,400;Text Editor:80,60,600,400"

echo "== (1) Boot desktop, TextEditor, and portal backend =="
wf_start_desktop

wf_launch_app editor "$BUILD/bin/TextEditor" "$DOC"
wf_expect "TextEditor mapped" wf_wait_window_mapped "Text Editor|remote-typed.txt" 80
sleep 0.6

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
    SDE_PORTAL_ACCESS_DIALOG="$ALLOW_DIALOG" \
    ${CHOOSER_BIN:+SDE_PORTAL_CHOOSER="$CHOOSER_BIN"} \
    "$PORTAL_BIN" > "$RUNTIME/portal-backend.log" 2>&1 &
SDE_TEST_CLIENT_PIDS+=("$!")

ready=0
for _ in $(seq 1 80); do
    if call_impl org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1; then
        ready=1
        break
    fi
    sleep 0.1
done
wf_expect "portal backend ready" test "$ready" -eq 1

echo "== (2) Create RemoteDesktop session + Clipboard opt-in + persist_mode =="
RD_REQ="/org/freedesktop/portal/desktop/request/wf/rd1"
RD_SESH="/org/freedesktop/portal/desktop/session/wf/rd1"

r_create="$(call_impl org.freedesktop.impl.portal.RemoteDesktop.CreateSession "$RD_REQ" "$RD_SESH" org.sde.RemoteTest "{}")"
wf_expect "RemoteDesktop.CreateSession succeeded" grep -qF "uint32 0" <<<"$r_create"

r_sel="$(call_impl org.freedesktop.impl.portal.RemoteDesktop.SelectDevices "$RD_REQ" "$RD_SESH" org.sde.RemoteTest "{'types': <uint32 3>, 'persist_mode': <uint32 2>}")"
wf_expect "RemoteDesktop.SelectDevices (keyboard+pointer, persist_mode=2) succeeded" grep -qF "uint32 0" <<<"$r_sel"

r_clip="$(call_impl org.freedesktop.impl.portal.Clipboard.RequestClipboard "$RD_SESH" "{}")"
wf_expect "Clipboard.RequestClipboard succeeded" grep -qF "()" <<<"$r_clip"

r_start="$(call_impl org.freedesktop.impl.portal.RemoteDesktop.Start "$RD_REQ" "$RD_SESH" org.sde.RemoteTest "" "{}")"
wf_expect "RemoteDesktop.Start enabled clipboard" grep -qF "'clipboard_enabled': <true>" <<<"$r_start"
wf_expect "RemoteDesktop.Start granted keyboard+pointer (devices=3)" grep -qF "'devices': <uint32 3>" <<<"$r_start"
wf_expect "RemoteDesktop.Start returned restore_data" grep -qF "'restore_data'" <<<"$r_start"

echo "== (3) Drive live TextEditor via RemoteDesktop Notify* portal methods =="
SHOT_BEFORE="$(wf_screenshot rd-before)"
wf_assert_screen_nonblank "$SHOT_BEFORE" "TextEditor desktop before remote input renders cleanly"

# Move pointer into TextEditor and click to focus its text widget.
call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyPointerMotionAbsolute "$RD_SESH" "{}" 0 300.0 240.0 >/dev/null
call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyPointerButton "$RD_SESH" "{}" 272 1 >/dev/null
sleep 0.05
call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyPointerButton "$RD_SESH" "{}" 272 0 >/dev/null
sleep 0.2

# Type "ok" (evdev: o=24, k=37) and save with Ctrl+S (ctrl=29, s=31) over RemoteDesktop.
for kc in 24 37; do
    call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyKeyboardKeycode "$RD_SESH" "{}" "$kc" 1 >/dev/null
    sleep 0.04
    call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyKeyboardKeycode "$RD_SESH" "{}" "$kc" 0 >/dev/null
    sleep 0.04
done
sleep 0.1
call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyKeyboardKeycode "$RD_SESH" "{}" 29 1 >/dev/null
sleep 0.04
call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyKeyboardKeycode "$RD_SESH" "{}" 31 1 >/dev/null
sleep 0.04
call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyKeyboardKeycode "$RD_SESH" "{}" 31 0 >/dev/null
sleep 0.04
call_impl org.freedesktop.impl.portal.RemoteDesktop.NotifyKeyboardKeycode "$RD_SESH" "{}" 29 0 >/dev/null

wf_expect "RemoteDesktop keystrokes typed & saved into TextEditor file on disk" \
    wf_wait_file_contains "$DOC" "ok" 60

SHOT_AFTER="$(wf_screenshot rd-after)"
wf_assert_screens_differ "$SHOT_BEFORE" "$SHOT_AFTER" "RemoteDesktop typing visibly updated TextEditor"

echo "== (4) Clipboard portal method validation =="
wf_expect "Clipboard.SetSelection accepts text/plain" \
    grep -qF "()" <<<"$(call_impl org.freedesktop.impl.portal.Clipboard.SetSelection "$RD_SESH" "{'mime_types': <['text/plain']>}")"
wf_expect "Clipboard.SelectionRead rejects unknown MIME cleanly" \
    grep -qF "InvalidArgs" <<<"$(call_impl org.freedesktop.impl.portal.Clipboard.SelectionRead "$RD_SESH" "application/x-unknown-wf")"
wf_expect "Clipboard.SetSelection clears selection cleanly" \
    grep -qF "()" <<<"$(call_impl org.freedesktop.impl.portal.Clipboard.SetSelection "$RD_SESH" "{'mime_types': <@as []>}")"

echo "== (5) ScreenCast portal capabilities & interactive ScreenCastChooser =="
src_types="$(call_impl org.freedesktop.impl.portal.ScreenCast.AvailableSourceTypes || true)"
cur_modes="$(call_impl org.freedesktop.impl.portal.ScreenCast.AvailableCursorModes || true)"
wf_expect "ScreenCast advertises monitor + window sources (3)" grep -qF "uint32 3" <<<"$src_types"
wf_expect "ScreenCast advertises hidden + embedded + metadata cursor modes (7)" grep -qF "uint32 7" <<<"$cur_modes"

SC_REQ="/org/freedesktop/portal/desktop/request/wf/sc1"
SC_SESH="/org/freedesktop/portal/desktop/session/wf/sc1"
sc_create="$(call_impl org.freedesktop.impl.portal.ScreenCast.CreateSession "$SC_REQ" "$SC_SESH" org.sde.ScreenCastTest "{}")"
wf_expect "ScreenCast.CreateSession succeeded" grep -qF "uint32 0" <<<"$sc_create"

if [[ -x "$CHOOSER_BIN" ]]; then
    SC_SEL_REQ="/org/freedesktop/portal/desktop/request/wf/sc_sel1"
    gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$OBJ" \
        --method org.freedesktop.impl.portal.ScreenCast.SelectSources \
        "$SC_SEL_REQ" "$SC_SESH" org.sde.ScreenCastTest "{'types': <uint32 3>, 'cursor_mode': <uint32 2>}" \
        > "$RUNTIME/sc-select.out" 2>&1 &
    SC_SEL_PID=$!
    wf_expect "ScreenCastChooser mapped on compositor" wf_wait_window_mapped "Share|Screen|Cast|Choose" 80
    sleep 0.4
    SHOT_CHOOSER="$(wf_screenshot screencast-chooser)"
    wf_assert_screens_differ "$SHOT_AFTER" "$SHOT_CHOOSER" "ScreenCastChooser visibly renders on screen"
    gdbus call --address "$WF_DBUS_ADDRESS" --dest "$DEST" --object-path "$SC_SEL_REQ" \
        --method org.freedesktop.impl.portal.Request.Close >/dev/null 2>&1 || true
    for _ in $(seq 1 50); do
        kill -0 "$SC_SEL_PID" 2>/dev/null || break
        sleep 0.1
    done
    wait "$SC_SEL_PID" 2>/dev/null || true
    wf_expect "ScreenCastChooser dismissed cleanly via Request.Close" \
        grep -qE "uint32 [012]" "$RUNTIME/sc-select.out"
fi

wf_finish
