#!/usr/bin/env bash
# ci-tier: fast
# A scene change that does not come from Wayland traffic must still be painted.
#
# The compositor's main loop is LibCore's; Wayland is dispatched when its event
# fd is readable. wlroots schedules an output frame as a Wayland idle source,
# which does not make that fd readable, so a change made from a LibCore callback
# (the wallpaper/theme state watchers, timers, WindowManagerServer IPC) waited
# for unrelated Wayland traffic: on an idle desktop a new wallpaper only appeared
# when the pointer next moved, and a screencast never saw it.
#
# The compositor runs headless with no wallpaper and per-second frame tracing.
# Once it is idle, the desktop colour is changed through the state file alone
# (no client connected), and a frame must follow.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init idle-repaint
sde_test_export_roots
sde_test_build WindowServer

# Outside the watched state directory, so the trace's own writes cannot wake it.
TRACE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/sde-idle-repaint-trace.XXXXXX")"
TRACE="$TRACE_DIR/trace.json"
sde_test_cleanup_extra() { rm -rf "$TRACE_DIR"; }

frame_lines() { grep -c '"cat":"frame"' "$TRACE" 2>/dev/null || true; }

sde_test_compositor "SDE_TRACE_FILE=$TRACE" SDE_TRACE_FRAMES=1
# Let the startup frames finish; frame tracing writes at most one line a second.
sleep 2.5
before="$(frame_lines)"
echo "  frame trace lines once idle: $before"

printf '#00c040\n' > "$RUNTIME/wallpaper.color"
sleep 1.5
after="$(frame_lines)"
echo "  frame trace lines after the colour change: $after"

sde_test_expect "the compositor rendered the idle-time change (frames traced: $before -> $after)" \
    test "$after" -gt "$before"
sde_test_check "$RUNTIME/comp.log" 'wallpaper updated' "the compositor applied the new desktop colour"
sde_test_stop_compositor
sde_test_no_fault "$RUNTIME/comp.log"
sde_test_finish "$RUNTIME/comp.log"
