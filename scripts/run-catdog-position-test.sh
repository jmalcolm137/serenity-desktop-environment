#!/usr/bin/env bash
# ci-tier: fast
# CatDog's SerenityOS roaming capability (global pointer tracking + absolute
# window placement).
#
# CatDog follows the pointer through GUI::MouseTracker, which LibWM maps onto
# ext-input-observation-v1, and moves its own window with Window::move_to().
# xdg-shell deliberately has no absolute toplevel placement, so the SDE
# compositor provides serenity_toplevel.set_position (v6). This test drives the
# pointer across the output and asserts that CatDog actually converges on it.
#
# It runs at 1x and 2x: ext-input-observation-v1 reports positions relative to
# the surface and wlr_surface_state.width/height are already surface-local
# (logical) pixels, so a compositor that divided by the output scale again
# reported twice the real offset at 2x. CatDog then over-roamed and could run
# off the screen instead of stopping at the pointer.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init catdog-position
sde_test_export_roots
sde_test_private_runtime_dir

VI="$(sde_test_vi)"

# run_case <scale>: start a fresh compositor at <scale>, let CatDog roam to a
# known point, and assert the window ends up over it and stays on the output.
run_case() {
    local scale="$1"
    # The headless output's default mode is 1280x720 physical; at a scale of S
    # its logical (layout) size is 1280/S x 720/S. Expect/VI and the window
    # coordinates all use layout coordinates.
    local logical_w=$((1280 / scale))
    local logical_h=$((720 / scale))
    local target_x=$((logical_w * 3 / 4))
    local target_y=$((logical_h * 3 / 4))

    # Start CatDog a short, known distance from the target: the roaming timer
    # moves at most 16px per tick, so a full-screen chase would make the test
    # slow without exercising anything extra.
    local start_x=$((target_x - 200))
    local start_y=$((target_y - 120))
    (( start_x < 10 )) && start_x=10
    (( start_y < 10 )) && start_y=10

    sde_test_case "scale-$scale"
    local case_session="$CASE_RUNTIME/session"
    mkdir -p "$case_session/portal"
    cat > "$CASE_RUNTIME/WindowServer.ini" <<EOF
[Effects]
AnimateWindows=false
[Placement]
Windows=CatDog Demo:${start_x},${start_y}
EOF

    sde_test_case_compositor SDE_XWAYLAND=0 "SDE_OUTPUT_SCALE=$scale"

    env WAYLAND_DISPLAY="$CASE_SOCK" \
        LIBWM_SESSION_DIR="$case_session" \
        LIBWM_TRACE=1 \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$BUILD/bin/CatDog" > "$CASE_RUNTIME/catdog.log" 2>&1 &
    local catdog_pid=$!
    SDE_TEST_CLIENT_PIDS+=("$catdog_pid")

    sde_test_wait_log "$CASE_RUNTIME/comp.log" "toplevel mapped title='CatDog Demo'" 100 || true

    # Move the pointer to the target. CatDog dead-reckons between reports
    # (mouse_offset -= move), so one report starts a complete approach; it then
    # stops when the pointer is inside its window.
    local i
    for i in 1 2; do
        env WAYLAND_DISPLAY="$CASE_SOCK" "$VI" --extent "$logical_w" "$logical_h" \
            --move "$target_x" "$target_y" --sleep 100 --linger 150 >/dev/null 2>&1 || true
        sleep 0.3
    done

    # Wait until the window position stops changing (1s of identical reports,
    # bounded so a regression that never settles does not hang the suite).
    local last="" previous="" stable=0
    for _ in $(seq 1 60); do
        sleep 0.2
        last="$(grep "moved to content" "$CASE_RUNTIME/comp.log" | tail -1 || true)"
        if [[ "$last" == "$previous" ]]; then
            stable=$((stable + 1))
            (( stable >= 5 )) && break
        else
            stable=0
        fi
        previous="$last"
    done

    local coord final_x final_y
    coord="${last##*content }"
    final_x="${coord%,*}"
    final_y="${coord#*,}"

    echo "  scale ${scale}x: pointer ${target_x},${target_y}; CatDog settled at ${final_x:-?},${final_y:-?}"

    # A 32px window whose position is within one window of the pointer covers
    # it; the timer moves at most 16px per tick, so allow one more step.
    sde_test_expect "scale ${scale}x: CatDog mapped" \
        grep -q "toplevel mapped title='CatDog Demo'" "$CASE_RUNTIME/comp.log"
    sde_test_expect "scale ${scale}x: CatDog moved toward the pointer" \
        test -n "$final_x"
    sde_test_expect "scale ${scale}x: CatDog reached the pointer (x)" \
        test "${final_x:-99999}" -ge $((target_x - 48)) -a "${final_x:-99999}" -le $((target_x + 16))
    sde_test_expect "scale ${scale}x: CatDog reached the pointer (y)" \
        test "${final_y:-99999}" -ge $((target_y - 48)) -a "${final_y:-99999}" -le $((target_y + 16))
    sde_test_expect "scale ${scale}x: CatDog stayed on the output (x)" \
        test "${final_x:-99999}" -ge 0 -a "${final_x:-99999}" -le $((logical_w - 32))
    sde_test_expect "scale ${scale}x: CatDog stayed on the output (y)" \
        test "${final_y:-99999}" -ge 0 -a "${final_y:-99999}" -le $((logical_h - 32))
    sde_test_no_fault "$CASE_RUNTIME/comp.log" "$CASE_RUNTIME/catdog.log"

    sde_test_case_stop
}

run_case 1
run_case 2

sde_test_finish
