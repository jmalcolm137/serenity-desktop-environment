#!/usr/bin/env bash
# The portal backend must reject application-facing calls from peers that are
# not the owner of org.freedesktop.portal.Desktop. Tests drive the backend
# directly on a private session bus without that frontend, so this script
# explicitly unsets the test-only bypass used by the other portal tests.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
PORTAL="$SDE_ROOT/build/tools/xdg-desktop-portal-serenity"

"$SDE_ROOT/scripts/build-tools.sh" >/dev/null

if [ "${1:-}" != "--inner" ]; then
    RUNTIME="$(mktemp -d "${TMPDIR:-/tmp}/sde-portal-auth.XXXXXX")"
    trap 'rm -rf "$RUNTIME"' EXIT
    export SDE_PORTAL_AUTH_TEST_RUNTIME="$RUNTIME"
    exec dbus-run-session -- "$0" --inner
fi

RUNTIME="$SDE_PORTAL_AUTH_TEST_RUNTIME"
export XDG_RUNTIME_DIR="$RUNTIME"
export SDE_STATE_DIR="$RUNTIME"
unset SDE_PORTAL_INSECURE_ALLOW_ANY_SENDER
DEST="org.freedesktop.impl.portal.desktop.serenity"
OBJ="/org/freedesktop/portal/desktop"

env -u SDE_PORTAL_INSECURE_ALLOW_ANY_SENDER \
    SDE_STATE_DIR="$RUNTIME" XDG_RUNTIME_DIR="$RUNTIME" \
    "$PORTAL" > "$RUNTIME/portal.log" 2>&1 &
PORTAL_PID=$!
trap 'kill "$PORTAL_PID" 2>/dev/null || true; wait "$PORTAL_PID" 2>/dev/null || true' EXIT

for _ in $(seq 1 50); do
    gdbus call --session --dest "$DEST" --object-path "$OBJ" --method org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1 && break
    sleep 0.1
done

fail=0
check() {
    if grep -qF "$1" <<<"$2"; then
        echo "  ok: $1"
    else
        echo "  FAIL: $1 (got: $2)"
        fail=1
    fi
}
call() { gdbus call --session --dest "$DEST" --object-path "$OBJ" --method "$@" 2>&1; }

echo "=== untrusted peer is denied ==="
check "()" "$(call org.freedesktop.DBus.Peer.Ping)"
check "AccessDenied" "$(call org.freedesktop.impl.portal.Settings.Read org.freedesktop.appearance color-scheme)"
check "AccessDenied" "$(call org.freedesktop.impl.portal.Screenshot.Screenshot /h app "" "{}")"
check "AccessDenied" "$(call org.freedesktop.impl.portal.Screenshot.PickColor /h app "" "{}")"
check "AccessDenied" "$(call org.freedesktop.impl.portal.Secret.RetrieveSecret /h app "{}")"
check "AccessDenied" "$(call org.freedesktop.impl.portal.DynamicLauncher.Launch /h app "" /tmp/x.desktop "{}")"
check "AccessDenied" "$(call org.freedesktop.impl.portal.Usb.AcquireDevices /h "" app "[('usb:1-1', {}, {})]" "{}")"

echo "--- portal log ---"
tail -5 "$RUNTIME/portal.log" || true
if [[ "$fail" -ne 0 ]]; then
    echo "==> portal auth test FAILED"
    exit 1
fi
echo "==> portal auth test PASSED"
