#!/usr/bin/env bash
# Session runtime directories must live in the user's private XDG runtime
# directory, not in the shared/predictable /tmp/session/0 path. Run the
# LaunchServer and the session supervisor without LIBWM_SESSION_DIR and verify
# both derive and secure $XDG_RUNTIME_DIR/sde-session.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
RUNTIME="$(mktemp -d "${TMPDIR:-/tmp}/sde-session-dir.XXXXXX")"
chmod 700 "$RUNTIME"
trap 'rm -rf "$RUNTIME"' EXIT

unset LIBWM_SESSION_DIR
mkdir -p "$RUNTIME/run" "$RUNTIME/state"
chmod 700 "$RUNTIME/run"
printf 'sde-test\n' > "$RUNTIME/state/xwayland-display"
export XDG_RUNTIME_DIR="$RUNTIME/run"

echo "=== LaunchServer creates a private session directory under XDG_RUNTIME_DIR ==="
env -u LIBWM_SESSION_DIR XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" SDE_STATE_DIR="$RUNTIME/state" \
    "$SDE_ROOT/build/LaunchServer/LaunchServer" > "$RUNTIME/launch.log" 2>&1 &
LAUNCH_PID=$!
for _ in $(seq 1 50); do
    [[ -S "$XDG_RUNTIME_DIR/sde-session/portal/launch" ]] && break
    sleep 0.1
done
if [[ -S "$XDG_RUNTIME_DIR/sde-session/portal/launch" ]]; then
    echo "  ok: socket is in \$XDG_RUNTIME_DIR/sde-session/portal/launch"
else
    echo "  FAIL: socket was not created in the runtime directory"
    cat "$RUNTIME/launch.log"
    exit 1
fi
mode="$(python3 -c 'import os,sys; print(oct(os.stat(sys.argv[1]).st_mode & 0o777)[2:])' "$XDG_RUNTIME_DIR/sde-session")"
if [[ "$mode" == "700" ]]; then
    echo "  ok: session directory is mode 700"
else
    echo "  FAIL: session directory mode is $mode"
    exit 1
fi
kill "$LAUNCH_PID" 2>/dev/null || true
wait "$LAUNCH_PID" 2>/dev/null || true

echo "=== LaunchServer refuses a symlinked session directory ==="
mkdir -p "$RUNTIME/bad-run" "$RUNTIME/attacker"
chmod 700 "$RUNTIME/bad-run" "$RUNTIME/attacker"
ln -s "$RUNTIME/attacker" "$RUNTIME/bad-run/sde-session"
set +e
timeout 5 env -u LIBWM_SESSION_DIR XDG_RUNTIME_DIR="$RUNTIME/bad-run" SDE_STATE_DIR="$RUNTIME/state" \
    "$SDE_ROOT/build/LaunchServer/LaunchServer" > "$RUNTIME/bad-launch.log" 2>&1
bad_status=$?
set -e
if [[ "$bad_status" -ne 0 ]] && [[ ! -e "$RUNTIME/attacker/portal/launch" ]]; then
    echo "  ok: symlinked session directory is rejected"
else
    echo "  FAIL: LaunchServer accepted a symlinked session directory (status $bad_status)"
    cat "$RUNTIME/bad-launch.log"
    exit 1
fi

echo "=== sde-session.sh exports and secures LIBWM_SESSION_DIR ==="
mkdir -p "$RUNTIME/services" "$RUNTIME/apps"
for service in WebContent RequestServer SQLServer NotificationServer AudioServer WebWorker ImageDecoder MediaServer VideoDecoderServer; do
    printf '#!/bin/sh\nexit 0\n' > "$RUNTIME/services/$service"
    chmod +x "$RUNTIME/services/$service"
done
cat > "$RUNTIME/stub-compositor" <<'EOF'
#!/bin/sh
printf '%s' "${LIBWM_SESSION_DIR:-}" > "$SDE_TEST_DUMP"
sleep 0.3
EOF
chmod +x "$RUNTIME/stub-compositor"
env -u LIBWM_SESSION_DIR XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
    SDE_TEST_DUMP="$RUNTIME/env.dump" \
    SDE_SESSION_COMPOSITOR="$RUNTIME/stub-compositor" \
    SDE_SESSION_AUTOSTART=0 SDE_SESSION_RESTORE=0 \
    SDE_SESSION_MAX_RESTARTS=0 SDE_SESSION_RESTART_DELAY=0 \
    SDE_SERVICE_BIN_DIR="$RUNTIME/services" SDE_SESSION_APP_BIN_DIR="$RUNTIME/apps" \
    SDE_SESSION_SLEEP_BIN="$RUNTIME/no-sleep" SDE_SESSION_IDLE_SECONDS=0 SDE_KEYRING=0 \
    SDE_STATE_DIR="$RUNTIME/state" LIBWM_SESSION_BIN_DIR="$RUNTIME/sbin" \
    timeout 15 "$SDE_ROOT/scripts/sde-session.sh" > "$RUNTIME/session.log" 2>&1 || true
dump="$(cat "$RUNTIME/env.dump" 2>/dev/null || true)"
if [[ "$dump" == "$XDG_RUNTIME_DIR/sde-session" ]]; then
    echo "  ok: supervisor exported LIBWM_SESSION_DIR=$dump"
else
    echo "  FAIL: supervisor LIBWM_SESSION_DIR is '$dump'"
    tail -20 "$RUNTIME/session.log"
    exit 1
fi
mode="$(python3 -c 'import os,sys; print(oct(os.stat(sys.argv[1]).st_mode & 0o777)[2:])' "$XDG_RUNTIME_DIR/sde-session")"
if [[ "$mode" == "700" ]]; then
    echo "  ok: supervisor leaves the session directory mode 700"
else
    echo "  FAIL: supervisor session directory mode is $mode"
    exit 1
fi

echo "=== session path helpers follow the XDG/SDE precedence ==="
. "$SDE_ROOT/scripts/lib/sde-paths.sh"
check_state() {
    local label="$1" expected="$2"
    shift 2
    local actual
    actual="$(env -u SDE_STATE_DIR -u XDG_CONFIG_HOME -u HOME "$@" bash -c '. "$1"; sde_paths_state_dir' _ "$SDE_ROOT/scripts/lib/sde-paths.sh")"
    if [[ "$actual" == "$expected" ]]; then
        echo "  ok: $label -> $actual"
    else
        echo "  FAIL: $label -> '$actual' (expected '$expected')"
        exit 1
    fi
}
check_state "SDE_STATE_DIR overrides" "$RUNTIME/explicit" SDE_STATE_DIR="$RUNTIME/explicit" XDG_CONFIG_HOME="$RUNTIME/cfg" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR"
check_state "XDG_CONFIG_HOME fallback" "$RUNTIME/cfg/sde" XDG_CONFIG_HOME="$RUNTIME/cfg" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR"
mkdir -p "$RUNTIME/home"
check_state "HOME fallback" "$RUNTIME/home/.config/sde" HOME="$RUNTIME/home" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR"
check_state "runtime fallback without HOME/config" "$XDG_RUNTIME_DIR/sde-state" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR"

cat > "$RUNTIME/stub-paths" <<'EOF'
#!/bin/sh
env | grep -E '^(SDE_STATE_DIR|XDG_RUNTIME_DIR|LIBWM_SESSION_DIR|LIBWM_APP_BIN_DIR)=' | sort > "$SDE_TEST_DUMP"
sleep 0.2
EOF
chmod +x "$RUNTIME/stub-paths"
env -u SDE_STATE_DIR -u LIBWM_SESSION_DIR \
    XDG_CONFIG_HOME="$RUNTIME/cfg" XDG_RUNTIME_DIR="$RUNTIME/run" \
    SDE_TEST_DUMP="$RUNTIME/paths.dump" \
    SDE_SESSION_COMPOSITOR="$RUNTIME/stub-paths" \
    SDE_SESSION_AUTOSTART=0 SDE_SESSION_RESTORE=0 \
    SDE_SESSION_MAX_RESTARTS=0 SDE_SESSION_RESTART_DELAY=0 \
    SDE_SERVICE_BIN_DIR="$RUNTIME/services" \
    SDE_SESSION_SLEEP_BIN="$RUNTIME/no-sleep" SDE_SESSION_IDLE_SECONDS=0 SDE_KEYRING=0 \
    LIBWM_SESSION_BIN_DIR="$RUNTIME/sbin-paths" \
    timeout 15 "$SDE_ROOT/scripts/sde-session.sh" > "$RUNTIME/session-paths.log" 2>&1 || true
paths_dump="$(cat "$RUNTIME/paths.dump" 2>/dev/null || true)"
for expected in \
    "SDE_STATE_DIR=$RUNTIME/cfg/sde" \
    "XDG_RUNTIME_DIR=$RUNTIME/run" \
    "LIBWM_SESSION_DIR=$RUNTIME/run/sde-session" \
    "LIBWM_APP_BIN_DIR=$RUNTIME/run/sde-app-bin"; do
    if grep -qxF "$expected" <<<"$paths_dump"; then
        echo "  ok: supervisor exports $expected"
    else
        echo "  FAIL: missing '$expected' in session environment:"
        echo "$paths_dump"
        tail -20 "$RUNTIME/session-paths.log"
        exit 1
    fi
done

echo "=== sde-session.sh uses private temporary dirs when the XDG vars are unset ==="
mkdir -p "$RUNTIME/tmp"
chmod 700 "$RUNTIME/tmp"
env -u XDG_RUNTIME_DIR -u SDE_STATE_DIR -u XDG_CONFIG_HOME -u HOME \
    TMPDIR="$RUNTIME/tmp" \
    SDE_TEST_DUMP="$RUNTIME/env-fallback.dump" \
    SDE_SESSION_COMPOSITOR="$RUNTIME/stub-compositor" \
    SDE_SESSION_AUTOSTART=0 SDE_SESSION_RESTORE=0 \
    SDE_SESSION_MAX_RESTARTS=0 SDE_SESSION_RESTART_DELAY=0 \
    SDE_SERVICE_BIN_DIR="$RUNTIME/services" \
    SDE_SESSION_SLEEP_BIN="$RUNTIME/no-sleep" SDE_SESSION_IDLE_SECONDS=0 SDE_KEYRING=0 \
    LIBWM_SESSION_BIN_DIR="$RUNTIME/sbin-fallback" \
    timeout 15 "$SDE_ROOT/scripts/sde-session.sh" > "$RUNTIME/session-fallback.log" 2>&1 || true
fallback_dump="$(cat "$RUNTIME/env-fallback.dump" 2>/dev/null || true)"
if [[ "$fallback_dump" == "$RUNTIME/tmp"/sde-runtime.*/sde-session ]] && [[ "$fallback_dump" != "/tmp/sde-session" ]]; then
    echo "  ok: fallback session dir is private under TMPDIR ($fallback_dump)"
else
    echo "  FAIL: fallback session dir is '$fallback_dump'"
    tail -20 "$RUNTIME/session-fallback.log"
    exit 1
fi

echo "=== start-sde-session cleans up services on a nonzero supervisor exit ==="
mkdir -p "$RUNTIME/startup" "$RUNTIME/start-run" "$RUNTIME/start-state" "$RUNTIME/start-home"
cat > "$RUNTIME/startup/fake-service" <<EOF
#!/bin/sh
echo \$\$ > "$RUNTIME/startup/service.pid"
trap 'exit 0' TERM INT
while :; do sleep 1; done
EOF
cat > "$RUNTIME/startup/fake-comp" <<'EOF'
#!/bin/sh
exit 1
EOF
chmod +x "$RUNTIME/startup/fake-service" "$RUNTIME/startup/fake-comp"
set +e
env -u SDE_BACKENDS -u SDE_ALLOW_NO_DRM \
    HOME="$RUNTIME/start-home" XDG_CONFIG_HOME="$RUNTIME/start-home/.config" \
    XDG_RUNTIME_DIR="$RUNTIME/start-run" SDE_STATE_DIR="$RUNTIME/start-state" \
    SDE_COMPOSITOR_BIN="$RUNTIME/startup/fake-comp" \
    SDE_BACKENDS=headless WLR_BACKENDS=headless \
    SDE_LAUNCH_SERVER_BIN="$RUNTIME/startup/fake-service" \
    SDE_IMAGE_DECODER_BIN="$RUNTIME/startup/none" \
    SDE_PORTAL_BACKEND_BIN="$RUNTIME/startup/none" \
    SDE_SETTINGS_PORTAL_BIN="$RUNTIME/startup/none" \
    SDE_NOTIFICATIONS_BIN="$RUNTIME/startup/none" \
    SDE_POLKIT_AGENT="$RUNTIME/startup/none" \
    SDE_AUTH_DIALOG="$RUNTIME/startup/none" \
    SDE_SESSION_AUTOSTART=0 SDE_SESSION_RESTORE=0 \
    SDE_SESSION_MAX_RESTARTS=0 SDE_SESSION_RESTART_DELAY=0 \
    SDE_SESSION_SLEEP_BIN="$RUNTIME/no-sleep" SDE_SESSION_IDLE_SECONDS=0 SDE_KEYRING=0 \
    SDE_SESSION_SHELL="/bin/true" SDE_SESSION_LOG="$RUNTIME/startup/start.log" \
    timeout 20 "$SDE_ROOT/scripts/start-sde-session.sh" > "$RUNTIME/startup/out.log" 2>&1
start_status=$?
set -e
if [[ "$start_status" -ne 0 ]]; then
    echo "  ok: start-sde-session propagated the supervisor's nonzero status ($start_status)"
else
    echo "  FAIL: start-sde-session returned 0 after a failing supervisor"
    exit 1
fi
service_pid="$(cat "$RUNTIME/startup/service.pid" 2>/dev/null || true)"
if [[ -z "$service_pid" ]]; then
    echo "  FAIL: the stub service never started"
    tail -30 "$RUNTIME/startup/start.log" 2>/dev/null || true
    exit 1
fi
for _ in $(seq 1 40); do
    kill -0 "$service_pid" 2>/dev/null || break
    sleep 0.05
done
if kill -0 "$service_pid" 2>/dev/null; then
    echo "  FAIL: launch service $service_pid survived a failing supervisor"
    kill -KILL "$service_pid" 2>/dev/null || true
    exit 1
else
    echo "  ok: start-sde-session cleaned up the launch service on exit"
fi

echo "==> session-dir test PASSED"
