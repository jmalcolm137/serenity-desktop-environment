#!/usr/bin/env bash
# SDE session supervisor (R4.2, docs/11-r4-implementation-plan.md).
#
# Starts the compositor, launches the shell and the user's XDG Autostart entries,
# and restarts the compositor if it faults (so one crash does not end the
# session). The shell is relaunched by the compositor's own `-s` startup command
# on restart; the compositor reconnects its Wayland clients.
#
# Interoperable by construction (P8/P9): it uses only the XDG Autostart spec and
# the compositor's CLI, and power actions go through logind (`sde-power.sh`).
#
# Environment seams (for embedding and tests):
#   SDE_SESSION_COMPOSITOR   command to run as the compositor (default below)
#   SDE_SESSION_SHELL        shell startup command (only used for the default)
#   SDE_SESSION_APP_BIN_DIR  session app directory, where the apps and the SDE
#                            services are resolved from (default: a per-seat dir
#                            under XDG_RUNTIME_DIR). See the LIBWM_APP_BIN_DIR block.
#   SDE_SESSION_AUTOSTART_DIR  autostart dir (default $XDG_CONFIG_HOME/autostart)
#   SDE_SESSION_MAX_RESTARTS   restart budget on non-zero exit (default 3)
#   SDE_SESSION_RESTART_DELAY  seconds between restarts (default 1)
#   SDE_SESSION_AUTOSTART     0 to skip autostart (default 1)
#   SDE_SESSION_RESTORE       0 to skip restoring the previous session's apps (default 1)
#   SDE_SESSION_RESTORE_FILE  the compositor-written list of running apps (default below)
#   SDE_SESSION_WATCHDOG_SECONDS  heartbeat staleness before the first grace (default 10; 0 disables)
#   SDE_SESSION_WATCHDOG_GRACE_SECONDS  seconds to wait for a stalled heartbeat to recover (default 10)
#   SDE_SESSION_WATCHDOG_PRESSURE_GRACE_SECONDS  extra seconds to wait while memory or CPU pressure is severe (default 30)
#   SDE_SESSION_PRESSURE_FILE     memory-pressure source (default /proc/pressure/memory)
#   SDE_SESSION_CPU_PRESSURE_FILE CPU-pressure source (default /proc/pressure/cpu)
#   SDE_SESSION_PRESSURE_PERCENT  memory PSI avg10 threshold (default 50)
#   SDE_SESSION_CPU_PRESSURE_PERCENT  CPU PSI avg10 threshold (default 40)
#   SDE_SESSION_MEMINFO_FILE      memory-availability source (default /proc/meminfo)
#   SDE_SESSION_HEARTBEAT_FILE    liveness file the compositor writes (default below)
#   SDE_SESSION_COMPOSITOR_SAFE   compositor command for safe mode (minimal session)
#   SDE_SESSION_SAFE_MODE         1 to start in safe mode (default 0)
#   SDE_SESSION_SLEEP_BIN         suspend/resume listener (default scripts/sde-sleep.sh)
#   SDE_SUSPEND_LOCK_ON / SDE_SUSPEND_HOOK / SDE_RESUME_HOOK  suspend/resume hooks
#   SDE_SESSION_CONF             policy file (default $XDG_CONFIG_HOME/sde/session.conf)
#
# The user-facing policy above (idle/lock, restart budget, watchdog, safe mode,
# autostart) can also live in session.conf (KEY=value); the environment overrides
# the file, which overrides the built-in default.
#
# Seat (R4.3/R6 multi-seat): XDG_SEAT/XDG_VTNR come from the display manager,
# logind or the active VT (scripts/sde-seat.sh). The runtime names are namespaced
# per seat -- SDE_SESSION_DISPLAY (Wayland socket) and LIBWM_WM_PORTAL_PATH (the
# WindowManagerServer socket), plus the pid file and the /bin shadow dir; seat0
# keeps the bare names.
set -u

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LIBGUI_WAYLAND_ROOT="${LIBGUI_WAYLAND_ROOT:-$SDE_ROOT/../libgui-wayland}"
BUILD="${BUILD:-$LIBGUI_WAYLAND_ROOT/build/lagom}"

FALLBACK_RUNTIME=""
FALLBACK_STATE=""
if [[ -z "${XDG_RUNTIME_DIR:-}" ]]; then
    FALLBACK_RUNTIME="$(mktemp -d "${TMPDIR:-/tmp}/sde-runtime.XXXXXX")" || {
        echo "SDE session: cannot create a private runtime directory" >&2
        exit 1
    }
    chmod 0700 "$FALLBACK_RUNTIME"
    XDG_RUNTIME_DIR="$FALLBACK_RUNTIME"
    export XDG_RUNTIME_DIR
fi
if [[ -z "${SDE_STATE_DIR:-}" && -z "${XDG_CONFIG_HOME:-}" && -z "${HOME:-}" ]]; then
    FALLBACK_STATE="$(mktemp -d "${TMPDIR:-/tmp}/sde-state.XXXXXX")" || {
        echo "SDE session: cannot create a private state directory" >&2
        exit 1
    }
    chmod 0700 "$FALLBACK_STATE"
    SDE_STATE_DIR="$FALLBACK_STATE"
    export SDE_STATE_DIR
fi
cleanup_session_runtime() {
    [[ -n "$FALLBACK_RUNTIME" ]] && rm -rf "$FALLBACK_RUNTIME"
    [[ -n "$FALLBACK_STATE" ]] && rm -rf "$FALLBACK_STATE"
    return 0
}

# Default the session IPC directory to the user's private runtime directory
# when the caller (e.g. the installed sde-session launcher) did not export it.
if [[ -z "${LIBWM_SESSION_DIR:-}" && -n "${XDG_RUNTIME_DIR:-}" ]]; then
    LIBWM_SESSION_DIR="$XDG_RUNTIME_DIR/sde-session"
fi
if [[ -n "${LIBWM_SESSION_DIR:-}" ]]; then
    if [[ -L "$LIBWM_SESSION_DIR" ]] || { [[ -e "$LIBWM_SESSION_DIR" ]] && [[ ! -d "$LIBWM_SESSION_DIR" ]]; }; then
        echo "SDE session: error: LIBWM_SESSION_DIR '$LIBWM_SESSION_DIR' is not a private directory" >&2
        exit 1
    fi
    mkdir -p "$LIBWM_SESSION_DIR"
    chmod 0700 "$LIBWM_SESSION_DIR"
    export LIBWM_SESSION_DIR
fi

# Session policy (R6): $XDG_CONFIG_HOME/sde/session.conf (KEY=value lines), the
# session sibling of WindowServer.ini (same state directory; see
# docs/14-r4.4-config.md §1). Precedence is environment > file > built-in default,
# so tests and embedding can force a value without touching the file.
session_state_dir() {
    if [ -n "${SDE_STATE_DIR:-}" ]; then printf '%s' "$SDE_STATE_DIR"
    elif [ -n "${XDG_CONFIG_HOME:-}" ]; then printf '%s/sde' "$XDG_CONFIG_HOME"
    elif [ -n "${HOME:-}" ]; then printf '%s/.config/sde' "$HOME"
    else printf '%s' "$XDG_RUNTIME_DIR/sde-state"
    fi
}

# XDG data: generate .desktop entries for the Serenity apps so the Taskbar's XDG
# menu (WindowServer.ini [Taskbar] XDGMenu) and host application menus can see
# them. The generated tree is prepended to XDG_DATA_DIRS. SDE_MENU_DIR is the
# SDE's own fallback menu file, used when the host has no applications.menu.
SDE_XDG_DATA="$(session_state_dir)/xdg-data"
if [[ "${SDE_XDG_DATA_UPDATE:-1}" == "1" ]]; then
    # Use the same `serenity-` desktop-id prefix as /usr/share/applications so
    # the XDG menu deduplicates them instead of showing every Serenity app twice,
    # and clear any stale unprefixed .desktop files from older sessions.
    rm -rf "$SDE_XDG_DATA/applications"
    "${SDE_ROOT}/scripts/generate-desktop-entries.sh" --id-prefix serenity- --output "$SDE_XDG_DATA" >/dev/null 2>&1 || true
fi
# Preserve the XDG Base Directory default (/usr/local/share:/usr/share) when
# XDG_DATA_DIRS is unset: setting a non-empty value without it hides all host
# /usr/share/applications entries from the Taskbar XDG menu and portals.
_base_xdg_data_dirs="${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
if [[ -n "${HOME:-}" ]]; then
    for _flatpak_dir in "$HOME/.local/share/flatpak/exports/share" "/var/lib/flatpak/exports/share"; do
        if [[ -d "$_flatpak_dir" && ":$_base_xdg_data_dirs:" != *":$_flatpak_dir:"* ]]; then
            _base_xdg_data_dirs="$_base_xdg_data_dirs:$_flatpak_dir"
        fi
    done
fi
export XDG_DATA_DIRS="$SDE_XDG_DATA:$_base_xdg_data_dirs"
export SDE_MENU_DIR="${SDE_MENU_DIR:-$SDE_ROOT/Base/xdg/menus}"

# Assign a session variable from the file only when the environment did not set it.
apply_session_setting() {
    local var="$1" value="$2"
    if eval "[ -n \"\${$var+x}\" ]"; then
        return 0
    fi
    printf -v "$var" '%s' "$value"
}
SESSION_CONF="${SDE_SESSION_CONF:-$(session_state_dir)/session.conf}"
if [ -r "$SESSION_CONF" ]; then
    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in ''|'#'*) continue ;; esac
        case "$line" in *=*) ;; *) continue ;; esac
        key="$(printf '%s' "${line%%=*}" | tr -d '[:blank:]')"
        value="$(printf '%s' "${line#*=}" | sed -E 's/^[[:blank:]]+//; s/[[:blank:]]+$//')"
        case "$key" in
            idle_seconds) apply_session_setting SDE_SESSION_IDLE_SECONDS "$value" ;;
            idle_dpms_seconds) apply_session_setting SDE_SESSION_IDLE_DPMS_SECONDS "$value" ;;
            lock_command) apply_session_setting SDE_LOCK_CMD "$value" ;;
            max_restarts) apply_session_setting SDE_SESSION_MAX_RESTARTS "$value" ;;
            restart_delay) apply_session_setting SDE_SESSION_RESTART_DELAY "$value" ;;
            watchdog_seconds) apply_session_setting SDE_SESSION_WATCHDOG_SECONDS "$value" ;;
            watchdog_grace_seconds) apply_session_setting SDE_SESSION_WATCHDOG_GRACE_SECONDS "$value" ;;
            watchdog_pressure_grace_seconds) apply_session_setting SDE_SESSION_WATCHDOG_PRESSURE_GRACE_SECONDS "$value" ;;
            safe_mode) apply_session_setting SDE_SESSION_SAFE_MODE "$value" ;;
            autostart) apply_session_setting SDE_SESSION_AUTOSTART "$value" ;;
            restore) apply_session_setting SDE_SESSION_RESTORE "$value" ;;
            autostart_dir) apply_session_setting SDE_SESSION_AUTOSTART_DIR "$value" ;;
            lock_on_suspend) apply_session_setting SDE_SUSPEND_LOCK_ON "$value" ;;
            suspend_hook) apply_session_setting SDE_SUSPEND_HOOK "$value" ;;
            resume_hook) apply_session_setting SDE_RESUME_HOOK "$value" ;;
            *) echo "SDE session: $SESSION_CONF: ignoring unknown key '$key'" >&2 ;;
        esac
    done < "$SESSION_CONF"
    echo "SDE session: loaded session policy from $SESSION_CONF"
fi

# R4.3/R6 multi-seat: seat identity (see scripts/sde-seat.sh). Apps and portals
# use XDG_SEAT/XDG_VTNR; the runtime namespaces below are per seat so two seats
# for one user do not collide.
# shellcheck source=scripts/sde-seat.sh
. "$SDE_ROOT/scripts/sde-seat.sh"
sde_detect_seat
SEAT_SUFFIX="$(sde_seat_suffix)"
echo "SDE session: seat '$XDG_SEAT'${XDG_VTNR:+ vt$XDG_VTNR}"

# The compositor's Wayland socket is per seat (seat0 keeps the bare name).
SESSION_DISPLAY="${SDE_SESSION_DISPLAY:-sde$SEAT_SUFFIX}"
# Export the effective session display (apps/services inherit it; the compositor
# also sets WAYLAND_DISPLAY to it for its children).
export SDE_SESSION_DISPLAY="$SESSION_DISPLAY"
# Multi-seat: the WindowManagerServer socket is global in SerenityOS, so a
# non-default seat gets its own path. Both the compositor and the port's clients
# honour LIBWM_WM_PORTAL_PATH; seat0 keeps the compositor's runtime default.
if [ -z "${LIBWM_WM_PORTAL_PATH:-}" ] && [ -n "$SEAT_SUFFIX" ]; then
    LIBWM_WM_PORTAL_PATH="$(sde_wm_portal_path)"
fi
if [ -n "${LIBWM_WM_PORTAL_PATH:-}" ]; then
    export LIBWM_WM_PORTAL_PATH
fi

SDE_SESSION_SHELL="${SDE_SESSION_SHELL:-$SDE_ROOT/scripts/sde-shell.sh $BUILD/bin/Taskbar $BUILD/bin/Terminal & $BUILD/bin/FileManager -d}"
COMPOSITOR="${SDE_SESSION_COMPOSITOR:-$SDE_ROOT/build/WindowServer/WindowServer -n $SESSION_DISPLAY -s \"$SDE_SESSION_SHELL\"}"
if [[ -n "${SDE_SESSION_AUTOSTART_DIR:-}" ]]; then
    AUTOSTART_DIR="$SDE_SESSION_AUTOSTART_DIR"
elif [[ -n "${XDG_CONFIG_HOME:-}" ]]; then
    AUTOSTART_DIR="$XDG_CONFIG_HOME/autostart"
elif [[ -n "${HOME:-}" ]]; then
    AUTOSTART_DIR="$HOME/.config/autostart"
else
    AUTOSTART_DIR="$(session_state_dir)/autostart"
fi
MAX_RESTARTS="${SDE_SESSION_MAX_RESTARTS:-3}"
RESTART_DELAY="${SDE_SESSION_RESTART_DELAY:-1}"
RUN_AUTOSTART="${SDE_SESSION_AUTOSTART:-1}"
# Full session restore (R4.2): the compositor records the applications that have a
# mapped window (one app id per line); after a compositor (re)start we relaunch
# them, and the apps that opted into xdg-session-management-v1 restore their
# toplevels' geometry. Apps the session's own startup command already launches are
# skipped so they are not duplicated.
RUN_RESTORE="${SDE_SESSION_RESTORE:-1}"
RESTORE_FILE="${SDE_SESSION_RESTORE_FILE:-$(session_state_dir)/session-apps}"
SHELL_APPS=""
if [ -n "${SDE_SESSION_STARTUP_APPS:-}" ]; then
    # The launcher knows which apps its startup command runs unconditionally. This
    # matters for the shell wrapper: `sde-shell.sh Taskbar Terminal` only runs
    # Terminal if the Taskbar fails, so a Terminal that was open must still be
    # restored.
    SHELL_APPS=" $SDE_SESSION_STARTUP_APPS "
else
    for _word in ${SDE_SESSION_SHELL:-}; do
        _base="$(basename "$_word" 2>/dev/null || true)"
        case "$_base" in ""|"&"|"-"*) continue ;; esac
        SHELL_APPS="$SHELL_APPS $_base"
    done
fi

# R6/N4 hardening. The watchdog restarts a *wedged* compositor (one whose event
# loop is blocked) by watching a liveness heartbeat file the compositor writes;
# safe mode is a minimal session used when the compositor keeps failing, so a bad
# applet/autostart entry cannot wedge the login loop.
WATCHDOG_SECONDS="${SDE_SESSION_WATCHDOG_SECONDS:-10}"
# A heartbeat that stops is not proof of a wedge: a scheduler or I/O stall can
# delay the beat for seconds while the compositor is otherwise healthy. Wait out a
# grace period first, and while the system is under severe memory or CPU pressure
# wait a bounded extra period — restarting into a memory storm (or during a build
# that is starving the compositor) loses the session's client data and makes the
# pressure worse.
WATCHDOG_GRACE_SECONDS="${SDE_SESSION_WATCHDOG_GRACE_SECONDS:-10}"
WATCHDOG_PRESSURE_GRACE_SECONDS="${SDE_SESSION_WATCHDOG_PRESSURE_GRACE_SECONDS:-30}"
PRESSURE_FILE="${SDE_SESSION_PRESSURE_FILE:-/proc/pressure/memory}"
CPU_PRESSURE_FILE="${SDE_SESSION_CPU_PRESSURE_FILE:-/proc/pressure/cpu}"
MEMINFO_FILE="${SDE_SESSION_MEMINFO_FILE:-/proc/meminfo}"
# Severe = PSI some avg10 at/above this percentage (memory or CPU), or available
# memory below this percentage of total. Both are deliberately conservative: they
# only postpone a restart, never cancel one outright. CPU pressure gets a lower
# threshold: a compositor needs scheduling latency, not just free memory, and a
# build can starve the heartbeat while memory pressure still reads zero.
PRESSURE_PERCENT="${SDE_SESSION_PRESSURE_PERCENT:-50}"
CPU_PRESSURE_PERCENT="${SDE_SESSION_CPU_PRESSURE_PERCENT:-40}"
AVAILABLE_PERCENT=5
SAFE_MODE="${SDE_SESSION_SAFE_MODE:-0}"
SAFE_COMPOSITOR="${SDE_SESSION_COMPOSITOR_SAFE:-}"
# Per session, not per machine. The whole session inherits this path, so a global
# name lets any process started inside a session — a test, another seat's
# compositor — stall or delete the file this supervisor watches, and it would then
# restart a compositor that was never wedged. That happened: three runs of the
# test suite restarted the session they were running in
# (serenity-desktop-environment: docs/26-ci.md §6.3).
HEARTBEAT_FILE="${SDE_SESSION_HEARTBEAT_FILE:-$XDG_RUNTIME_DIR/sde-heartbeat-$SESSION_DISPLAY}"
# The compositor (and its clients) inherit this and touch the file each second.
export SDE_HEARTBEAT_FILE="$HEARTBEAT_FILE"
# Left by the watchdog when it stops the compositor. The compositor shuts down
# cleanly on SIGTERM and exits 0, which on its own means "the user quit"; this
# marks the exit as the watchdog's, so the main loop restarts it instead.
WATCHDOG_MARK="$XDG_RUNTIME_DIR/sde-watchdog-$SESSION_DISPLAY.$$"

# Idle-to-lock policy (R4.1/R4.2): if SDE_SESSION_IDLE_SECONDS > 0, run the
# portable sde-idle daemon to lock after that many idle seconds. sde-idle is a
# plain ext-idle-notify-v1 client, so this works under any compositor.
IDLE_SECONDS="${SDE_SESSION_IDLE_SECONDS:-0}"
IDLE_BIN="${SDE_SESSION_IDLE_BIN:-$SDE_ROOT/build/tools/sde-idle}"
# Prefer the SDE's native locker when it is built; SDE_LOCK_CMD still wins, and
# swaylock remains the fallback for a tree without it. Exported so the compositor's
# Super+L and the Taskbar's system menu use the same locker as idle-to-lock.
LOCK_BIN="${SDE_LOCK_BIN:-$SDE_ROOT/build/tools/sde-lock}"
if [ -n "${SDE_LOCK_CMD:-}" ]; then
    LOCK_CMD="$SDE_LOCK_CMD"
elif [ -x "$LOCK_BIN" ]; then
    LOCK_CMD="$LOCK_BIN"
else
    LOCK_CMD=swaylock
fi
export SDE_LOCK_CMD="$LOCK_CMD"
DPMS_BIN="${SDE_SESSION_DPMS_BIN:-$SDE_ROOT/build/tools/sde-dpms}"
DPMS_SECONDS="${SDE_SESSION_IDLE_DPMS_SECONDS:-0}"
IDLE_PID=""

# R4.3/R6 suspend/resume: start a portable logind PrepareForSleep listener (locks
# on suspend, re-applies state on resume); a no-op without logind/D-Bus.
SLEEP_BIN="${SDE_SESSION_SLEEP_BIN:-$SDE_ROOT/scripts/sde-sleep.sh}"
SLEEP_PID=""

# Session environment (R4.3, docs/12). Set the standard variables so apps and
# portals can find the session; the supervisor owns ordering (no systemd target).
# (SESSION_DISPLAY is set above, from the seat.)
# Force the session identity: even when nested inside another desktop, the
# session IS SDE (the host's XDG_CURRENT_DESKTOP/DESKTOP_SESSION must not leak).
export XDG_SESSION_TYPE="wayland"
export XDG_SESSION_CLASS="user"
export XDG_CURRENT_DESKTOP="SDE"
export XDG_SESSION_DESKTOP="SDE"
export DESKTOP_SESSION="sde"
# The display the *compositor* connects to: empty means "go native" (DRM+libinput
# via wlr_backend_autocreate); a host socket (e.g. wayland-0) means "nest". Capture
# it BEFORE pointing the rest of the session at our own socket, or the compositor
# inherits WAYLAND_DISPLAY=sde and wrongly selects the nested Wayland backend
# (R4.3 regression: "Could not connect to remote display").
COMPOSITOR_DISPLAY="${WAYLAND_DISPLAY:-}"
# Everything the session starts (apps, services, autostart, idle daemon) talks to
# the compositor's own socket, not the host's.
export WAYLAND_DISPLAY="$SESSION_DISPLAY"

# A pid file so the power helper's portable logout fallback can stop us even
# without logind.
export SDE_SESSION_PID_FILE="${SDE_SESSION_PID_FILE:-$XDG_RUNTIME_DIR/sde-session$SEAT_SUFFIX.pid}"
echo $$ > "$SDE_SESSION_PID_FILE"
SYSTEMD_SESSION_STARTED=0
stop_systemd_session() {
    [ "$SYSTEMD_SESSION_STARTED" = "1" ] || return 0
    command -v systemctl >/dev/null 2>&1 || return 0
    systemctl --user stop sde-session.target >/dev/null 2>&1 || true
}
trap 'stop_systemd_session; rm -f "$SDE_SESSION_PID_FILE"; cleanup_session_runtime' EXIT

# Best-effort: publish the session environment to the D-Bus activation
# environment (and systemd --user when present) so activated services (portals,
# user units) see a Wayland session. Failure is ignored when systemd or the
# helper is absent.
push_dbus_activation_env() {
    local vars="XDG_SESSION_TYPE XDG_SESSION_CLASS XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP DESKTOP_SESSION WAYLAND_DISPLAY XDG_SEAT XDG_DATA_DIRS"
    [ -n "${XDG_VTNR:-}" ] && vars="$vars XDG_VTNR"
    [ -n "${XDG_SESSION_ID:-}" ] && vars="$vars XDG_SESSION_ID"
    # D-Bus-activated SDE services (the notification daemon) must find the
    # session's service binaries and private portal directory.
    [ -n "${LIBWM_APP_BIN_DIR:-}" ] && vars="$vars LIBWM_APP_BIN_DIR"
    [ -n "${LIBWM_SESSION_DIR:-}" ] && vars="$vars LIBWM_SESSION_DIR"

    if [ -n "${SDE_DBUS_ENV_CMD:-}" ] || command -v dbus-update-activation-environment >/dev/null 2>&1; then
        local cmd="${SDE_DBUS_ENV_CMD:-dbus-update-activation-environment}"
        # shellcheck disable=SC2086
        WAYLAND_DISPLAY="$SESSION_DISPLAY" "$cmd" $vars >/dev/null 2>&1 || true
    fi

    if [ "${SDE_SYSTEMD_USER:-1}" = "1" ] && command -v systemctl >/dev/null 2>&1; then
        # shellcheck disable=SC2086
        WAYLAND_DISPLAY="$SESSION_DISPLAY" systemctl --user import-environment $vars >/dev/null 2>&1 || true
    fi
}
push_dbus_activation_env

start_systemd_session() {
    [ "${SDE_SYSTEMD_USER:-1}" = "1" ] || return 0
    [ "$SYSTEMD_SESSION_STARTED" = "0" ] || return 0
    command -v systemctl >/dev/null 2>&1 || return 0
    if systemctl --user start --no-block sde-session.target >/dev/null 2>&1; then
        SYSTEMD_SESSION_STARTED=1
    fi
}

# XDG user directories (the freedesktop spec's updater): create user-dirs.dirs
# and the standard directories on first login, before applications ask for them.
# Core::StandardPaths (the framework patch) reads the file for FileManager,
# FilePicker and every other standard directory lookup.
if [[ "${SDE_USER_DIRS_UPDATE:-1}" == "1" ]]; then
    "$SDE_ROOT/scripts/sde-user-dirs.sh" --update >/dev/null 2>&1 || true
fi

# Best-effort org.freedesktop.secrets provider: if gnome-keyring-daemon is
# installed on the host and not already running, start its secrets component so
# Chromium/VS Code/libsecret apps have a working keyring.
if [[ "${SDE_KEYRING:-1}" == "1" ]] && command -v gnome-keyring-daemon >/dev/null 2>&1; then
    eval "$(gnome-keyring-daemon --start --components=secrets 2>/dev/null)" || true
    [ -n "${GNOME_KEYRING_CONTROL:-}" ] && export GNOME_KEYRING_CONTROL
fi

run_desktop_entry() {
    local entry="$1" line="" exec_line="" hidden="" enabled=""
    while IFS= read -r line || [ -n "$line" ]; do
        line="${line%$'\r'}"
        case "$line" in
            Exec=*) exec_line="${line#Exec=}" ;;
            Hidden=*) hidden="${line#Hidden=}" ;;
            X-GNOME-Autostart-enabled=*) enabled="${line#X-GNOME-Autostart-enabled=}" ;;
        esac
    done < "$entry"

    [ "$hidden" = "true" ] && return 0
    [ "$enabled" = "false" ] && return 0
    [ -n "$exec_line" ] || return 0

    # Strip field codes (%u %U %f %F %d %D %n %N %i %c %k %v %m).
    local cmd
    cmd="$(printf '%s' "$exec_line" | sed -E 's/[[:space:]]*%[a-zA-Z]//g')"
    echo "SDE session: autostart $(basename "$entry"): $cmd"
    setsid sh -c "$cmd" >/dev/null 2>&1 &
}

run_autostart() {
    [ "$RUN_AUTOSTART" = "1" ] || return 0
    local autostart_bin="${SDE_AUTOSTART_BIN:-$SDE_ROOT/build/tools/sde-autostart}"
    if [ ! -x "$autostart_bin" ] && [ -x "${APP_BIN:-}/sde-autostart" ]; then
        autostart_bin="$APP_BIN/sde-autostart"
    fi
    if [ -x "$autostart_bin" ]; then
        if [ -n "${SDE_SESSION_AUTOSTART_DIR:-}" ]; then
            "$autostart_bin" --dir "$AUTOSTART_DIR" || true
        else
            "$autostart_bin" || true
        fi
        return 0
    fi
    # Fallback when sde-autostart is not built yet.
    [ -d "$AUTOSTART_DIR" ] || return 0
    local entry
    for entry in "$AUTOSTART_DIR"/*.desktop; do
        [ -e "$entry" ] || continue
        run_desktop_entry "$entry"
    done
}

# Application ids in the restore record are untrusted (chosen by clients). They
# must be one safe filename component; restore only launches an executable from
# the session app directory and never resolves an arbitrary id through PATH.
valid_session_app_id() {
    local id="$1"
    [ -n "$id" ] && [ "${#id}" -le 255 ] || return 1
    [[ "$id" =~ ^[A-Za-z0-9][A-Za-z0-9._+-]*$ ]] || return 1
    case "$id" in
        *..*|*.) return 1 ;;
    esac
    return 0
}

# Relaunch the applications that had a window when the compositor last ran (R4.2
# "full session restore"). The list is the compositor's live record, so an app the
# user closed is not restored; one that is no longer installed is skipped.
run_restore() {
    [ "$RUN_RESTORE" = "1" ] || return 0
    [ -s "$RESTORE_FILE" ] || return 0
    local id bin
    while IFS= read -r id || [ -n "$id" ]; do
        [ -n "$id" ] || continue
        case " $SHELL_APPS " in *" $id "*) continue ;; esac
        if ! valid_session_app_id "$id"; then
            echo "SDE session: session restore: ignoring invalid app id" >&2
            continue
        fi
        if [ -f "$APP_BIN/$id" ] && [ -x "$APP_BIN/$id" ]; then
            bin="$APP_BIN/$id"
        else
            echo "SDE session: session restore: '$id' is no longer available" >&2
            continue
        fi
        echo "SDE session: restoring $id"
        setsid "$bin" >/dev/null 2>&1 &
    done < "$RESTORE_FILE"
}

# Wait (bounded) for the compositor's Wayland socket before launching clients.
wait_for_socket() {
    local socket="$XDG_RUNTIME_DIR/$SESSION_DISPLAY"
    local i
    for i in $(seq 1 50); do
        [ -e "$socket" ] && return 0
        # A signal handler may have fired while startup work was still running
        # (the trap only runs between commands). Do not keep waiting for a socket
        # that the now-stopping/restarting compositor will never create.
        [ "${stopping:-0}" = "1" ] && return 1
        [ "${restart_requested:-0}" = "1" ] && return 1
        sleep 0.1
    done
    return 1
}

# Is the machine under severe memory pressure? Used only to postpone a restart,
# never to cancel one. Both sources are optional so the supervisor still works on
# a kernel without PSI (/proc/pressure) and in tests.
memory_pressure_severe() {
    local avg10="" mem total="" avail="" pct
    if [ -r "$PRESSURE_FILE" ]; then
        avg10="$(awk '/^some / { for (i = 1; i <= NF; i++) if ($i ~ /^avg10=/) { sub(/^avg10=/, "", $i); print $i; exit } }' "$PRESSURE_FILE" 2>/dev/null)"
    fi
    if [ -n "$avg10" ] && awk -v value="$avg10" -v limit="$PRESSURE_PERCENT" 'BEGIN { exit !(value >= limit) }'; then
        return 0
    fi
    if [ -r "$MEMINFO_FILE" ]; then
        mem="$(awk '/^MemTotal:/ { total = $2 } /^MemAvailable:/ { avail = $2 } END { print total, avail }' "$MEMINFO_FILE" 2>/dev/null)"
        read -r total avail <<<"$mem"
        if [ -n "${total:-}" ] && [ -n "${avail:-}" ] && [ "$total" -gt 0 ]; then
            pct=$((avail * 100 / total))
            [ "$pct" -lt "$AVAILABLE_PERCENT" ] && return 0
        fi
    fi
    return 1
}

# Is the machine under severe CPU pressure? A build saturating every core can
# delay the compositor's heartbeat long enough to look like a wedge; postponing
# the restart gives the scheduler time to run the event loop again. Like the
# memory check, this only postpones a restart, never cancels one.
cpu_pressure_severe() {
    local avg10=""
    if [ -r "$CPU_PRESSURE_FILE" ]; then
        avg10="$(awk '/^some / { for (i = 1; i <= NF; i++) if ($i ~ /^avg10=/) { sub(/^avg10=/, "", $i); print $i; exit } }' "$CPU_PRESSURE_FILE" 2>/dev/null)"
    fi
    if [ -n "$avg10" ] && awk -v value="$avg10" -v limit="$CPU_PRESSURE_PERCENT" 'BEGIN { exit !(value >= limit) }'; then
        return 0
    fi
    return 1
}

# A liveness watchdog (R6/N4): if the compositor's heartbeat file goes stale its
# event loop is blocked. It does not kill it at the first threshold: a scheduler
# or I/O stall can delay a beat for seconds, and a restart loses every client's
# data. Wait one grace period for the beat to resume, and while the host is under
# severe memory or CPU pressure wait a bounded extra period, then restart. Runs
# in the background so the foreground `wait` keeps the fast SIGTERM path.
#
# Compare whether the heartbeat *changes* rather than subtracting its wall-clock
# value from `date +%s`. A fresh login can coincide with an NTP correction or a
# suspend/resume: the journal on this machine recorded a 36 s time jump during
# startup, the old absolute comparison immediately declared the (healthy)
# compositor stale, and the watchdog restarted a session that had just started.
# Counting unchanged samples measures the event loop, not the wall clock; after a
# suspend both processes resume and the next beat clears the counter.
watch_compositor_hang() {
    local pid="$1" beat last_beat="" unchanged=0
    local announced=0 grace_deadline=0 pressure_deadline=0 pressure_reason=""
    while kill -0 "$pid" 2>/dev/null; do
        sleep 1
        [ -e "$HEARTBEAT_FILE" ] || {
            last_beat=""
            unchanged=0
            announced=0
            grace_deadline=0
            pressure_deadline=0
            continue
        }
        beat="$(cat "$HEARTBEAT_FILE" 2>/dev/null || echo 0)"
        case "$beat" in
            ''|*[!0-9]*) continue ;;
        esac
        if [ "$beat" = "$last_beat" ]; then
            unchanged=$((unchanged + 1))
        else
            last_beat="$beat"
            unchanged=0
            announced=0
            grace_deadline=0
            pressure_deadline=0
        fi
        if [ "$unchanged" -lt "$WATCHDOG_SECONDS" ]; then
            continue
        fi
        # Stage one: announce and give the beat a chance to resume.
        if [ "$announced" -eq 0 ]; then
            announced=1
            grace_deadline=$((SECONDS + WATCHDOG_GRACE_SECONDS))
            if [ "$WATCHDOG_GRACE_SECONDS" -gt 0 ]; then
                echo "SDE session: compositor heartbeat stale (unchanged for ${unchanged}s, last ${beat}); waiting ${WATCHDOG_GRACE_SECONDS}s for recovery" >&2
            fi
            continue
        fi
        if [ "$SECONDS" -lt "$grace_deadline" ]; then
            continue
        fi
        # Stage two: if the host is thrashing or CPU-starved, restarting now
        # would make it worse. Postpone once, bounded; if the beat recovers
        # meanwhile the counters reset.
        if [ "$pressure_deadline" -eq 0 ]; then
            pressure_reason=""
            memory_pressure_severe && pressure_reason="memory pressure"
            cpu_pressure_severe && pressure_reason="${pressure_reason:+$pressure_reason and }CPU pressure"
            if [ -n "$pressure_reason" ]; then
                pressure_deadline=$((SECONDS + WATCHDOG_PRESSURE_GRACE_SECONDS))
                echo "SDE session: heartbeat still stale and the host is under ${pressure_reason}; waiting up to ${WATCHDOG_PRESSURE_GRACE_SECONDS}s before restarting" >&2
                continue
            fi
        fi
        if [ "$pressure_deadline" -ne 0 ] && [ "$SECONDS" -lt "$pressure_deadline" ]; then
            continue
        fi
        echo "SDE session: compositor heartbeat stale (unchanged for ${unchanged}s, last ${beat}); restarting" >&2
        printf 'heartbeat stale for %ss (last %s)\n' "$unchanged" "$beat" > "$WATCHDOG_MARK"
        kill -TERM "$pid" 2>/dev/null || true
        sleep 2
        kill -KILL "$pid" 2>/dev/null || true
        return
    done
}

# Power helpers: shadow /bin/{shutdown,reboot,logout,suspend} with sde-power, so
# the unmodified Taskbar "Exit..." menu (whose ShutdownDialog spawns
# /bin/shutdown, /bin/reboot, /bin/logout) routes to logind instead of failing on
# host binaries. The port's Process::resolve_executable_path() consults
# LIBWM_SESSION_BIN_DIR first. Serenity-stdlib convention, standard backend.
SESSION_BIN="${LIBWM_SESSION_BIN_DIR:-$XDG_RUNTIME_DIR/sde-session-bin$SEAT_SUFFIX}"
if [[ -L "$SESSION_BIN" ]] || { [[ -e "$SESSION_BIN" ]] && [[ ! -d "$SESSION_BIN" ]]; }; then
    echo "SDE session: error: session bin dir '$SESSION_BIN' is not a private directory" >&2
    exit 1
fi
mkdir -p "$SESSION_BIN"
chmod 0700 "$SESSION_BIN"
for action in shutdown reboot logout suspend; do
    cat > "$SESSION_BIN/$action" <<EOF
#!/bin/sh
exec "$SDE_ROOT/scripts/sde-power.sh" $action "\$@"
EOF
    chmod +x "$SESSION_BIN/$action"
done
export LIBWM_SESSION_BIN_DIR="$SESSION_BIN"
echo "SDE session: power helpers in $SESSION_BIN (/bin shadow)"

# Session app directory (SDE-owned). libgui-wayland is a compositor-agnostic
# client stack, so it does not build the session's out-of-process services: SDE
# builds them (WebContent, RequestServer, SQLServer, NotificationServer) and owns
# the directory everything resolves "/bin/X" through. LibWM and the LaunchServer
# resolve service and application binaries from LIBWM_APP_BIN_DIR, so it must hold
# both: link the port's applications here and overlay the SDE services. See
# docs/06-service-layering.md and docs/07-systemserver-roles.md (section 2.3).
SESSION_SERVICES=(WebContent RequestServer SQLServer NotificationServer AudioServer WebWorker ImageDecoder MediaServer VideoDecoderServer)
# A checkout keeps each service in build/<name>/<name>; an installed tree
# flattens them into the prefix's bin directory (SDE_SERVICE_BIN_DIR).
session_service_binary() {
    local service="$1"
    if [ -x "$SDE_ROOT/build/$service/$service" ]; then
        printf '%s' "$SDE_ROOT/build/$service/$service"
    elif [ -n "${SDE_SERVICE_BIN_DIR:-}" ] && [ -x "$SDE_SERVICE_BIN_DIR/$service" ]; then
        printf '%s' "$SDE_SERVICE_BIN_DIR/$service"
    fi
}
missing_services=0
for service in "${SESSION_SERVICES[@]}"; do
    [ -n "$(session_service_binary "$service")" ] || missing_services=1
done
if [ "$missing_services" = "1" ]; then
    echo "SDE session: building the session services (${SESSION_SERVICES[*]})"
    "$SDE_ROOT/scripts/build-services.sh" >/dev/null 2>&1 \
        || echo "note: session services not built; WebView apps and notifications may fail" >&2
fi

# The Taskbar is the SDE shell. The SDE's Lagom patch adds its build target
# (libgui-wayland no longer knows about it), so build it through the SDE's build.
if [ ! -x "$BUILD/bin/Taskbar" ]; then
    echo "SDE session: building the Taskbar"
    "$SDE_ROOT/scripts/build-taskbar.sh" >/dev/null 2>&1 \
        || echo "note: the Taskbar was not built; the session will have no panel" >&2
fi

APP_BIN="${SDE_SESSION_APP_BIN_DIR:-$XDG_RUNTIME_DIR/sde-app-bin$SEAT_SUFFIX}"
if [[ -L "$APP_BIN" ]] || { [[ -e "$APP_BIN" ]] && [[ ! -d "$APP_BIN" ]]; }; then
    echo "SDE session: error: app bin dir '$APP_BIN' is not a private directory" >&2
    exit 1
fi
mkdir -p "$APP_BIN"
chmod 0700 "$APP_BIN"
for app in "$BUILD/bin"/*; do
    [ -e "$app" ] || continue
    name="$(basename "$app")"
    [ -e "$APP_BIN/$name" ] || ln -s "$app" "$APP_BIN/$name"
done
# SDE's own services take precedence over any same-named port binary.
for service in "${SESSION_SERVICES[@]}"; do
    service_path="$(session_service_binary "$service")"
    if [ -n "$service_path" ]; then
        ln -sf "$service_path" "$APP_BIN/$service"
    fi
done
export LIBWM_APP_BIN_DIR="$APP_BIN"
# WebContent and the SDE services spawn helpers by name (WebWorker,
# ImageDecoder, ...). posix_spawnp searches PATH, not LIBWM_APP_BIN_DIR, so the
# session app directory and the libexec helpers have to be on PATH too.
export PATH="$APP_BIN:${SDE_SERVICE_BIN_DIR:-$SDE_ROOT/libexec}:${BUILD:-$SDE_ROOT/bin}${PATH:+:$PATH}"
echo "SDE session: session app directory $APP_BIN"

restarts=0
restart_requested=0
SAFE=0
active_compositor="$COMPOSITOR"
enter_safe_mode() {
    SAFE=1
    echo "SDE session: SAFE MODE (minimal session: no autostart, no applets)" >&2
    RUN_AUTOSTART=0
    if [ -n "$SAFE_COMPOSITOR" ]; then
        active_compositor="$SAFE_COMPOSITOR"
    fi
}
if [ "$SAFE_MODE" = "1" ]; then
    enter_safe_mode
fi

# A replaced login can leave the previous session's compositor running: logind
# keeps a "closing" session alive while any process remains, and that process
# still owns the seat's Wayland socket. The new compositor used to fall back to
# a generated wayland-N socket, so the session's exported WAYLAND_DISPLAY (and
# every client) kept talking to the stale server. If that server has no active
# output, tools report "no wl_output" for a desktop that is visibly running.
# Claim the seat's display name back before starting. Nested sessions connect to
# a host compositor and must not stop a live native session, so skip this there.
stop_stale_compositor() {
    local display="$1"
    local runtime="$XDG_RUNTIME_DIR"
    local socket="$runtime/$display"
    local lock="$socket.lock"
    local pid dir cmd exe

    for dir in /proc/[0-9]*; do
        pid="${dir##*/}"
        [ "$pid" = "$$" ] && continue
        [ -r "$dir/cmdline" ] || continue
        cmd="$(tr '\0' ' ' < "$dir/cmdline" 2>/dev/null || true)"
        [ -n "$cmd" ] || continue
        case "$cmd" in *WindowServer*) ;; *) continue ;; esac
        # Match the compositor's --name/-n argument exactly, not a substring of
        # another display name ("sde" must not match "sde-seat1").
        case " $cmd " in
            *" -n $display "* | *" --name $display "*) ;;
            *) continue ;;
        esac
        exe="$(readlink "$dir/exe" 2>/dev/null || true)"
        exe="${exe% (deleted)}"
        [ "${exe##*/}" = "WindowServer" ] || continue

        echo "SDE session: stopping stale compositor $pid on display '$display'" >&2
        kill -TERM "$pid" 2>/dev/null || true
        for _ in $(seq 1 50); do
            kill -0 "$pid" 2>/dev/null || break
            sleep 0.1
        done
        kill -KILL "$pid" 2>/dev/null || true
    done

    # Nothing we matched is alive. Remove a socket left behind by a killed
    # compositor, but only if its Wayland lock is free: a held lock means a live
    # compositor we did not match, and another session must not be disturbed.
    if [ -e "$lock" ] && command -v flock >/dev/null 2>&1; then
        if ! flock -n "$lock" true 2>/dev/null; then
            echo "SDE session: display '$display' is still owned by a live compositor; leaving it alone" >&2
            return 0
        fi
    fi
    rm -f "$socket" "$lock" 2>/dev/null || true
}

if [ -z "$COMPOSITOR_DISPLAY" ] && [ "${SDE_SESSION_REPLACE_STALE:-1}" = "1" ]; then
    stop_stale_compositor "$SESSION_DISPLAY"
fi

while :; do
    # Start from a clean heartbeat: while the compositor is starting up it has not
    # written one yet, and a stale file from the previous run must not look hung.
    rm -f "$HEARTBEAT_FILE" 2>/dev/null || true
    echo "SDE session: starting compositor: $active_compositor"
    # Native (no captured host display): leave WAYLAND_DISPLAY unset so
    # wlr_backend_autocreate selects DRM+libinput. Nested: connect to the host.
    # setsid puts the compositor (and the -s shell and apps it spawns) in their own
    # process group, so a restart can sweep them (below) instead of orphaning them.
    if [ -n "$COMPOSITOR_DISPLAY" ]; then
        setsid env WAYLAND_DISPLAY="$COMPOSITOR_DISPLAY" sh -c "$active_compositor" &
    else
        setsid env -u WAYLAND_DISPLAY -u DISPLAY sh -c "$active_compositor" &
    fi
    comp_pid=$!

    # Install the signal handlers as soon as the compositor exists, before the
    # idle/autostart/restore work. A SIGHUP can arrive while those are still
    # running; the default action would end the session.
    stopping=0
    # shellcheck disable=SC2064
    trap 'stopping=1; [ -n "${comp_pid:-}" ] && kill -TERM "${comp_pid:-}" "${IDLE_PID:-}" "${SLEEP_PID:-}" 2>/dev/null || true' TERM INT
    # A deliberate in-place restart (deploying a new compositor). SIGTERM from
    # the trap makes the compositor exit cleanly (0), which normally means "the
    # user quit"; restart_requested overrides that below.
    # shellcheck disable=SC2064
    trap 'restart_requested=1; [ -n "${comp_pid:-}" ] && kill -TERM "${comp_pid:-}" 2>/dev/null || true' HUP
    echo "SDE session: supervisor ready"

    # Watchdog: restart a wedged compositor (event loop blocked). Backgrounded so
    # the blocking `wait` below stays responsive to SIGTERM. Started now, not after
    # the socket/autostart/restore work: those waits add up to 10s or more, and a
    # compositor that wedges during startup must be caught as well. The heartbeat
    # file was removed above, and a missing file is not treated as stale, so the
    # watchdog does not act before the new compositor's first beat.
    watchdog_pid=""
    if [ "$WATCHDOG_SECONDS" -gt 0 ]; then
        watch_compositor_hang "$comp_pid" &
        watchdog_pid=$!
    fi

    # Idle-to-lock (optional): wait briefly for the compositor socket, then arm
    # the portable idle daemon against it.
    if [ "$IDLE_SECONDS" -gt 0 ] && [ -x "$IDLE_BIN" ]; then
        sleep 0.3
        if [ "$DPMS_SECONDS" -gt 0 ] && [ -x "$DPMS_BIN" ]; then
            # Blank (DPMS off) before locking; restore on activity.
            "$IDLE_BIN" timeout "$DPMS_SECONDS" "$DPMS_BIN off" timeout "$IDLE_SECONDS" "$LOCK_CMD" resume "$DPMS_BIN on" >/dev/null 2>&1 &
            echo "SDE session: blank at ${DPMS_SECONDS}s, lock at ${IDLE_SECONDS}s via '$LOCK_CMD'"
        else
            "$IDLE_BIN" timeout "$IDLE_SECONDS" "$LOCK_CMD" >/dev/null 2>&1 &
            echo "SDE session: idle-to-lock after ${IDLE_SECONDS}s via '$LOCK_CMD'"
        fi
        IDLE_PID=$!
    fi

    # R4.3/R6: watch logind's PrepareForSleep (lock on suspend; re-apply state on
    # resume). Started here, killed below, so it lives with the compositor.
    if [ -x "$SLEEP_BIN" ]; then
        "$SLEEP_BIN" >/dev/null 2>&1 &
        SLEEP_PID=$!
    fi

    # Launch the XDG Autostart entries once the compositor's socket is up. Inside
    # the loop so they are relaunched after a compositor restart (they were
    # disconnected when the old compositor exited), and never before the socket
    # exists. The shell is (re)launched by the compositor's own -s command.
    if [ "$stopping" -eq 0 ] && [ "$restart_requested" -eq 0 ]; then
        wait_for_socket || true
        start_systemd_session
        if [ "$RUN_AUTOSTART" = "1" ]; then
            run_autostart
        fi
    fi

    # Then the applications the previous compositor had open (R4.2). The socket
    # wait above already ran in this iteration; waiting again only added another
    # 5s when the socket never appeared.
    if [ "$RUN_RESTORE" = "1" ] && [ "$stopping" -eq 0 ] && [ "$restart_requested" -eq 0 ]; then
        run_restore
    fi

    wait "$comp_pid"
    status=$?
    trap - TERM INT HUP
    # Sweep the compositor's process group: the -s shell and the apps it spawned are
    # in it, and when the compositor exits (crash or SIGTERM) they would otherwise
    # be orphaned, so a restart left a duplicate Taskbar/Desktop/applets running.
    kill -TERM -- "-$comp_pid" 2>/dev/null || true
    sleep 0.2
    kill -KILL -- "-$comp_pid" 2>/dev/null || true
    if [ -n "$watchdog_pid" ]; then
        kill "$watchdog_pid" 2>/dev/null || true
    fi
    if [ -n "$IDLE_PID" ]; then
        kill "$IDLE_PID" 2>/dev/null || true
        IDLE_PID=""
    fi
    if [ -n "$SLEEP_PID" ]; then
        kill "$SLEEP_PID" 2>/dev/null || true
        SLEEP_PID=""
    fi

    if [ "$stopping" -eq 1 ]; then
        rm -f "$WATCHDOG_MARK"
        echo "SDE session: stopping"
        break
    fi
    # SIGHUP: restart in place, keeping the session (and not consuming the crash
    # budget). This is the safe way to deploy a new compositor without logging
    # the user out.
    if [ "$restart_requested" -eq 1 ]; then
        restart_requested=0
        echo "SDE session: restarting compositor on request"
        continue
    fi
    # The watchdog stopped it: a restart, even if the compositor managed a clean
    # (status 0) shutdown on the way out. The mark carries the reason, so a
    # restart is explained even if the watchdog's own stderr line was lost to log
    # rotation or a full disk.
    if [ -e "$WATCHDOG_MARK" ]; then
        echo "SDE session: watchdog stopped the compositor: $(cat "$WATCHDOG_MARK" 2>/dev/null)" >&2
        rm -f "$WATCHDOG_MARK"
        [ "$status" -eq 0 ] && status=1
    elif [ "$status" -eq 137 ]; then
        # Only the watchdog sends SIGKILL internally, and it always writes the
        # mark first. An unmarked 137 came from outside the session (a user's
        # kill, a supervisor tool, the kernel). Say so instead of implying the
        # compositor was wedged.
        echo "SDE session: WARNING: compositor was SIGKILLed by an external process (no watchdog mark)" >&2
    fi
    if [ "$status" -eq 0 ]; then
        echo "SDE session: compositor exited; stopping"
        break
    fi

    restarts=$((restarts + 1))
    if [ "$restarts" -gt "$MAX_RESTARTS" ]; then
        if [ "$SAFE" -eq 0 ]; then
            # Rather than ending the session, drop to a minimal one.
            echo "SDE session: compositor failed $restarts time(s); entering safe mode" >&2
            enter_safe_mode
            restarts=0
            sleep "$RESTART_DELAY"
            continue
        fi
        echo "SDE session: compositor failed $restarts time(s) in safe mode; giving up" >&2
        exit 1
    fi
    echo "SDE session: compositor exited ($status); restart $restarts/$MAX_RESTARTS"
    sleep "$RESTART_DELAY"
done
