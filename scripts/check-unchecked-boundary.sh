#!/usr/bin/env bash
# Enforce the unchecked Wayland/C boundary.
#
# Raw Wayland/wlroots/C protocol headers may only be included from a
# src/unchecked/ directory. The checked SDE code includes the boundary headers
# (unchecked/WaylandApi.h for LibWM, unchecked/Wlroots.h or
# unchecked/ServerTypes.h for the compositor) instead.
#
#   scripts/check-unchecked-boundary.sh
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LIBGUI_WAYLAND_ROOT="$(realpath "${LIBGUI_WAYLAND_ROOT:-$SDE_ROOT/../libgui-wayland}")"

status=0

check_root() {
    local root="$1"
    local hits
    hits="$(grep -rInE \
        '^#include[[:space:]]*(<wayland-(client|server)[^>]*>|<wlr/[^>]+>|<xkbcommon/[^>]+>|<linux/input[^>]*>|<drm_fourcc\.h>|<libdecor[^>]*>|"[^"]*-(client|server)-protocol\.h")' \
        "$root" --include='*.cpp' --include='*.h' \
        | grep -v '/src/unchecked/' || true)"
    if [[ -n "$hits" ]]; then
        echo "check-unchecked-boundary: raw C headers outside src/unchecked/:" >&2
        echo "$hits" >&2
        status=1
    fi
}

check_root "$LIBGUI_WAYLAND_ROOT/src"
check_root "$SDE_ROOT/Services/WindowServer/src"

if [[ "$status" -eq 0 ]]; then
    echo "check-unchecked-boundary: ok"
fi
exit "$status"
