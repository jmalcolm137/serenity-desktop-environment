#!/usr/bin/env bash
# Shared SDE session path resolution.
#
# State directory precedence (matching LibXDG::sde_config_dir / the session
# policy docs): SDE_STATE_DIR, else $XDG_CONFIG_HOME/sde, else
# $HOME/.config/sde, else $XDG_RUNTIME_DIR/sde-state (a caller without a home or
# XDG config gets a private per-runtime state directory, never /tmp).
sde_paths_state_dir() {
    if [[ -n "${SDE_STATE_DIR:-}" ]]; then
        printf '%s' "$SDE_STATE_DIR"
    elif [[ -n "${XDG_CONFIG_HOME:-}" ]]; then
        printf '%s/sde' "$XDG_CONFIG_HOME"
    elif [[ -n "${HOME:-}" ]]; then
        printf '%s/.config/sde' "$HOME"
    else
        printf '%s/sde-state' "${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is required when HOME and XDG_CONFIG_HOME are unset}"
    fi
}

sde_paths_session_dir() {
    local runtime="${1:-${XDG_RUNTIME_DIR:?}}"
    printf '%s/sde-session' "$runtime"
}

sde_paths_app_bin_dir() {
    local runtime="${1:-${XDG_RUNTIME_DIR:?}}"
    local suffix="${2:-}"
    printf '%s/sde-app-bin%s' "$runtime" "$suffix"
}
