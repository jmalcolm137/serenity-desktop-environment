# SerenityOS changes carried by the SDE

The SDE builds SerenityOS's Taskbar, Terminal and application suite from the shared
checkout that `libgui-wayland` fetches and patches. A change to those sources lives
in one of three places, decided by one question: **does the change make sense for
SerenityOS on its own, regardless of how the SDE uses it?**

| Where | What belongs there |
|---|---|
| [`jmalcolm137/serenity`](https://github.com/jmalcolm137/serenity), branch `fixes` | Fixes that make sense for SerenityOS in isolation. Each is an ordinary commit on top of the pinned upstream revision and a candidate for an upstream PR. `libgui-wayland/scripts/fetch-serenity.sh` fetches this branch as the base checkout, so both repositories consume these fixes unmodified. |
| `libgui-wayland/patches/` | Changes SerenityOS's libraries need to run on a Linux host, shared by every desktop built on the port. |
| `patches/` (here) | Changes to the programs the SDE builds and ships (the Taskbar, Terminal and the applications, including their Linux ports), and changes that only exist because of the SDE: SDE behaviour, SDE libraries, SDE build integration. Applied after `libgui-wayland`'s series. |

A change that only makes sense because of the SDE does not go into the fork, even
if it is small and harmless there. Moving to a newer upstream is a `git rebase` of
the fork's `fixes` branch, after which `fetch-serenity.sh`'s pin moves to the
rebased tip.

## Status of every change

| Change | Was | Now | Why it lives there | Upstream status |
|---|---|---|---|---|
| Taskbar: don't crash painting a quick launch entry with no 16x16 icon | SDE `0007` (a copy was also inside `0001`) | fork [`fixes`](https://github.com/jmalcolm137/serenity/tree/fixes) (branch tip; commit rebased) | `bitmap_for_size(16)` can return null on SerenityOS too (an app file naming a missing icon, or one without that size). | Not yet submitted |
| Taskbar: drop quick launch entries whose app file is invalid | SDE `0009` | fork [`fixes`](https://github.com/jmalcolm137/serenity/tree/fixes) (branch tip; commit rebased) | A pinned entry outlives its app on SerenityOS too, and `AppFile::name()` VERIFYs on an invalid file, taking the Taskbar down. Covered by `scripts/run-taskbar-quicklaunch-test.sh`. | Not yet submitted |
| DisplaySettings: offer the current resolution when it is not in the list | SDE `0010` | fork [`fixes`](https://github.com/jmalcolm137/serenity/commit/5e7cba85884bcf4dde650a99672e121654b03dc2) (`5e7cba8588`, pinned before the wallpaper commit) | Without an EDID the fallback list need not contain the mode in use (a VM, a panel's native 2560x1600), and the combo box then reported a resolution the screen was not using. | Not yet submitted |
| Taskbar: resolve an app's executable path before `access()` | SDE `0003` | removed: entirely contained in `0001` | SDE-only. SerenityOS launches app files with `posix_spawn` and no PATH search, so its `access()` check already matches its launch; the SDE maps `/bin/X` to a session app directory. | n/a |
| Terminal: link the SDE system library | SDE `0006` | removed: entirely contained in `0002` | SDE-only (see `0002`). | n/a |
| [`0001`](0001-taskbar-system-menu.patch) Taskbar: the system menu and quick launch for SDE apps | SDE | SDE | SDE behaviour: the SDE's menu layout and app-file resolution against its session app directory. | n/a |
| [`0002`](0002-terminal-shell-environment.patch) Terminal: the shell environment, LibSerenitySystem | SDE | SDE | SDE behaviour: the session's environment and the SDE's host-integration library. | n/a |
| [`0003`](0003-space-analyzer-linux-mounts.patch) SpaceAnalyzer: read mounted filesystems from `/proc/mounts` | SDE | SDE | Linux port: SerenityOS's `/sys/kernel/df` does not exist on Linux; `/proc/mounts` provides the mount table. | n/a |
| [`0004`](0004-profiler-libserenitysystem.patch) Profiler: link LibSerenitySystem | SDE | SDE | The SDE's host profiling backend; not a SerenityOS concept. | n/a |
| [`0005`](0005-taskbar-window-grouping.patch) Taskbar window grouping, and its LibGUI/IPC half (app id, `taskbar_group_windows`) | SDE | SDE | The IPC change only has a sender in the SDE's compositor. SerenityOS's own WindowServer would need a matching change and has no app-id concept to send, so it is not sensible in isolation as it stands. | Would need a SerenityOS WindowServer change first |
| [`0006`](0006-taskbar-lock-menu.patch) Taskbar: a Lock item, first in the system menu | SDE | SDE | SDE behaviour: the entry locks through `SDE_LOCK_CMD`, which the SDE session exports (and which selects `sde-lock` or a third-party locker). | n/a |
| [`0007`](0007-3dfileviewer-default-model.patch) 3DFileViewer: open the sample model from the resource tree | SDE | SDE | SDE/Linux behaviour: replaces SerenityOS's hardcoded `/home/anon/Documents/3D Models/teapot.obj` with `/res/3D Models/teapot.obj`. The installer ships the sample models in the resource tree (`share/res/3D Models`), and `/res` is relocated to `$SERENITY_RES_ROOT` on the host, so this works with any install prefix. The manual's sample paths are updated to match. | n/a |
| [`0008`](0008-sde-lagom-targets.patch) The SDE's Lagom targets (the Taskbar, the app suite, including Calculator, PDFViewer and Piano, which used to be in libgui-wayland's `apps/`) | SDE | SDE | SDE build integration: which SerenityOS programs the desktop builds on Lagom, and therefore owns (sources, assets and tests). The targets are `EXCLUDE_FROM_ALL`, so the framework's default Lagom build never builds them; the desktop names them. | n/a |
| [`0009`](0009-taskbar-xdg-menu.patch) Taskbar: the XDG system menu (the full freedesktop Menu specification) | SDE | SDE | SDE behaviour: the freedesktop menu data dirs, menu file, `.directory` entries and `.desktop` entries are a host-desktop concept; the menu is selected by `[Taskbar] XDGMenu` and the entries come from the SDE's generator. See [`../docs/36-xdg-desktop-menu.md`](../docs/36-xdg-desktop-menu.md). | n/a |
| [`0033`](0033-3dfileviewer-unused-colors.patch) 3DFileViewer: drop the unused colors table | SDE | SDE | Host build: Clang 23 rejects the unused constant table under `-Werror`; the table is unreferenced. | n/a |
| [`0031`](0031-blue-grid-wallpaper.patch) The SDE's blue-grid wallpaper | SDE | SDE | SDE branding/theme asset: the default `SDE_WALLPAPER`. It moved here from libgui-wayland's `0066` because the pinned SerenityOS tree does not carry it and it is not a SerenityOS fix. | n/a |
| [`0032`](0032-filemanager-executable-launch.patch) FileManager: run executable launchers directly | SDE | SDE | SDE behaviour: executable files (the live image's "Install Halcyon Linux" script) run directly instead of opening in TextEditor through the default handler, matching `Launcher::open_file_url`. | n/a |

The application patches below came from `libgui-wayland`'s series (its number in
brackets) when the port stopped building the applications: they belong with the
desktop that builds and tests them. Their library halves stayed in the port.

| Patch | Application |
|---|---|
| [`0010`](0010-app-host-fixes.patch) (`0005`) | Maps, Presenter: host build fixes |
| [`0011`](0011-filemanager-launch-paths.patch) (`0012`) | FileManager: launch host binaries for `/bin/X` |
| [`0012`](0012-displaysettings-resource-root.patch) (`0018`) | DisplaySettings: resources under the host resource root |
| [`0013`](0013-systemmonitor-linux.patch) (`0025`) | SystemMonitor: `/proc`, libunwind and elfutils instead of SerenityOS kernel files |
| [`0014`](0014-mousesettings-host-build.patch) (`0028`) | MouseSettings: host build |
| [`0015`](0015-keyboardsettings-xkb.patch) (`0029`) | KeyboardSettings: XKB layouts |
| [`0016`](0016-displaysettings-effects-config.patch) (`0030`) | DisplaySettings: effects from the SDE session's `WindowServer.ini` |
| [`0017`](0017-mousesettings-cursor-themes.patch) (`0031`) | MouseSettings: host cursor themes |
| [`0018`](0018-hackstudio-host-registers.patch) (`0037`) | HackStudio: host register layout |
| [`0019`](0019-catdog-linux-process-list.patch) (`0038`) | CatDog: the Linux process list |
| [`0020`](0020-displaysettings-fractional-scale.patch) (`0042`) | DisplaySettings: fractional output scales |
| [`0021`](0021-browsersettings-optional-filter-list.patch) (`0046`) | BrowserSettings: an optional content-filter list |
| [`0022`](0022-networksettings-linux-adapters.patch) (`0047`) | NetworkSettings: Linux network adapters |
| [`0023`](0023-debugger-host-registers.patch) (`0050`) | Debugger: host register layout |
| [`0024`](0024-crashreporter-host-coredump.patch) (`0053`) | CrashReporter: native ELF core dumps |
| [`0025`](0025-serenityde-branding.patch) (`0054`) | About dialog: SerenityDE branding |
| [`0026`](0026-terminal-reset-signals-for-shell.patch) (`0059`) | Terminal: reset inherited signal dispositions for the shell |
| [`0027`](0027-displaysettings-theme-selection.patch) (`0062`) | DisplaySettings: select the running theme |
| [`0028`](0028-displaysettings-linux-drm-modes.patch) (`0070`) | DisplaySettings: DRM connector modes |
| [`0029`](0029-filemanager-desktop-skip-wallpaper.patch) (`0076`) | FileManager: the desktop leaves the wallpaper to the compositor |
| [`0030`](0030-filemanager-xdg-trash.patch) | FileManager: route Delete through `sde-trash` (`$XDG_DATA_HOME/Trash`) with fallback to permanent delete |

`libgui-wayland`'s former `0035` (an empty stub left behind when its targets moved
into `0008`) is removed too.

## Checking the stack

Run `scripts/check-patches.sh` to validate the patch queue itself:
- every patch follows `NNNN-slug.patch` with a unique 4-digit sequence number,
- every patch parses cleanly with `git apply --stat`, and
- every patch on disk is documented in this `README.md` (and no dead links remain).

Pass `--apply-check` (or `--tree <serenity-src>`) to dry-run every patch against
the SerenityOS checkout without modifying it or triggering a build.

`scripts/build.sh` also reports `N applied, N already applied, N unverifiable`. On a
fresh checkout the last two must both be 0. "Already applied" means a patch is
redundant (as old `0003` and `0006` were, each entirely inside another patch), and
"unverifiable" means it no longer matches the tree. Before this reorganisation the
stack reported three patches as "already applied", which is how the duplicates went
unnoticed and why the order of the stack mattered (`0006` conflicted when applied
after `0002`).
