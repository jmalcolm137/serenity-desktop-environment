#!/usr/bin/env bash
# Check the Wayland server and LibGUI with the safe-c toolchain (safecc).
#
# Runs the safe-c compiler's lifetime-safety analysis over the translation
# units this project maintains:
#   * libgui-wayland/src/                         (LibWM, the Wayland server)
#   * libgui-wayland/serenity/Userland/Libraries/LibGUI/
#   * Services/WindowServer/                      (the SDE compositor)
#
# Upstream Serenity headers are treated as a trusted library (-isystem), so the
# report contains diagnostics in our code, not in the unmodified framework.
#
# The check runs inside the Halcyon build container; this wrapper starts it
# with podman and mounts both checkouts at their host paths so the CMake
# compile databases stay valid. See AGENTS.md.
#
#   scripts/check-safecc.sh
#   JOBS=4 scripts/check-safecc.sh --verbose
#   HALCYON_BUILD_ROOT=/path/to/bldroot scripts/check-safecc.sh
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LIBGUI_WAYLAND_ROOT="$(realpath "${LIBGUI_WAYLAND_ROOT:-$SDE_ROOT/../libgui-wayland}")"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

if [[ "${SDE_SAFECC_IN_CONTAINER:-0}" != 1 ]]; then
    HALCYON_BUILD_ROOT="$(realpath "${HALCYON_BUILD_ROOT:-$SDE_ROOT/../cports/bldroot}")"
    if ! command -v podman >/dev/null 2>&1; then
        echo "check-safecc: podman is required (see AGENTS.md)" >&2
        exit 1
    fi
    if [[ ! -x "$HALCYON_BUILD_ROOT/usr/lib/safe-c/bin/clang++" ]]; then
        echo "check-safecc: no safe-c toolchain in $HALCYON_BUILD_ROOT" >&2
        echo "check-safecc: install the Halcyon 'safec' package there first" >&2
        exit 1
    fi
    exec podman run --rm --cpus "$JOBS" \
        -v "$SDE_ROOT:$SDE_ROOT" \
        -v "$LIBGUI_WAYLAND_ROOT:$LIBGUI_WAYLAND_ROOT" \
        -e SDE_SAFECC_IN_CONTAINER=1 \
        -e SDE_ROOT \
        -e LIBGUI_WAYLAND_ROOT \
        --rootfs "$HALCYON_BUILD_ROOT" \
        /bin/bash "$SDE_ROOT/scripts/check-safecc.sh" "$@"
fi

exec python3 "$SDE_ROOT/scripts/lib/safecc_check.py" \
    --sde-root "$SDE_ROOT" \
    --libgui-root "$LIBGUI_WAYLAND_ROOT" \
    --libgui-db "$LIBGUI_WAYLAND_ROOT/build/lagom/compile_commands.json" \
    --sde-db "$SDE_ROOT/build/compile_commands.json" \
    --jobs "$JOBS" \
    --report "$SDE_ROOT/build/safecc-report.txt" \
    "$@"
