#!/usr/bin/env bash
# UX-1 / DEV-1 regression: predictable titlebar click semantics.
#
# A single click on a maximized window's titlebar must only focus it (no restore,
# no geometry change). A real drag must move a normal window or restore-and-move
# a maximized one under the pointer. A double-click must toggle maximize/restore,
# and Restore must return to the saved geometry rather than the screen top edge.
# Right-clicking the titlebar opens the window menu, whose Restore item performs
# the same geometry restore. The same checks run for xdg-toplevels and X11
# server-side frames.
set -euo pipefail

# Xwayland's display names are shared globally through /tmp/.X11-unix. Isolate
# the X server in a private network namespace like the other X11 tests.
if [[ "${SDE_TEST_IN_NAMESPACE:-0}" != 1 ]]; then
    if unshare -Urnm true 2>/dev/null; then
        exec unshare -Urnm env SDE_TEST_IN_NAMESPACE=1 "$0" "$@"
    fi
    if [[ -S "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/sde" ]]; then
        echo "SKIP: a live session owns the X display and namespaces are unavailable"
        exit 0
    fi
else
    mkdir -p /tmp/.X11-unix
    mount -t tmpfs -o mode=1777 none /tmp/.X11-unix 2>/dev/null || true
fi

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
LIBGUI_WAYLAND_ROOT="${LIBGUI_WAYLAND_ROOT:-$SDE_ROOT/../libgui-wayland}"
SERENITY="${SERENITY:-$LIBGUI_WAYLAND_ROOT/serenity}"
BUILD="${BUILD:-$LIBGUI_WAYLAND_ROOT/build/lagom}"
COMP="$SDE_ROOT/build/WindowServer/WindowServer"
NATIVE="$SDE_ROOT/build/tools/native-app-test"
TOOLS_BUILD="$SDE_ROOT/build/titlebar-test"
X11_CLIENT="$TOOLS_BUILD/x11-titlebar-test"

"$SDE_ROOT/scripts/build-window-server.sh" >/dev/null
[[ -x "$NATIVE" ]] || "$SDE_ROOT/scripts/build-tools.sh" >/dev/null 2>&1 || true
[[ -x "$NATIVE" ]] || { echo "SKIP: native-app-test not built"; exit 0; }
VI="$SDE_ROOT/build/input-test/virtual-input-test"
if [[ ! -x "$VI" ]]; then
    VI="$("$SDE_ROOT/scripts/build-virtual-input.sh" | tail -1)"
fi
[[ -x "$VI" ]] || { echo "SKIP: virtual-input-test not built"; exit 0; }

mkdir -p "$TOOLS_BUILD"
if command -v cc >/dev/null; then
    cc -O2 "$SDE_ROOT/Tools/testing/x11-titlebar-test.c" -lX11 \
        -o "$X11_CLIENT" 2>/dev/null || true
fi

R="$(mktemp -d "${TMPDIR:-/tmp}/sde-titlebar.XXXXXX")"
chmod 700 "$R"
COMP_PID=""
CLIENT_PIDS=()

cleanup() {
    local pid
    for pid in "${CLIENT_PIDS[@]}"; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    if [[ -n "$COMP_PID" ]]; then
        kill -TERM -- "-$COMP_PID" 2>/dev/null || kill "$COMP_PID" 2>/dev/null || true
        wait "$COMP_PID" 2>/dev/null || true
    fi
    if [[ -n "${SOCK:-}" ]]; then
        rm -f "$XDG_RUNTIME_DIR/$SOCK"* 2>/dev/null || true
    fi
    for _ in $(seq 1 20); do
        rm -rf "$R" 2>/dev/null && return 0
        sleep 0.05
    done
    rm -rf "$R" 2>/dev/null || true
}
trap cleanup EXIT

fail=0
check() { # check <description> <condition-command...>
    local description="$1"
    shift
    if "$@"; then
        echo "  ok: $description"
    else
        echo "  FAIL: $description"
        fail=1
    fi
}
check_log() { # check_log <log> <fixed-string> <description>
    if grep -qF -- "$2" "$1"; then
        echo "  ok: $3"
    else
        echo "  FAIL: $3"
        fail=1
    fi
}
count_log() { # count_log <log> <fixed-string>
    grep -acF -- "$2" "$1" || true
}
wait_log() { # wait_log <log> <fixed-string> <tries>
    local log="$1" needle="$2" tries="${3:-80}"
    for _ in $(seq 1 "$tries"); do
        grep -qF -- "$needle" "$log" && return 0
        sleep 0.1
    done
    return 1
}
wait_socket() {
    for _ in $(seq 1 100); do
        [[ -S "$XDG_RUNTIME_DIR/$SOCK" ]] && return 0
        sleep 0.1
    done
    return 1
}

start_compositor() { # start_compositor <case-dir> <sock> <xwayland 0|1>
    local case_dir="$1"
    SOCK="$2"
    local xwayland="$3"
    mkdir -p "$case_dir/run"
    chmod 700 "$case_dir/run"
    export XDG_RUNTIME_DIR="$case_dir/run"
    setsid env -u WAYLAND_DISPLAY -u DISPLAY \
        WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 SDE_OUTPUT_SCALE=1 \
        SDE_STATE_DIR="$case_dir" \
        SDE_XWAYLAND="$xwayland" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        "$COMP" -n "$SOCK" > "$case_dir/comp.log" 2>&1 &
    COMP_PID=$!
    wait_socket || {
        echo "  FAIL: the compositor did not start"
        tail -20 "$case_dir/comp.log" 2>/dev/null || true
        fail=1
        return 1
    }
}

stop_compositor() {
    if [[ -n "$COMP_PID" ]]; then
        kill -TERM -- "-$COMP_PID" 2>/dev/null || kill "$COMP_PID" 2>/dev/null || true
        wait "$COMP_PID" 2>/dev/null || true
        COMP_PID=""
    fi
    local pid
    for pid in "${CLIENT_PIDS[@]}"; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    CLIENT_PIDS=()
}

start_wayland_client() { # start_wayland_client <log> <title> [extra args...]
    local log="$1" title="$2"
    shift 2
    env -u DISPLAY WAYLAND_DISPLAY="$SOCK" \
        "$NATIVE" --title "$title" --server-side-decorations --linger 40000 "$@" \
        > "$log" 2>&1 &
    CLIENT_PIDS+=("$!")
}

vi_single_click() { # vi_single_click <x> <y> <button>
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --move "$1" "$2" --sleep 80 \
        --button "$3" press --sleep 60 --button "$3" release --linger 200 \
        >/dev/null 2>&1 || true
    sleep 0.35
}

vi_double_click() { # vi_double_click <x> <y>
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --move "$1" "$2" --sleep 80 \
        --button 0x110 press --sleep 40 --button 0x110 release --sleep 60 \
        --button 0x110 press --sleep 40 --button 0x110 release --linger 200 \
        >/dev/null 2>&1 || true
    sleep 0.45
}

vi_drag() { # vi_drag <x1> <y1> <x2> <y2>
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --move "$1" "$2" --sleep 80 \
        --button 0x110 press --sleep 80 \
        --move "$3" "$4" --sleep 80 \
        --button 0x110 release --linger 250 \
        >/dev/null 2>&1 || true
    sleep 0.5
}

vi_menu_restore() { # vi_menu_restore <x> <y>
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --move "$1" "$2" --sleep 80 \
        --button 0x111 press --sleep 60 --button 0x111 release --linger 250 \
        >/dev/null 2>&1 || true
    sleep 0.35
    # The menu has no hovered row initially. Down selects Minimize, Down selects
    # Restore, Return activates it.
    env WAYLAND_DISPLAY="$SOCK" "$VI" --extent 1280 720 \
        --key 108 press --sleep 40 --key 108 release --sleep 80 \
        --key 108 press --sleep 40 --key 108 release --sleep 80 \
        --key 28 press --sleep 40 --key 28 release --linger 300 \
        >/dev/null 2>&1 || true
    sleep 0.45
}

# --- xdg-toplevel: click, menu, drag, double-click ---------------------------

echo "=== xdg titlebar semantics ==="
XDG_CASE="$R/xdg"
mkdir -p "$XDG_CASE"
cat > "$XDG_CASE/WindowServer.ini" <<'EOF'
[Placement]
Windows=UX1 Xdg Back:80,120,320,200; UX1 Xdg Front:108,128,584,358
EOF
if start_compositor "$XDG_CASE" "sde-titlebar-xdg-$$" 0; then
    LOG="$XDG_CASE/comp.log"
    start_wayland_client "$XDG_CASE/back.log" "UX1 Xdg Back"
    wait_log "$LOG" "toplevel mapped title='UX1 Xdg Back'" 80 || {
        echo "  FAIL: back window did not map"
        fail=1
    }
    sleep 0.8
    start_wayland_client "$XDG_CASE/front.log" "UX1 Xdg Front"
    wait_log "$LOG" "toplevel mapped title='UX1 Xdg Front'" 80 || {
        echo "  FAIL: front window did not map"
        fail=1
    }
    sleep 1.5

    # A double-click on the normal titlebar maximizes it and saves the window's
    # placed geometry (node 108,128, content 584x358).
    vi_double_click 250 138
    wait_log "$LOG" "maximized 'UX1 Xdg Front' at 0,0 size" 40 || true
    max_line="$(grep -F "maximized 'UX1 Xdg Front' at 0,0 size" "$LOG" | tail -1)"
    check "double-click maximizes the normal xdg window" \
        test -n "$max_line"
    check "the maximized xdg window saves its placed restore geometry (108,128 584x358)" \
        grep -qF "(restore 108,128 584x358)" <<<"$max_line"

    max_before="$(count_log "$LOG" "maximized 'UX1 Xdg Front'")"
    restore_before="$(count_log "$LOG" "restored 'UX1 Xdg Front'")"

    # Single click on a maximized titlebar must do nothing beyond keeping focus.
    vi_single_click 300 8 0x110
    sleep 0.3
    check "single click on maximized xdg titlebar does not restore it" \
        test "$(count_log "$LOG" "restored 'UX1 Xdg Front'")" -eq "$restore_before"
    check "single click on maximized xdg titlebar does not re-maximize it" \
        test "$(count_log "$LOG" "maximized 'UX1 Xdg Front'")" -eq "$max_before"

    # Right-click menu offers Restore and restores the saved geometry.
    vi_menu_restore 300 8
    check_log "$LOG" "window menu opened for wm_id=" "right-click opens the xdg window menu"
    check_log "$LOG" "restored 'UX1 Xdg Front' at 108,128 size 584x358" \
        "menu Restore returns the xdg window to its saved geometry"

    # Double-click on the restored titlebar maximizes; double-click on the
    # maximized titlebar restores the same saved geometry.
    vi_double_click 250 138
    check "double-click maximizes the restored xdg window" \
        test "$(count_log "$LOG" "maximized 'UX1 Xdg Front'")" -eq "$(( max_before + 1 ))"
    vi_double_click 300 8
    check "double-click on the maximized xdg titlebar restores it" \
        test "$(count_log "$LOG" "restored 'UX1 Xdg Front' at 108,128 size 584x358")" -ge 2

    # Maximize again, then drag: the first motion past the threshold restores
    # the window under the pointer with its saved size.
    vi_double_click 250 138
    check "double-click re-maximizes the xdg window before drag" \
        test "$(count_log "$LOG" "maximized 'UX1 Xdg Front'")" -eq "$(( max_before + 2 ))"
    vi_drag 300 8 500 120
    check_log "$LOG" "restored 'UX1 Xdg Front' for move at " \
        "dragging a maximized xdg window restores it for a move"
    move_line="$(grep -F "restored 'UX1 Xdg Front' for move at " "$LOG" | tail -1)"
    move_geom="$(sed -nE 's/.* for move at (-?[0-9]+),(-?[0-9]+) size ([0-9]+)x([0-9]+).*/\1 \2 \3 \4/p' <<<"$move_line")"
    read -r MX MY MW MH <<<"${move_geom:-0 0 0 0}"
    check "dragged xdg window keeps the saved restore size (${MW}x${MH})" \
        test "$MW:$MH" = "584:358"
    check "dragged xdg window is restored under the pointer, not at the top edge (y=$MY)" \
        test "$MY" -gt 50
    check "dragging the maximized xdg titlebar did not leave it maximized" \
        test "$(count_log "$LOG" "restored 'UX1 Xdg Front' for move at ")" -eq 1

    if grep -qaE "Assertion|SIGSEGV|Segmentation fault|VERIFICATION FAILED" "$LOG"; then
        echo "  FAIL: the compositor faulted in the xdg case"
        fail=1
    fi
    stop_compositor
fi

# --- X11 server-side frames --------------------------------------------------

echo "=== X11 titlebar semantics ==="
if [[ ! -x "$X11_CLIENT" ]]; then
    echo "  note: X11 test client unavailable; skipping X11 leg"
elif ! command -v Xwayland >/dev/null; then
    echo "  note: Xwayland unavailable; skipping X11 leg"
else
    X11_CASE="$R/x11"
    mkdir -p "$X11_CASE"
    if start_compositor "$X11_CASE" "sde-titlebar-x11-$$" 1; then
        LOG="$X11_CASE/comp.log"
        for _ in $(seq 1 50); do
            [[ -s "$X11_CASE/xwayland-display" ]] && break
            sleep 0.1
        done
        DISPLAY="$(cat "$X11_CASE/xwayland-display" 2>/dev/null || true)"
        if [[ -z "$DISPLAY" ]]; then
            echo "  FAIL: Xwayland DISPLAY was not written"
            fail=1
        else
            env -u WAYLAND_DISPLAY DISPLAY="$DISPLAY" "$X11_CLIENT" "UX1 X11 Back" 80 120 400 300 40000 \
                > "$X11_CASE/back.log" 2>&1 &
            CLIENT_PIDS+=("$!")
            wait_log "$LOG" "X11 window mapped 'UX1 X11 Back'" 150 || {
                echo "  FAIL: X11 back window did not map"
                fail=1
            }
            sleep 1.0
            env -u WAYLAND_DISPLAY DISPLAY="$DISPLAY" "$X11_CLIENT" "UX1 X11 Front" 108 128 584 358 40000 \
                > "$X11_CASE/front.log" 2>&1 &
            CLIENT_PIDS+=("$!")
            wait_log "$LOG" "X11 window mapped 'UX1 X11 Front'" 150 || {
                echo "  FAIL: X11 front window did not map"
                fail=1
            }
            sleep 1.0

            # Maximize the normal X11 window through its titlebar menu. This
            # also covers the X11 window-menu Maximize path and gives the
            # compositor a known restore geometry (108,128 584x358).
            vi_menu_restore 250 138
            wait_log "$LOG" "maximized X11 window 'UX1 X11 Front' at 0,0 size" 40 || true
            check_log "$LOG" "maximized X11 window 'UX1 X11 Front' at 0,0 size" \
                "right-click Maximize maximizes the X11 window"

            max_before="$(count_log "$LOG" "maximized X11 window 'UX1 X11 Front'")"
            restore_before="$(count_log "$LOG" "restored X11 window 'UX1 X11 Front'")"

            vi_single_click 300 8 0x110
            sleep 0.3
            check "single click on maximized X11 titlebar does not restore it" \
                test "$(count_log "$LOG" "restored X11 window 'UX1 X11 Front'")" -eq "$restore_before"
            check "single click on maximized X11 titlebar does not change maximize state" \
                test "$(count_log "$LOG" "maximized X11 window 'UX1 X11 Front'")" -eq "$max_before"

            menu_before="$(count_log "$LOG" "window menu opened for X11 wm_id=")"
            vi_menu_restore 300 8
            check "right-click opens the X11 window menu" \
                test "$(count_log "$LOG" "window menu opened for X11 wm_id=")" -gt "$menu_before"
            check_log "$LOG" "restored X11 window 'UX1 X11 Front' at 108,128 size 584x358" \
                "menu Restore returns the X11 window to its saved geometry"

            vi_double_click 250 138
            check "double-click maximizes the restored X11 window" \
                test "$(count_log "$LOG" "maximized X11 window 'UX1 X11 Front'")" -eq "$(( max_before + 1 ))"
            vi_double_click 300 8
            check "double-click on the maximized X11 titlebar restores it" \
                test "$(count_log "$LOG" "restored X11 window 'UX1 X11 Front' at 108,128 size 584x358")" -ge 2

            vi_double_click 250 138
            vi_drag 300 8 500 120
            check_log "$LOG" "restored X11 window 'UX1 X11 Front' for move at " \
                "dragging a maximized X11 window restores it for a move"
            move_line="$(grep -F "restored X11 window 'UX1 X11 Front' for move at " "$LOG" | tail -1)"
            move_geom="$(sed -nE 's/.* for move at (-?[0-9]+),(-?[0-9]+) size ([0-9]+)x([0-9]+).*/\1 \2 \3 \4/p' <<<"$move_line")"
            read -r MX MY MW MH <<<"${move_geom:-0 0 0 0}"
            check "dragged X11 window keeps the saved restore size (${MW}x${MH})" \
                test "$MW:$MH" = "584:358"
            check "dragged X11 window is restored under the pointer, not at the top edge (y=$MY)" \
                test "$MY" -gt 50

            if grep -qaE "Assertion|SIGSEGV|Segmentation fault|VERIFICATION FAILED" "$LOG"; then
                echo "  FAIL: the compositor faulted in the X11 case"
                fail=1
            fi
        fi
        stop_compositor
    fi
fi

if [[ "$fail" -ne 0 ]]; then
    echo "--- relevant compositor log lines ---"
    grep -aE "maximized|restored|window menu|X11 window mapped|toplevel mapped|deactivated" "$LOG" 2>/dev/null | tail -40 | sed 's/^/    /' || true
    echo "==> titlebar semantics test FAILED"
    exit 1
fi
echo "==> titlebar semantics test PASSED"
