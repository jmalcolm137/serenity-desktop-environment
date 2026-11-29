#!/usr/bin/env bash
# ci-tier: fast
# CatDog's SerenityOS roaming capability (global pointer tracking + absolute
# window placement).
#
# CatDog follows the pointer through GUI::MouseTracker, which LibWM maps onto
# ext-input-observation-v1, and moves its own window with Window::move_to().
# xdg-shell deliberately has no absolute toplevel placement, so the SDE
# compositor provides serenity_toplevel.set_position (v6). This test drives the
# pointer across the output and asserts that CatDog actually moves on screen.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init catdog-position
sde_test_export_roots
sde_test_private_runtime_dir

SESSION_DIR="$RUNTIME/session"
mkdir -p "$SESSION_DIR/portal"
export LIBWM_SESSION_DIR="$SESSION_DIR"

cat > "$RUNTIME/WindowServer.ini" <<'EOF'
[Effects]
AnimateWindows=false
[Placement]
Windows=CatDog Demo:500,300
EOF

sde_test_compositor SDE_XWAYLAND=0 LIBWM_SESSION_DIR="$SESSION_DIR"
VI="$(sde_test_vi)"

env WAYLAND_DISPLAY="$SOCK" \
    LIBWM_SESSION_DIR="$SESSION_DIR" \
    SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
    LD_LIBRARY_PATH="$BUILD/lib" \
    "$BUILD/bin/CatDog" > "$RUNTIME/catdog.log" 2>&1 &
CATDOG_PID=$!
SDE_TEST_CLIENT_PIDS+=("$CATDOG_PID")

sde_test_wait_log "$RUNTIME/comp.log" "toplevel mapped title='CatDog Demo'" 100 || true

# Put the pointer far away, then sweep it around: CatDog's timer moves the
# window toward the pointer. Each step uses the new set_position request.
for position in "100 100" "1000 100" "1100 650" "200 600" "700 350"; do
    read -r x y <<<"$position"
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --move "$x" "$y" --sleep 150 --linger 100 >/dev/null 2>&1 || true
    sleep 0.3
done

grep "moved to content" "$RUNTIME/comp.log" | tail -10 || true
MOVES="$(grep -c "moved to content" "$RUNTIME/comp.log" || true)"

sde_test_expect "CatDog mapped" grep -q "toplevel mapped title='CatDog Demo'" "$RUNTIME/comp.log"
sde_test_expect "CatDog followed the pointer and moved its window" test "${MOVES:-0}" -gt 0
sde_test_no_fault "$RUNTIME/comp.log" "$RUNTIME/catdog.log"
sde_test_finish "$RUNTIME/catdog.log"
