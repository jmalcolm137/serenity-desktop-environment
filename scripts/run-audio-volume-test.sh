#!/usr/bin/env bash
# ci-tier: full
# The Audio applet must control the system's default PipeWire sink, not only
# AudioServer's own mixed stream. This runs headless with a private PipeWire +
# WirePlumber, starts the Audio applet, and checks:
#   - the applet initialises from the sink's current volume (40%),
#   - wheeling over the applet changes the default sink volume (to 35%),
#   - right-clicking toggles the default sink's mute,
#   - the volume keys adjust the default sink and the applet follows live,
#   - an external wpctl change is followed by the applet (next wheel is 75%, not
#     a step from the stale 35%).
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"

if [[ "${1:-}" != "--inner" ]]; then
    for tool in pipewire wireplumber wpctl pw-dump pw-cli dbus-run-session; do
        if ! command -v "$tool" >/dev/null 2>&1; then
            echo "note: $tool is not installed; skipping the audio volume test"
            echo "==> audio-volume test SKIPPED"
            exit 0
        fi
    done
    RUN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/sde-audio-volume-run.XXXXXX")"
    chmod 700 "$RUN_DIR"
    set +e
    XDG_RUNTIME_DIR="$RUN_DIR" dbus-run-session -- "$0" --inner
    status=$?
    set -e
    rm -rf "$RUN_DIR" 2>/dev/null || true
    exit "$status"
fi

. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init audio-volume
sde_test_export_roots
sde_test_private_runtime_dir
sde_test_build WindowServer sde-tools
"$SDE_ROOT/scripts/build-services.sh" >/dev/null 2>&1 || true
"$SDE_ROOT/scripts/build-applets.sh" >/dev/null 2>&1 || true

[[ -x "$SDE_ROOT/build/AudioServer/AudioServer" ]] || { echo "SKIP: AudioServer not built"; exit 0; }
APPLET="$SDE_ROOT/build/Applets/Audio"
[[ -x "$APPLET" ]] || { echo "SKIP: Audio applet not built"; exit 0; }
VIT="$SDE_ROOT/build/input-test/virtual-input-test"
[[ -x "$VIT" ]] || { echo "SKIP: virtual-input-test not built"; exit 0; }

# Private PipeWire + WirePlumber, isolated from any live user session.
export XDG_STATE_HOME="$RUNTIME/xdg-state"
mkdir -p "$XDG_STATE_HOME"
pipewire > "$RUNTIME/pipewire.log" 2>&1 &
PW_PID=$!
SDE_TEST_CLIENT_PIDS+=("$PW_PID")
for _ in $(seq 1 50); do [[ -S "$XDG_RUNTIME_DIR/pipewire-0" ]] && break; sleep 0.1; done
wireplumber > "$RUNTIME/wireplumber.log" 2>&1 &
WP_PID=$!
SDE_TEST_CLIENT_PIDS+=("$WP_PID")

# Wait for a default audio sink; CI has no sound card, so make a null sink when
# the private PipeWire graph exposes none. (wpctl exits 0 even when the
# default-nodes-api has no default, so inspect its output.)
has_default_sink() {
    wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null | grep -q '^Volume:'
}
for _ in $(seq 1 30); do
    has_default_sink && break
    sleep 0.1
done
if ! has_default_sink; then
    pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=sde-test-sink node.description="SDE Test Sink" media.class=Audio/Sink object.linger=true audio.position=[FL FR] }' > "$RUNTIME/create-sink.log" 2>&1 &
    SINK_CLIENT_PID=$!
    SDE_TEST_CLIENT_PIDS+=("$SINK_CLIENT_PID")
    for _ in $(seq 1 50); do
        has_default_sink && break
        sleep 0.1
    done
fi
if ! has_default_sink; then
    echo "note: private PipeWire has no audio sink; skipping the audio volume test"
    echo "==> audio-volume test SKIPPED"
    exit 0
fi

sink_volume() {
    wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null | awk '{print $2}'
}
sink_muted() {
    wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null | grep -q '\[MUTED\]'
}
wait_volume() {
    local expected="$1" tries="${2:-40}"
    for _ in $(seq 1 "$tries"); do
        local current
        current="$(sink_volume)"
        awk -v a="$current" -v b="$expected" 'BEGIN { d = a - b; if (d < 0) d = -d; exit !(d < 0.03) }' && return 0
        sleep 0.1
    done
    return 1
}
wait_muted() {
    local wanted="$1" tries="${2:-40}"
    for _ in $(seq 1 "$tries"); do
        if [[ "$wanted" == 1 ]]; then
            sink_muted && return 0
        else
            ! sink_muted && return 0
        fi
        sleep 0.1
    done
    return 1
}

wpctl set-mute @DEFAULT_AUDIO_SINK@ 0 >/dev/null 2>&1 || true
wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.40 >/dev/null
[[ "$(sink_volume)" == 0.40* ]] || { echo "note: could not set initial volume"; exit 0; }

SESSION_DIR="$RUNTIME/session"
mkdir -p "$SESSION_DIR/portal"
export LIBWM_SESSION_DIR="$SESSION_DIR"
APP_BIN="$RUNTIME/app-bin"
mkdir -p "$APP_BIN"
ln -sf "$SDE_ROOT/build/AudioServer/AudioServer" "$APP_BIN/AudioServer"
ln -sf "$APPLET" "$APP_BIN/Audio"

sde_test_compositor --startup "$APPLET" LIBWM_APP_BIN_DIR="$APP_BIN"
sde_test_wait_log "$RUNTIME/comp.log" "AudioServer: tracking default sink" 100 || true
sde_test_wait_log "$RUNTIME/comp.log" "AppletManager: layout 'Audio'" 100 || true
sleep 1

applet_pos="$(grep "AppletManager: layout 'Audio'" "$RUNTIME/comp.log" | tail -1 | sed -E "s/.*'Audio' [0-9]+x[0-9]+\+(-?[0-9]+),(-?[0-9]+).*/\1 \2/")"
if [[ ! "$applet_pos" =~ ^-?[0-9]+[[:space:]]-?[0-9]+$ ]]; then
    echo "FAIL: could not find the Audio applet position in the compositor log"
    tail -30 "$RUNTIME/comp.log" || true
    exit 1
fi
read -r ax ay <<<"$applet_pos"
cx=$((ax + 8))
cy=$((ay + 8))

fail=0

# Applet initial volume must be the sink's 40%; a wheel-down step lowers it to
# 35% (if the applet had started at its old 100% default it would set 95%).
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --move "$cx" "$cy" --sleep 100 --axis 0 1 --sleep 200 >/dev/null 2>&1 || true
if wait_volume 0.35; then
    echo "  ok: wheeling the audio applet controls the default sink (40% -> 35%)"
else
    echo "  FAIL: default sink volume is $(sink_volume), expected 0.35"; fail=1
fi

# Right-click toggles the system mute.
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --move "$cx" "$cy" --sleep 50 --button 0x111 press --sleep 50 --button 0x111 release --sleep 200 >/dev/null 2>&1 || true
if sink_muted; then
    echo "  ok: right-clicking the audio applet mutes the default sink"
else
    echo "  FAIL: right-clicking did not mute the default sink"; fail=1
fi
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --move "$cx" "$cy" --sleep 50 --button 0x111 press --sleep 50 --button 0x111 release --sleep 200 >/dev/null 2>&1 || true
if ! sink_muted; then
    echo "  ok: right-clicking again unmutes the default sink"
else
    echo "  FAIL: right-clicking again did not unmute the default sink"; fail=1
fi

# The volume keys are handled by the compositor via AudioServer: raise 50% ->
# 55%, then wheel the applet down — it must follow from 55% (to 50%), proving
# the applet received the key's live volume broadcast. Then the lower-volume and
# mute keys.
wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.50 >/dev/null
sleep 0.3
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --key 115 press --sleep 50 --key 115 release --linger 200 >/dev/null 2>&1 || true
if wait_volume 0.55; then
    echo "  ok: the volume-up key raises the default sink (50% -> 55%)"
else
    echo "  FAIL: volume-up key left the default sink at $(sink_volume), expected 0.55"; fail=1
fi
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --move "$cx" "$cy" --sleep 100 --axis 0 1 --sleep 200 >/dev/null 2>&1 || true
if wait_volume 0.50; then
    echo "  ok: the Audio applet follows a volume-key change live (55% -> 50%)"
else
    echo "  FAIL: the applet did not follow the volume-key change (sink $(sink_volume), expected 0.50)"; fail=1
fi
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --key 114 press --sleep 50 --key 114 release --linger 200 >/dev/null 2>&1 || true
if wait_volume 0.45; then
    echo "  ok: the volume-down key lowers the default sink (50% -> 45%)"
else
    echo "  FAIL: volume-down key left the default sink at $(sink_volume), expected 0.45"; fail=1
fi
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --key 113 press --sleep 50 --key 113 release --linger 200 >/dev/null 2>&1 || true
if wait_muted 1; then
    echo "  ok: the mute key mutes the default sink"
else
    echo "  FAIL: the mute key did not mute the default sink"; fail=1
fi
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --key 113 press --sleep 50 --key 113 release --linger 200 >/dev/null 2>&1 || true
if wait_muted 0; then
    echo "  ok: the mute key again unmutes the default sink"
else
    echo "  FAIL: the mute key again did not unmute the default sink"; fail=1
fi

# An external mixer change must reach the applet.
wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.80 >/dev/null
sleep 0.5
env WAYLAND_DISPLAY="$SOCK" "$VIT" --extent 1280 720 \
    --move "$cx" "$cy" --sleep 100 --axis 0 1 --sleep 200 >/dev/null 2>&1 || true
if wait_volume 0.75; then
    echo "  ok: an external sink volume change is reflected by the applet (80% -> 75%)"
else
    echo "  FAIL: default sink volume is $(sink_volume), expected 0.75 after external change"; fail=1
fi

if [[ "$fail" -ne 0 ]]; then
    echo "--- compositor log (tail) ---"; tail -40 "$RUNTIME/comp.log" || true
    echo "==> audio-volume test FAILED"
    exit 1
fi
echo "==> audio-volume test PASSED"
