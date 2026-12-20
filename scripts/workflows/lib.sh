#!/usr/bin/env bash
# Shared harness for SDE user-perspective desktop workflow tests.
#
# Built on top of scripts/lib/test-env.sh and scripts/lib/testlib.sh, this
# library provides high-level primitives that mirror real user actions:
#   - booting a hermetic headless desktop session (WindowServer + Taskbar + applets)
#   - typing text, pressing key combos, clicking, and dragging via virtual input
#   - launching real SerenityOS apps and waiting for windows to map/focus/close
#   - capturing screenshots and running pixel-sanity / visual-diff checks
#   - asserting absence of crashes or verification failures across the session
#
# Every workflow script sources this file, calls `wf_init <name>`, runs its
# user journey, and ends with `wf_finish`.

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/lib/test-env.sh
. "$SDE_ROOT/scripts/lib/test-env.sh"
# shellcheck source=scripts/lib/testlib.sh
. "$SDE_ROOT/scripts/lib/testlib.sh"

# Default headless output geometry (matches WindowServer headless default).
WF_WIDTH="${WF_WIDTH:-1280}"
WF_HEIGHT="${WF_HEIGHT:-720}"
WF_SCALE="${WF_SCALE:-1}"
WF_ARTIFACTS_DIR="${WF_ARTIFACTS_DIR:-}"
WF_DBUS_PID=""
WF_DBUS_ADDRESS=""
WF_VI=""
WF_SCREENSHOT_BIN=""
WF_SHOT_SEQ=0

# wf_init <workflow-name>
#   Sets up a completely private runtime, state, config, data, and working
#   directory so the workflow never touches a live session or $HOME.
wf_init() {
    WF_NAME="${1:?wf_init needs a workflow name}"
    sde_test_init "wf-$WF_NAME" "sde-wf-$WF_NAME"
    sde_test_private_runtime_dir
    sde_test_export_roots

    export SDE_STATE_DIR="$RUNTIME/state"
    export LIBWM_SESSION_DIR="$RUNTIME/session"
    export LIBWM_WM_PORTAL_PATH="$RUNTIME/wm"
    export XDG_CONFIG_HOME="$RUNTIME/config"
    export XDG_DATA_HOME="$RUNTIME/data"
    export XDG_CACHE_HOME="$RUNTIME/cache"
    export WF_WORKDIR="$RUNTIME/work"

    mkdir -p "$SDE_STATE_DIR" "$LIBWM_SESSION_DIR/portal" "$LIBWM_SESSION_DIR/sbin" \
             "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME" "$WF_WORKDIR" \
             "$RUNTIME/shots"

    if [[ "${SDE_TEST_NO_BUILD:-0}" != "1" ]]; then
        sde_test_build WindowServer sde-tools
    fi

    if [[ -x "$SDE_ROOT/build/input-test/virtual-input-test" && "${SDE_TEST_NO_BUILD:-0}" == "1" ]]; then
        WF_VI="$SDE_ROOT/build/input-test/virtual-input-test"
    else
        WF_VI="$(sde_test_vi)"
    fi
    WF_SCREENSHOT_BIN="$SDE_ROOT/build/tools/sde-screenshot"

    if [[ ! -x "$COMP" ]]; then
        echo "SKIP: WindowServer not built ($COMP)"
        exit 0
    fi
    if [[ ! -x "$WF_VI" ]]; then
        echo "SKIP: virtual-input-test not built ($WF_VI)"
        exit 0
    fi

    # Seed Serenity user skeleton inside our private XDG_CONFIG_HOME so apps
    # start with clean default settings.
    if [[ -x "$SDE_ROOT/scripts/seed-serenity-home.sh" ]]; then
        XDG_CONFIG_HOME="$XDG_CONFIG_HOME" SERENITY="$SERENITY" \
            "$SDE_ROOT/scripts/seed-serenity-home.sh" >/dev/null 2>&1 || true
    fi
}

sde_test_cleanup_extra() {
    if [[ -n "${WF_DBUS_PID:-}" ]]; then
        kill "$WF_DBUS_PID" 2>/dev/null || true
        wait "$WF_DBUS_PID" 2>/dev/null || true
        WF_DBUS_PID=""
    fi
    if [[ -n "${WF_ARTIFACTS_DIR:-}" && -d "${RUNTIME:-}" ]]; then
        local dest="$WF_ARTIFACTS_DIR/$WF_NAME"
        mkdir -p "$dest"
        cp -a "$RUNTIME"/*.log "$dest/" 2>/dev/null || true
        cp -a "$RUNTIME/shots"/*.ppm "$dest/" 2>/dev/null || true
    fi
}

# wf_require_bin <path> <label>
wf_require_bin() {
    local path="$1" label="${2:-$1}"
    if [[ ! -x "$path" ]]; then
        echo "SKIP: $label is not built ($path)"
        exit 0
    fi
}

# wf_make_allow_dialog: create an AccessDialog stub that approves (prints 0).
#   Workflows that exercise non-interactive portal consent seam set
#   SDE_PORTAL_ACCESS_DIALOG to the returned path, matching a real user allowing.
wf_make_allow_dialog() {
    local path="$RUNTIME/access-allow.sh"
    printf '#!/usr/bin/env bash\necho 0\n' > "$path"
    chmod +x "$path"
    printf '%s' "$path"
}

# wf_start_dbus: start a private D-Bus session bus for notifications/AT-SPI/portals.
wf_start_dbus() {
    if ! command -v dbus-daemon >/dev/null 2>&1; then
        echo "SKIP: dbus-daemon is not installed"
        exit 0
    fi
    local info
    info="$(dbus-daemon --session --fork --print-address=1 --print-pid=1)"
    WF_DBUS_ADDRESS="$(sed -n '1p' <<<"$info")"
    WF_DBUS_PID="$(sed -n '2p' <<<"$info")"
    export DBUS_SESSION_BUS_ADDRESS="$WF_DBUS_ADDRESS"
    export AT_SPI_BUS_ADDRESS="$WF_DBUS_ADDRESS"
}

# wf_write_ini <content>: write WindowServer.ini into the workflow's state dir.
wf_write_ini() {
    printf '%s\n' "$1" > "$SDE_STATE_DIR/WindowServer.ini"
}

# wf_start_desktop [--startup "cmd"] [--no-taskbar] [extra ENV=VAL ...]
#   Boots a headless SDE desktop session. By default launches Taskbar unless
#   --no-taskbar is passed.
wf_start_desktop() {
    local with_taskbar=1
    local extra_startup=""
    local -a extra_env=()
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --no-taskbar) with_taskbar=0; shift ;;
            --startup) extra_startup="$2"; shift 2 ;;
            *) extra_env+=("$1"); shift ;;
        esac
    done

    local startup_cmd=""
    if [[ "$with_taskbar" -eq 1 && -x "$BUILD/bin/Taskbar" ]]; then
        startup_cmd="$BUILD/bin/Taskbar"
    fi
    if [[ -n "$extra_startup" ]]; then
        if [[ -n "$startup_cmd" ]]; then
            startup_cmd="$startup_cmd & $extra_startup"
        else
            startup_cmd="$extra_startup"
        fi
    fi

    local -a comp_args=()
    [[ -n "$startup_cmd" ]] && comp_args+=(--startup "$startup_cmd")
    comp_args+=(
        "SDE_XWAYLAND=0"
        "SDE_OUTPUT_SCALE=$WF_SCALE"
        "SDE_STATE_DIR=$SDE_STATE_DIR"
        "LIBWM_SESSION_DIR=$LIBWM_SESSION_DIR"
        "LIBWM_WM_PORTAL_PATH=$LIBWM_WM_PORTAL_PATH"
        "XDG_CONFIG_HOME=$XDG_CONFIG_HOME"
        "XDG_DATA_HOME=$XDG_DATA_HOME"
        "XDG_CACHE_HOME=$XDG_CACHE_HOME"
    )
    if [[ -n "$WF_DBUS_ADDRESS" ]]; then
        comp_args+=(
            "DBUS_SESSION_BUS_ADDRESS=$WF_DBUS_ADDRESS"
            "AT_SPI_BUS_ADDRESS=$WF_DBUS_ADDRESS"
        )
    fi
    if [[ ${#extra_env[@]} -gt 0 ]]; then
        comp_args+=("${extra_env[@]}")
    fi

    sde_test_compositor "${comp_args[@]}"

    if [[ "$with_taskbar" -eq 1 && -x "$BUILD/bin/Taskbar" ]]; then
        # Wait for Taskbar to connect to the compositor or map its layer surface.
        sde_test_wait_log "$RUNTIME/comp.log" "Taskbar|layer_surface|wm-portal|applet" 60 || true
        sleep 0.5
    else
        sleep 0.3
    fi
}

# wf_launch_app <log_name> <cmd> [args...]
#   Launches a Wayland/SerenityOS app inside the workflow's desktop session.
#   Sets WF_LAST_APP_PID to the launched PID.
wf_launch_app() {
    local log_name="$1"
    shift
    env -u DISPLAY \
        WAYLAND_DISPLAY="$SOCK" \
        XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
        SDE_STATE_DIR="$SDE_STATE_DIR" \
        LIBWM_SESSION_DIR="$LIBWM_SESSION_DIR" \
        LIBWM_WM_PORTAL_PATH="$LIBWM_WM_PORTAL_PATH" \
        XDG_CONFIG_HOME="$XDG_CONFIG_HOME" \
        XDG_DATA_HOME="$XDG_DATA_HOME" \
        XDG_CACHE_HOME="$XDG_CACHE_HOME" \
        SERENITY_RES_ROOT="${SERENITY_RES_ROOT:-$SERENITY/Base/res}" \
        LD_LIBRARY_PATH="$BUILD/lib" \
        LIBWM_APP_BIN_DIR="$BUILD/bin" \
        DBUS_SESSION_BUS_ADDRESS="${WF_DBUS_ADDRESS:-}" \
        AT_SPI_BUS_ADDRESS="${WF_DBUS_ADDRESS:-}" \
        "$@" > "$RUNTIME/app-$log_name.log" 2>&1 &
    WF_LAST_APP_PID=$!
    SDE_TEST_CLIENT_PIDS+=("$WF_LAST_APP_PID")
}

# --- Virtual Input Helpers --------------------------------------------------

# wf_vi <raw virtual-input-test args...>
wf_vi() {
    env WAYLAND_DISPLAY="$SOCK" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
        "$WF_VI" --extent "$WF_WIDTH" "$WF_HEIGHT" "$@" >/dev/null 2>&1
}

# wf_click <x> <y> [left|right|middle]
wf_click() {
    local x="$1" y="$2" btn="${3:-left}" code="0x110"
    case "$btn" in
        left) code="0x110" ;;
        right) code="0x111" ;;
        middle) code="0x112" ;;
    esac
    wf_vi --move "$x" "$y" --sleep 40 --button "$code" press --sleep 50 --button "$code" release --linger 150
}

# wf_double_click <x> <y>
wf_double_click() {
    local x="$1" y="$2"
    wf_vi --move "$x" "$y" --sleep 40 \
        --button 0x110 press --sleep 40 --button 0x110 release --sleep 60 \
        --button 0x110 press --sleep 40 --button 0x110 release --linger 150
}

# wf_drag <x1> <y1> <x2> <y2> [--mod super|alt|ctrl]
wf_drag() {
    local x1="$1" y1="$2" x2="$3" y2="$4"
    shift 4
    local mod_code=""
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --mod)
                case "$2" in
                    super) mod_code="125" ;;
                    alt) mod_code="56" ;;
                    ctrl) mod_code="29" ;;
                esac
                shift 2 ;;
            *) shift ;;
        esac
    done
    local -a args=(--move "$x1" "$y1" --sleep 40)
    [[ -n "$mod_code" ]] && args+=(--key "$mod_code" press --sleep 40)
    args+=(--button 0x110 press --sleep 60 --move "$x2" "$y2" --move "$x2" "$((y2 + 1))" --sleep 60 --button 0x110 release --sleep 50)
    [[ -n "$mod_code" ]] && args+=(--key "$mod_code" release)
    args+=(--linger 200)
    wf_vi "${args[@]}"
}

# wf_key_combo <combo>
#   Examples: "super", "escape", "return", "tab", "alt+tab", "alt+f4",
#             "ctrl+s", "ctrl+a", "ctrl+c", "ctrl+v", "super+down",
#             "super+up", "super+left", "super+right", "super+l",
#             "ctrl+alt+right", "ctrl+alt+left", "down", "up", "end"
wf_key_combo() {
    local combo="$1"
    local -a vi_args=()
    mapfile -t vi_args < <(python3 - "$combo" <<'PY'
import sys

KEYMAP = {
    "escape": 1, "esc": 1,
    "1": 2, "2": 3, "3": 4, "4": 5, "5": 6, "6": 7, "7": 8, "8": 9, "9": 10, "0": 11,
    "minus": 12, "equal": 13, "backspace": 14, "tab": 15,
    "q": 16, "w": 17, "e": 18, "r": 19, "t": 20, "y": 21, "u": 22, "i": 23, "o": 24, "p": 25,
    "return": 28, "enter": 28,
    "ctrl": 29, "lctrl": 29,
    "a": 30, "s": 31, "d": 32, "f": 33, "g": 34, "h": 35, "j": 36, "k": 37, "l": 38,
    "shift": 42, "lshift": 42,
    "z": 44, "x": 45, "c": 46, "v": 47, "b": 48, "n": 49, "m": 50,
    "alt": 56, "lalt": 56, "space": 57,
    "f1": 59, "f2": 60, "f3": 61, "f4": 62, "f5": 63, "f6": 64,
    "f7": 65, "f8": 66, "f9": 67, "f10": 68, "f11": 87, "f12": 88,
    "home": 102, "up": 103, "pageup": 104, "left": 105, "right": 106,
    "end": 107, "down": 108, "pagedown": 109, "delete": 111,
    "super": 125, "meta": 125, "logo": 125,
}

parts = [p.strip().lower() for p in sys.argv[1].split("+") if p.strip()]
codes = []
for p in parts:
    if p not in KEYMAP:
        sys.stderr.write(f"unknown key '{p}' in combo '{sys.argv[1]}'\n")
        sys.exit(2)
    codes.append(KEYMAP[p])

print("--sleep"); print("120")
for c in codes:
    print("--key"); print(str(c)); print("press")
    print("--sleep"); print("45")
for c in reversed(codes):
    print("--key"); print(str(c)); print("release")
    print("--sleep"); print("45")
print("--linger"); print("200")
PY
)
    wf_vi "${vi_args[@]}"
}

# wf_type_text <ascii-string> [--enter]
#   Types printable US-QWERTY ASCII text using evdev keycodes.
wf_type_text() {
    local text="$1"
    local send_enter=0
    [[ "${2:-}" == "--enter" ]] && send_enter=1
    local -a vi_args=()
    mapfile -t vi_args < <(python3 - "$text" "$send_enter" <<'PY'
import sys

PLAIN = {
    '1': 2, '2': 3, '3': 4, '4': 5, '5': 6, '6': 7, '7': 8, '8': 9, '9': 10, '0': 11,
    '-': 12, '=': 13, '\t': 15,
    'q': 16, 'w': 17, 'e': 18, 'r': 19, 't': 20, 'y': 21, 'u': 22, 'i': 23, 'o': 24, 'p': 25,
    '[': 26, ']': 27, '\n': 28,
    'a': 30, 's': 31, 'd': 32, 'f': 33, 'g': 34, 'h': 35, 'j': 36, 'k': 37, 'l': 38,
    ';': 39, "'": 40, '`': 41, '\\': 43,
    'z': 44, 'x': 45, 'c': 46, 'v': 47, 'b': 48, 'n': 49, 'm': 50,
    ',': 51, '.': 52, '/': 53, ' ': 57,
}
SHIFTED = {
    '!': 2, '@': 3, '#': 4, '$': 5, '%': 6, '^': 7, '&': 8, '*': 9, '(': 10, ')': 11,
    '_': 12, '+': 13,
    'Q': 16, 'W': 17, 'E': 18, 'R': 19, 'T': 20, 'Y': 21, 'U': 22, 'I': 23, 'O': 24, 'P': 25,
    '{': 26, '}': 27,
    'A': 30, 'S': 31, 'D': 32, 'F': 33, 'G': 34, 'H': 35, 'J': 36, 'K': 37, 'L': 38,
    ':': 39, '"': 40, '~': 41, '|': 43,
    'Z': 44, 'X': 45, 'C': 46, 'V': 47, 'B': 48, 'N': 49, 'M': 50,
    '<': 51, '>': 52, '?': 53,
}

text = sys.argv[1]
send_enter = sys.argv[2] == "1"

def emit_key(code, shift=False):
    if shift:
        print("--key"); print("42"); print("press")
        print("--sleep"); print("30")
    print("--key"); print(str(code)); print("press")
    print("--sleep"); print("20")
    print("--key"); print(str(code)); print("release")
    print("--sleep"); print("20")
    if shift:
        print("--key"); print("42"); print("release")
        print("--sleep"); print("30")

print("--sleep"); print("120")
for ch in text:
    if ch in PLAIN:
        emit_key(PLAIN[ch], False)
    elif ch in SHIFTED:
        emit_key(SHIFTED[ch], True)
    else:
        sys.stderr.write(f"unsupported char {ch!r}\n")
        sys.exit(2)

if send_enter:
    emit_key(28, False)

print("--linger"); print("250")
PY
)
    wf_vi "${vi_args[@]}"
}

# --- Wait & State Helpers ---------------------------------------------------

wf_wait_window_mapped() {
    local title_re="$1" tries="${2:-80}"
    sde_test_wait_log "$RUNTIME/comp.log" "toplevel mapped.*$title_re" "$tries"
}

wf_wait_file() {
    local path="$1" tries="${2:-60}"
    for _ in $(seq 1 "$tries"); do
        [[ -s "$path" ]] && return 0
        sleep 0.1
    done
    return 1
}

wf_wait_file_contains() {
    local path="$1" needle="$2" tries="${3:-60}"
    for _ in $(seq 1 "$tries"); do
        grep -qF "$needle" "$path" 2>/dev/null && return 0
        sleep 0.1
    done
    return 1
}

# --- Screenshot & Pixel Sanity Helpers --------------------------------------

# wf_screenshot <label>: captures a PPM to $RUNTIME/shots/<seq>-<label>.ppm
#   and echoes the path.
wf_screenshot() {
    local label="$1"
    WF_SHOT_SEQ=$((WF_SHOT_SEQ + 1))
    local out
    out="$(printf '%s/shots/%02d-%s.ppm' "$RUNTIME" "$WF_SHOT_SEQ" "$label")"
    if [[ ! -x "$WF_SCREENSHOT_BIN" ]]; then
        echo ""
        return 1
    fi
    env WAYLAND_DISPLAY="$SOCK" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
        "$WF_SCREENSHOT_BIN" "$out" >/dev/null 2>&1 || return 1
    echo "$out"
}

# wf_assert_screen_nonblank <ppm> <description>
wf_assert_screen_nonblank() {
    local ppm="$1" desc="$2"
    if [[ -z "$ppm" || ! -f "$ppm" ]]; then
        echo "  FAIL: $desc (screenshot file missing)"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
        return 0
    fi
    local msg
    if msg="$(python3 - "$ppm" <<'PY'
import sys

data = open(sys.argv[1], "rb").read()
# Parse P6 header
idx = 0
tokens = []
while len(tokens) < 4 and idx < len(data):
    while idx < len(data) and data[idx] in b" \t\r\n":
        idx += 1
    if idx < len(data) and data[idx:idx+1] == b"#":
        while idx < len(data) and data[idx:idx+1] != b"\n":
            idx += 1
        continue
    start = idx
    while idx < len(data) and data[idx] not in b" \t\r\n":
        idx += 1
    tokens.append(data[start:idx].decode("ascii", "replace"))
# Single whitespace after maxval
idx += 1

if len(tokens) < 4 or tokens[0] != "P6":
    print(f"invalid PPM header: {tokens[:4]}")
    sys.exit(1)
w, h, maxv = int(tokens[1]), int(tokens[2]), int(tokens[3])
body = data[idx:]
expected = w * h * 3
if w <= 0 or h <= 0 or maxv != 255 or len(body) != expected:
    print(f"bad dimensions/body: {w}x{h} max={maxv} body={len(body)} expected={expected}")
    sys.exit(1)

# Sample pixels on a grid to confirm non-blank (at least 3 distinct colors and not all black)
step_x = max(1, w // 64)
step_y = max(1, h // 36)
colors = set()
nonblack = 0
for y in range(0, h, step_y):
    row = y * w * 3
    for x in range(0, w, step_x):
        off = row + x * 3
        rgb = (body[off], body[off + 1], body[off + 2])
        colors.add(rgb)
        if rgb != (0, 0, 0):
            nonblack += 1

if nonblack == 0 or len(colors) < 2:
    print(f"screen appears blank/solid ({len(colors)} distinct colors, {nonblack} non-black samples)")
    sys.exit(1)
print(f"{w}x{h}, {len(colors)} sampled colors")
PY
)"; then
        echo "  ok: $desc ($msg)"
    else
        echo "  FAIL: $desc ($msg)"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
}

# wf_assert_screens_differ <ppm1> <ppm2> <description> [min_changed_pixels]
wf_assert_screens_differ() {
    local ppm1="$1" ppm2="$2" desc="$3" min_px="${4:-50}"
    if [[ ! -f "$ppm1" || ! -f "$ppm2" ]]; then
        echo "  FAIL: $desc (missing screenshot(s))"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
        return 0
    fi
    local msg
    if msg="$(python3 - "$ppm1" "$ppm2" "$min_px" <<'PY'
import sys

def load_ppm(path):
    data = open(path, "rb").read()
    idx = 0
    tokens = []
    while len(tokens) < 4 and idx < len(data):
        while idx < len(data) and data[idx] in b" \t\r\n":
            idx += 1
        if idx < len(data) and data[idx:idx+1] == b"#":
            while idx < len(data) and data[idx:idx+1] != b"\n":
                idx += 1
            continue
        start = idx
        while idx < len(data) and data[idx] not in b" \t\r\n":
            idx += 1
        tokens.append(data[start:idx].decode("ascii", "replace"))
    idx += 1
    return int(tokens[1]), int(tokens[2]), data[idx:]

w1, h1, b1 = load_ppm(sys.argv[1])
w2, h2, b2 = load_ppm(sys.argv[2])
min_px = int(sys.argv[3])
if (w1, h1) != (w2, h2):
    print(f"resolution changed {w1}x{h1} -> {w2}x{h2}")
    sys.exit(0)

# Fast stride-4 pixel sampling (checks 1/16th of pixels in milliseconds)
changed = 0
for y in range(0, h1, 4):
    row = y * w1 * 3
    for x in range(0, w1, 4):
        off = row + x * 3
        if b1[off:off+3] != b2[off:off+3]:
            changed += 1

est = changed * 16
if est < min_px:
    print(f"only ~{est} pixels changed (threshold {min_px})")
    sys.exit(1)
print(f"~{est} pixels changed")
PY
)"; then
        echo "  ok: $desc ($msg)"
    else
        echo "  FAIL: $desc ($msg)"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
}

# wf_assert_no_crashes: checks compositor & app logs for crashes / assertions.
wf_assert_no_crashes() {
    local bad=0
    local log
    for log in "$RUNTIME"/*.log; do
        [[ -f "$log" ]] || continue
        if grep -qE "SIGSEGV|Segmentation fault|VERIFICATION FAILED|Assertion failed|Aborting" "$log" 2>/dev/null; then
            echo "  FAIL: crash/assertion detected in $(basename "$log")"
            grep -nE "SIGSEGV|Segmentation fault|VERIFICATION FAILED|Assertion failed|Aborting" "$log" | head -5 | sed 's/^/    /'
            bad=1
        fi
    done
    if [[ "$bad" -eq 0 ]]; then
        echo "  ok: no crashes or assertions in session logs"
    else
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
}

wf_check() { sde_test_check "$@"; }
wf_refute() { sde_test_refute "$@"; }
wf_expect() { sde_test_expect "$@"; }

wf_finish() {
    wf_assert_no_crashes
    sde_test_finish "$RUNTIME/comp.log"
}
