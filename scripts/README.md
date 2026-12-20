# SDE scripts

This directory holds the session/runtime scripts, build and packaging entry
points, static checks and the test drivers. The `run-*-test.sh` names are stable
entry points used by `scripts/run-all-tests.sh`, CI and the docs; helpers live in
`scripts/lib/`.

## Session and runtime

| Script | Purpose |
|---|---|
| `start-sde-session.sh` | Production session entry point: resolves the session directories, starts the session services/portal/Notification/Polkit, and supervises `sde-session.sh`. |
| `sde-session.sh` | Session supervisor: compositor lifecycle, restart/safe mode, watchdog, autostart/restore, idle-to-lock and suspend/resume helpers. |
| `start-sde-nested.sh` | Developer launcher for a nested session inside another Wayland compositor (may build developer targets). |
| `sde-shell.sh`, `sde-service-supervisor.sh`, `sde-supervise-applet.sh` | Shell wrapper, generic service restart supervisor and applet supervisor. |
| `sde-power.sh`, `sde-seat.sh`, `sde-sleep.sh`, `sde-accessibility.sh` | Power/action routing, multi-seat identity/paths, logind suspend hooks and AT-SPI bus export. |
| `sde-user-dirs.sh`, `generate-desktop-entries.sh`, `seed-serenity-home.sh`, `sde-applets.sh` | XDG user dirs, desktop entry generation, Serenity skeleton config and applet startup helpers. |
| `install-session.sh`, `install-sde.sh`, `install-framework.sh` | Display-manager session entry and prefix/package installers. |

## Build and packaging

| Script | Purpose |
|---|---|
| `build-full-sde.sh`, `build-target.sh`, `build.sh`, `build-*-*.sh` | Configure/build wrappers; `build-target.sh <target>` builds one CMake target. |
| `build-tools.sh`, `build-services.sh`, `build-tests.sh`, `build-apps.sh`, `build-window-server.sh` | Component build shortcuts used by tests and docs. |
| `rebuild-framework.sh`, `fetch-wlroots.sh`, `fetch-wlcs.sh`, `lagom-libraries.sh` | Developer framework/wlroots setup helpers. |
| `check-release-pins.sh`, `run-release-pins-test.sh`, `run-packaging-test.sh` | Validate `Meta/release-manifest.json`, `Meta/framework-revision` and AUR/Halcyon pins. |
| `ci-deps.sh`, `ci-environment.sh` | CI container dependency install and environment report. |

## Checks and tests

| Script | Purpose |
|---|---|
| `run-all-tests.sh` | Run the `fast`/`full`/`all` test tiers; supports `--only`, `--skip`, `--list`, `--jobs`. |
| `run-*-test.sh` | Self-contained test entry points (fast by default; mark slow ones `# ci-tier: full`). |
| `run-user-workflows.sh`, `run-user-workflows-test.sh`, `workflows/` | End-to-end user-perspective desktop workflows (startup, window management, terminal/editor/file manager, lock, notifications, appearance and portal flows), run in the full tier. |
| `check-patches.sh` | Validate `patches/` metadata and README links (optional `--apply-check`). |
| `check-format.sh` | Check changed C/C++ lines with `clang-format` (20+). |
| `check-safecc.sh`, `check-unchecked-boundary.sh` | safecc development checks and the raw-C-header boundary gate. |
| `lib/test-env.sh` | Test environment isolation (private runtime/state/session dirs, test-only portal seam). |
| `lib/testlib.sh` | Shared test setup/teardown, compositor/client helpers, assertions and `sde_test_check_expr`. |
| `lib/sde-paths.sh` | Shared state/runtime/session directory resolution for the session scripts. |

## Conventions

- Shell scripts use `#!/usr/bin/env bash` and `set -euo pipefail` unless they are
  intentionally sourced helpers (for example `scripts/lib/*.sh`, `sde-seat.sh`).
- Verify shell syntax with `bash -n` and run `shellcheck -S warning` (configuration
  in `.shellcheckrc`).
- Tests own their process/directory cleanup (via `testlib.sh` or an `EXIT` trap)
  and must not touch a live SDE session's runtime or state directories.
- C/C++ changes follow `.clang-format` (SerenityOS style); SDE targets build with
  `-Wall -Wextra -Werror` by default (`SDE_WARNINGS_AS_ERRORS=OFF` for a
  diagnostic build only).
