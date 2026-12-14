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
#   scripts/check-safecc.sh --scope sde
#   scripts/check-safecc.sh --scope sde --verbose
#   scripts/check-safecc.sh --safe-cxx --only FileSystemModel.cpp
#   JOBS=4 scripts/check-safecc.sh --verbose
#   HALCYON_BUILD_ROOT=/path/to/bldroot scripts/check-safecc.sh
#
# The default scope is the SerenityOS lifetime gate (-Wlifetime-safety).
# --scope sde selects the checked SDE layer and runs the documented
# `safec++ -fsyntax-only` (-fsafe-cxx) strictly: both checked headers and
# checked functions must pass with 0 safety diagnostics and 0 allowlist
# refusals. --safe-cxx with --only runs the full checker on a single
# translation unit and classifies the output.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LIBGUI_WAYLAND_ROOT="$(realpath "${LIBGUI_WAYLAND_ROOT:-$SDE_ROOT/../libgui-wayland}")"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

# The boundary is a hard rule: no checked source may include a raw Wayland/C
# header. It is a grep, so it runs before the container.
"$SDE_ROOT/scripts/check-unchecked-boundary.sh"

if [[ "${SDE_SAFECC_IN_CONTAINER:-0}" != 1 ]]; then
    HALCYON_BUILD_ROOT="$(realpath "${HALCYON_BUILD_ROOT:-$SDE_ROOT/../cports/bldroot}")"
    SAFEC_APK="${SAFEC_APK:-$(ls "$SDE_ROOT/../cports/packages/halcyon-extra/x86_64"/safec-*.apk 2>/dev/null | head -1)}"
    if [[ -n "$SAFEC_APK" ]]; then
        SAFEC_APK="$(realpath "$SAFEC_APK")"
    fi
    if ! command -v podman >/dev/null 2>&1; then
        echo "check-safecc: podman is required (see AGENTS.md)" >&2
        exit 1
    fi
    if [[ ! -d "$HALCYON_BUILD_ROOT" ]]; then
        echo "check-safecc: no build root at $HALCYON_BUILD_ROOT" >&2
        exit 1
    fi
    mounts=(-v "$SDE_ROOT:$SDE_ROOT" -v "$LIBGUI_WAYLAND_ROOT:$LIBGUI_WAYLAND_ROOT")
    if [[ -n "$SAFEC_APK" && -f "$SAFEC_APK" ]]; then
        mounts+=(-v "$SAFEC_APK:$SAFEC_APK:ro")
    fi
    exec podman run --rm --cpus "$JOBS" --network host \
        "${mounts[@]}" \
        -e SDE_SAFECC_IN_CONTAINER=1 \
        -e "SAFEC_APK=$SAFEC_APK" \
        -e SDE_ROOT \
        -e LIBGUI_WAYLAND_ROOT \
        --rootfs "$HALCYON_BUILD_ROOT" \
        /bin/bash "$SDE_ROOT/scripts/check-safecc.sh" "$@"
fi

# The cbuild build root cleans packages that are not part of the current
# package's dependencies, so safecc may be absent. Install it from the local
# Halcyon package when needed; it is a development tool only (AGENTS.md R2).
if [[ ! -x /usr/lib/safe-c/bin/clang++ ]]; then
    if [[ -n "${SAFEC_APK:-}" && -f "$SAFEC_APK" ]]; then
        echo "check-safecc: installing $(basename "$SAFEC_APK") in the container" >&2
        apk add --allow-untrusted "$SAFEC_APK" >/dev/null
    else
        echo "check-safecc: safecc is not installed and no safec APK was found" >&2
        exit 1
    fi
fi

exec python3 "$SDE_ROOT/scripts/lib/safecc_check.py" \
    --sde-root "$SDE_ROOT" \
    --libgui-root "$LIBGUI_WAYLAND_ROOT" \
    --libgui-db "$LIBGUI_WAYLAND_ROOT/build/lagom/compile_commands.json" \
    --sde-db "$SDE_ROOT/build/compile_commands.json" \
    --jobs "$JOBS" \
    --report "$SDE_ROOT/build/safecc-report.txt" \
    "$@"
