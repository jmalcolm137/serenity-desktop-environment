#!/usr/bin/env bash
# Shared toolkit theming environment for the SDE session.
#
# The session exports the active Serenity theme to GTK 3, GTK 4, Qt 6 and KDE
# through sde-theme-export (docs/40-toolkit-theming.md). Sourcing this file
# resolves the tool in both a source checkout (build/tools) and the installed
# prefix (SDE_SERVICE_BIN_DIR / bin), then the session calls:
#
#   sde_export_toolkit_theme        # write the configurations once
#   sde_export_toolkit_environment  # export the toolkit selectors into the session

sde_toolkit_theme_export_bin() {
    local candidate
    for candidate in \
        "${SDE_THEME_EXPORT_BIN:-}" \
        "$SDE_ROOT/build/tools/sde-theme-export" \
        "${SDE_SERVICE_BIN_DIR:-}/sde-theme-export" \
        "${BUILD:+$BUILD/bin/sde-theme-export}"; do
        [[ -n "$candidate" && -x "$candidate" ]] || continue
        printf '%s' "$candidate"
        return 0
    done
    return 1
}

sde_export_toolkit_theme() {
    # Without a user config/home location there is nowhere user-owned to write
    # the generated toolkit files (e.g. a hermetic session test).
    [[ -n "${XDG_CONFIG_HOME:-}${HOME:-}" ]] || return 0
    local bin
    bin="$(sde_toolkit_theme_export_bin 2>/dev/null)" || return 0
    "$bin" --sync --quiet >/dev/null 2>&1 || true
}

sde_export_toolkit_environment() {
    export GTK_THEME="${GTK_THEME:-SDE}"
    export QT_QPA_PLATFORMTHEME="${QT_QPA_PLATFORMTHEME:-kde}"
    export KDE_SESSION_VERSION="${KDE_SESSION_VERSION:-6}"
    export QT_STYLE_OVERRIDE="${QT_STYLE_OVERRIDE:-Fusion}"
    # Keep the generated GSettings keyfile local to the SDE session.
    export GSETTINGS_BACKEND="${GSETTINGS_BACKEND:-keyfile}"

    local config_dir
    if [[ -n "${XDG_CONFIG_HOME:-}" ]]; then
        config_dir="$XDG_CONFIG_HOME/sde"
    elif [[ -n "${HOME:-}" ]]; then
        config_dir="$HOME/.config/sde"
    else
        return 0
    fi
    if [[ -z "${FONTCONFIG_FILE:-}" && -f "$config_dir/fonts.conf" ]]; then
        export FONTCONFIG_FILE="$config_dir/fonts.conf"
    fi
}
