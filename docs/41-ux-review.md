# UX and UI review — headless SDE desktop

Date: 2026-12-30

Tested build: Halcyon packages `serenity-desktop`, `serenity-lagom` and
`serenity-apps` `0.1.0-r36`, against the source checkout at `c55de3e`
(`WindowServer` source last changed in `9ad2a60`). The runtime was exercised
entirely in isolated headless sessions using the installed `/usr/lib/sde`
binaries, a private `XDG_RUNTIME_DIR`/`SDE_STATE_DIR`, the headless wlroots
backend, the virtual-pointer/keyboard harness, and `sde-screenshot`; the live
session was not touched.

## Scope and coverage

- Installed applications: 57 `serenity-*.desktop` entries generated from the
  Serenity `.af` files (plus 8 host entries; 65 desktop entries total). The
  Taskbar's Serenity-style menu discovered 58 apps in 8 categories.
- Launch sweep: all 57 Serenity desktop entries were launched. 55 produced
  toplevel windows. `Weather` exited with status 0 and no window; `Assistant`
  mapped a malformed `serenity-popup` layer surface (see DEV-5). `Mail` opened
  its first-run configuration dialog; `PartitionEditor` opened and requested
  PolicyKit authentication. No compositor or application crash/assertion was
  observed.
- Deeper interactive journeys: the default desktop (`FileManager -d`), desktop
  icons and context menus, Taskbar system menu and submenus, QuickLaunch,
  Show Desktop, clock/calendar, workspace picker and applets, Alt+Tab, edge
  snap, maximize/restore, window menu, titlebar buttons and the requested
  maximized-titlebar cases, plus Terminal, File Manager, Text Editor, Calculator,
  Browser, System Monitor, Settings/Display Settings, Image Viewer,
  3D File Viewer, Calendar and Help.
- Checked and working: Alt+Tab switcher, drag-to-edge snap preview and tiling,
  Taskbar left-click restore/focus and active-window minimize in normal cases,
  Taskbar right-click reopening the window menu, desktop right-click menus, and
  right-clicking a maximized titlebar over another window (the menu targets the
  maximized window and its **Restore** item restores the saved geometry).

## Recommended UX changes

Priority: **P1** should be addressed before the next user-facing release;
**P2** is a clear usability improvement; **P3** is polish.

| ID | Priority | Recommendation |
| --- | --- | --- |
| UX-1 | P1 | **Make titlebar click semantics predictable.** A single click should focus (or do nothing when already focused), not change window state. Dragging past a small threshold should move a normal window or restore-and-move a maximized one; double-click should toggle maximize/restore. Restore must return to the previous geometry, not to the screen top edge. This is also DEV-1. |
| UX-2 | P1 | **Keep all window chrome and menus inside the usable area.** Placement should not hide a window's bottom border/last row behind the Taskbar. Taskbar-opened context menus and long submenus should clamp to the usable area above the Taskbar and should never open with an action (especially Close) under the pointer. This is also DEV-2, DEV-3 and DEV-6. |
| UX-3 | P1 | **Adopt one popover model for applets and the Assistant.** Allow only one popover at a time, anchored above its applet, dismiss it on outside click/Escape/applet toggle/focus change, and keep it out of the Taskbar area. Give the Audio popover a labelled horizontal slider with a percentage (or a compact mixer panel) instead of an unlabelled 43 px-wide vertical slider. This is also DEV-4 and DEV-5. |
| UX-4 | P2 | **Improve applet legibility and hit targets.** The CPU/Memory/Network graph applets read as tiny black boxes with coloured corner pixels and no labels or tooltips; the 16 px applet targets and the ~12×6 px workspace-picker cells are hard to hit. Keep the 16 px icons if desired, but provide at least a 24 px hit area, descriptive tooltips with current values, and keyboard/accessibility names. |
| UX-5 | P2 | **Use human-readable window titles and Taskbar labels.** File Manager, Browser, Image Viewer, Text Editor and 3D File Viewer put full paths/URLs in the titlebar, so Taskbar buttons truncate to `/tmp/opencode/...` or `/res/3D Models/...` and hide the application identity. Prefer `File Manager — Documents`, `Browser — page title`, `Image Viewer — image.png`, and middle-elide long titles on the Taskbar; include the application icon in every Taskbar button. |
| UX-6 | P2 | **Rework Settings window sizing and naming.** The default Settings window is smaller than its 13-icon grid and shows horizontal/vertical scrollbars unnecessarily. Give it a comfortable minimum/default size (or a scalable wrapping grid), add a short description/search field if the scope allows, and standardise labels (`Certificate` → `Certificates`, `Display` → `Displays` or `Display Settings`). |
| UX-7 | P2 | **Treat modal dialogs as transient dialogs, not desktop windows.** `Save As` and `New Directory` appear as independent Taskbar entries with their own minimize/maximize/close buttons. Centre them on their parent, remove the extra Taskbar button, and give the default action clear focus. In `Save As`, preserve the last location and make filename/filter choices clearer. |
| UX-8 | P2 | **Give empty and failure states helpful copy/actions.** Clipboard History opens an entirely blank table; show an empty-state message and preview of copied items. Mail's first run shows a red error dialog (`Mail has no servers configured. Do you want configure them now?`) — make it a neutral setup prompt and fix the grammar. Weather gives no feedback at all. |
| UX-9 | P2 | **Design the Assistant as a compact command palette.** Super+Space should open a small, clearly labelled search field (e.g. “Search apps, files, settings…”) with results, keyboard hints and a close affordance, not a huge empty panel. It should never cover the Taskbar/applets. This depends on fixing DEV-5 first. |
| UX-10 | P2 | **Make the application menu easier to scan and navigate.** Keep the SerenityOS category style, but add a searchable/recent section, show the full submenu above the Taskbar when it would overflow, and avoid submenus that extend over the Taskbar's window buttons. Keyboard navigation should be discoverable (mnemonics/arrow keys). |
| UX-11 | P2 | **Polish desktop/icon context menus.** `Open in TextEditor` is missing a space; rename `Delete` to `Move to Trash` where `sde-trash` is used; add `Refresh` and make icon selection/contrast clear on light and dark wallpapers. |
| UX-12 | P3 | **Improve System Monitor readability.** The Performance graphs need units/legends or hover readouts (especially the eight CPU cells and the memory graph), and column sort direction should be clearer. Keep the dense 90s style, but make values discoverable. |
| UX-13 | P3 | **Give 3D File Viewer a readable default scene.** The default teapot is very dark against the black viewport; add a brighter neutral default background/lighting and fit-to-view behaviour on load. |
| UX-14 | P3 | **Reduce visual noise in the window switcher.** The Alt+Tab switcher is clear and useful, but the raw geometry readout (`{640, 200 258×262}`) is developer-facing detail. Keep thumbnails/titles prominent, de-emphasise geometry, and show workspace context. |
| UX-15 | P3 | **Make the clock/applet area more informative.** The clock shows seconds (`18:34:00`) but not the date; clicking it already opens a calendar, so add a date/tooltip and ensure the clock/calendar popup is mutually exclusive with other applet popups. |

## Developer issues

Priority: **High** issues break expected window-management or core-app
behaviour; **Medium** issues affect a specific workflow; **Low** issues are
diagnostics/consistency fixes.

| ID | Severity | Area | Summary |
| --- | --- | --- | --- |
| DEV-1 | High | Window management / frame input | Single-click on a maximized titlebar restores the window immediately at the wrong position; double-click on a maximized titlebar leaves it maximized; subsequent restore geometry is corrupted. |
| DEV-2 | High | Input hit-testing / layers | A toplevel frame (resize border) underneath the Taskbar steals clicks and drags from the Taskbar, resizing a hidden window. |
| DEV-3 | High | Taskbar / menus | Right-clicking a Taskbar window button opens the window menu on top of the Taskbar with `Close` under the pointer; a left click closes the window. Long Taskbar submenus also overlap the Taskbar. |
| DEV-4 | Medium | Applets / popups | Applet popups are not dismissed on outside click/Escape and multiple popups remain open, overlapping each other and the Taskbar. |
| DEV-5 | High | Assistant / layer-shell | Super+Space maps an oversized blank `serenity-popup`; typing triggers a layer-shell protocol error and closes it with no results. |
| DEV-6 | Medium | Placement | Decorated windows in the default cascade can open with their bottom frame/rows behind the Taskbar despite the usable area being smaller. |
| DEV-7 | Medium | Weather app | Launches from the menu and exits silently with status 0 and no window. |
| DEV-8 | Medium | Display Settings | Background tab initial selection/preview does not match the active startup wallpaper. |
| DEV-9 | Low | TLS / diagnostics | Repeated `Failed to load certificate: Unknown algorithm [1, 2, 840, 10045, 4, 3, 4]` messages on Browser/HackStudio/Help/Mail/Maps/Presenter startup. |

### DEV-1 — Maximized titlebar click/double-click and restore geometry

**Severity:** High. **Area:** `chrome/Frame.cpp`, `shell/XdgShell.cpp`, pointer
frame interaction; possibly X11 parity in `chrome/XWaylandFrame.cpp`.

Reproduction (real apps, headless):

1. Open TextEditor first, then Terminal so TextEditor is underneath.
2. Maximize Terminal (`Super+Up` or the titlebar maximize button).
3. With another window directly underneath (placed so its titlebar also lies
   under the maximized titlebar), single left-click Terminal's titlebar away
   from the buttons, e.g. at `(300, 8)` on a 1280×720 output, without moving
   the pointer.
4. Repeat with a double-click on the maximized titlebar, and also test
   right-click.

Actual:

- A **single left-click restores the maximized window on mouse-down**. The
  window immediately jumps from `0,0 1272×666` to a restored frame at
  `y=0` (often `x` shifted by the cursor fraction), covering the window
  underneath; no drag threshold was crossed. Logs show the window is not
  restored to its saved geometry (`108,128 584×358` when restored through the
  menu).
- A **double-click leaves the window maximized** instead of restoring it.
  After the click/restore cycle, re-maximizing stores the corrupted geometry:
  `WindowServer: maximized 'Terminal' at 0,0 size 1272x666 (restore 163,0 584x338)`.
- **Right-click behaves correctly**: it opens the window menu for the
  maximized Terminal (`window menu opened for wm_id=2`), `Restore` is offered,
  `Move` is disabled, and choosing `Restore` restores the saved geometry
  (`restored 'Terminal' at 108,128 size 584x358`). The window underneath is not
  focused or moved. This part should be kept covered by a regression test.

Likely cause: `handle_frame_press()` calls `toplevel_begin_interactive(..., Move)`
for every titlebar left press; `toplevel_begin_interactive()` unmaximizes
immediately on entry when `toplevel.maximized`, before any pointer motion, and
sets the new `y` from the maximized scene node (`0`) instead of using
`restore_position`/a vertical fraction. A real drag should be required before
restoring, and a single click must be a no-op (or focus only); double-click
should be the toggle path.

Regression coverage needed: maximized window above another window; single
click (no geometry/state change), drag (restores under the pointer with sane
geometry), double-click (restores), right-click menu (targets maximized window;
Restore returns to saved position/size); repeat for X11 server-side frames.

### DEV-2 — Hidden toplevel borders steal Taskbar input and resize windows behind it

**Severity:** High. **Area:** `chrome/Frame.cpp` (`hit_test_frame`),
`chrome/XWaylandFrame.cpp` (`x11_hit_test_frame`), `input/Pointer.cpp`, layer
shell occlusion.

Reproduction:

1. Start the headless desktop and open Calendar with its bottom frame edge
   behind the Taskbar, e.g. `[Placement] Windows=Calendar:100,400,610,280`
   (the frame bottom lands around y=707; the Taskbar occupies y=693–720).
2. Click the QuickLaunch Terminal icon on the Taskbar at `(145, 706)`, which is
   visually on the Taskbar over the hidden portion of Calendar.
3. Drag on the Taskbar at `(250, 706)` to `(350, 600)`.

Actual:

- Step 2 does **not** launch Terminal; the press is consumed by the hidden
  Calendar frame instead of the Taskbar.
- Step 3 **resizes Calendar** (the window hidden behind the Taskbar shrinks)
  even though the pointer started on the Taskbar. The Taskbar's button press
  never reaches its widget.
- This also explains failures in default cascaded sessions: with four apps
  open, Calendar's auto-placed frame bottom was 711 px (usable area ends at
  693 px), so Taskbar buttons over that region appeared dead; clicking a
  Taskbar button at x=820 (outside Calendar) still worked.

Likely cause: `hit_test_frame()`/`x11_hit_test_frame()` scan the toplevel scene
order without checking whether a top/overlay layer surface (Taskbar, applet,
panel, popup) is above the toplevel at that point. `cursor_button()` calls
`handle_frame_press()` before delivering the press to the focused layer
surface, so a hidden border becomes an interactive resize.

Fix direction: hit-test the actual topmost scene node first (or skip frame hit
tests whenever the point is occluded by a layer/overlay surface); never start
a frame drag/button action for a window that is not topmost under the pointer.
Add headless regressions with the Taskbar (and a test popup) overlapping a
toplevel's bottom border, titlebar and button areas, for both xdg and X11
frames.

### DEV-3 — Taskbar window menu opens over the Taskbar with Close under the pointer

**Severity:** High. **Area:** `shell/WindowManager.cpp`
(`popup_window_menu`), `chrome/WindowMenu.cpp` (`layout_window_menu`).

Reproduction:

1. Open Calculator.
2. Right-click Calculator's Taskbar button at `(400, 706)`.
3. Without moving the pointer, left-click at the same point.

Actual:

- The right-click opens the window menu at roughly `x=329..461,
  y=540..720`: it is clamped to the **full output** rather than the usable area
  above the Taskbar, so it overlaps the Taskbar and its `Close` row sits under
  the pointer at `(400, 706)`.
- A subsequent left click at the same point activates `Close` and destroys the
  window (`WindowServer: window menu opened for wm_id=2` followed by
  `WindowServer: toplevel destroyed wm_id=2`).
- The same clamping lets long Taskbar submenus (for example Utilities) extend
  down to the bottom edge over the Taskbar.

Fix direction: clamp/anchor Taskbar-opened menus and submenus to the primary
output's usable area (or to the Taskbar's top edge) and keep the first item
away from the pointer; verify Close requires an intentional move/click. Cover
with a headless virtual-input test that right-clicks a Taskbar window button
and asserts the menu's bottom is above the Taskbar.

### DEV-4 — Applet popups never dismiss on outside click and can stack

**Severity:** Medium. **Area:** compositor popup/layer policy and applets
(`Applets/Audio`, `Applets/Battery`, `Applets/WiFi`, upstream applets).

Reproduction:

1. On the desktop, click the Audio applet at `(1108, 707)`. A narrow unlabelled
   vertical popup opens above the applet.
2. Click the empty desktop, switch workspaces, or click another applet
   (Keymap/WiFi/Battery/Clock).

Actual:

- The Audio popup stays open after the outside desktop click and after a
  workspace switch.
- Opening WiFi, Battery and Calendar popups leaves multiple
  `serenity-popup` overlay surfaces open simultaneously; the Battery/Calendar
  popups and Audio popup overlap each other and the Taskbar. Escape did not
  dismiss the Audio popup in the tested focus state.
- `docs/16-battery-applet.md` and `docs/19-wifi-applet.md` already note that
  the Battery/WiFi popups do not close on outside click; the Audio applet and
  cross-applet stacking exhibit the same problem.

Fix direction: extend the existing `serenity-menu` outside-press dismissal
pattern to `serenity-popup` surfaces (or give applets an explicit dismiss
request), enforce one popup at a time, dismiss on outside press, Escape and
workspace/focus change, and keep popups within the usable area above the
Taskbar. Add headless tests opening two applets sequentially and asserting the
first closes and the second does not overlap the Taskbar.

### DEV-5 — Assistant popup is oversized/blank and typing triggers a layer protocol error

**Severity:** High. **Area:** `libgui-wayland` layer-shell popup integration /
`serenity-popup` handling, `Services/WindowServer/src/shell/LayerShell.cpp`;
Taskbar `Super+Space` launcher.

Reproduction:

1. On the desktop press `Super+Space` (or launch Assistant from Utilities).
2. Observe the surface; then type a character with the virtual keyboard and
   try typing `calc`.

Actual:

- Assistant maps a `serenity-popup` overlay of roughly **856×640** at
  `(424, 120)`, covering the right two-thirds of the desktop and the Taskbar's
  applet/clock area; it shows only a single blank text field at the top and a
  large empty grey area. No placeholder, results or close affordance is
  visible.
- Typing the first character closes the popup and no results appear. The
  compositor log reports:
  `zwlr_layer_surface_v1#33: error 1: height 0 requested without setting top and bottom anchors`
  followed by `LibWM/Wayland: dispatch failed: protocol error 1 on zwlr_layer_surface_v1#33`.
- A direct Assistant launch shows the same malformed state; the launch sweep's
  `alive` process was waiting on the same popup.

Fix direction: correct the Assistant popup's layer-shell anchors/size
configuration and configure handling for the initial and resized states,
ensure it receives keyboard focus, and add a headless Super+Space test that
asserts a compact configured surface, keyboard text entry, result rows and
Escape dismissal.

### DEV-6 — Decorated windows can open with their bottom edge behind the Taskbar

**Severity:** Medium. **Area:** window placement/usable-area calculation
(`shell/WindowManager.cpp` placement, decoration frame setup in
`shell/XdgShell.cpp`).

Reproduction:

1. Fresh desktop at 1280×720 with the Taskbar mapped (usable area 1280×693).
2. Open Calculator, TextEditor, Terminal and Calendar in that order without
   placement rules.
3. Observe the Calendar window's bottom edge; optionally inspect the
   minimize-animation rect.

Actual:

- Calendar opens in the cascade at `124,184` with frame size `608×527`, so its
  frame bottom is `711` — 18 px below the 693 px usable-area bottom and behind
  the Taskbar. The bottom row/frame is clipped on screen. Sudoku similarly
  extends below the Taskbar at `132,167` with a `~574`-high frame (`741`).
- Placement appears to compute/clamp against the pre-decoration geometry or
  stale frame insets; the bottom resize border is then hidden behind the
  Taskbar and triggers DEV-2's input theft.

Fix direction: perform the usable-area clamp after the server-side frame
insets are known (or recompute on the first configured frame size), and keep
decorated windows fully inside the usable area when auto-placed. Add a test
opening tall windows through the normal cascade and asserting the frame rect
is inside the Taskbar-excluded usable area.

### DEV-7 — Weather exits immediately with no window or message

**Severity:** Medium. **Area:** Weather launch/desktop entry.

Reproduction: launch `Weather` from the Taskbar menu or run `sde-app Weather`
with the session environment.

Actual: the process exits with status 0 within the startup wait, emits no
diagnostics, and maps no toplevel/layer surface. In the launcher sweep it was
the only normal app (besides Assistant's malformed popup) that produced no
window. A user clicking Weather in the menu sees nothing happen.

Fix direction: either make Weather open its window/onboarding state or remove
its menu/desktop entry until supported; if Weather intentionally requires
network/config, show a visible explanation instead of exiting silently.

### DEV-8 — Display Settings initial background state differs from the desktop

**Severity:** Medium. **Area:** DisplaySettings / compositor wallpaper state.

Reproduction:

1. Start a fresh headless session with the default `SDE_WALLPAPER=blue-grid.png`
   (as the session entry does).
2. Open Settings → Display Settings → Background.

Actual: the desktop shows `blue-grid.png`, but the Background tab initially
selects/shows `None` with `#505050` and a dark-grey preview. Clicking the
`blue-grid.png` entry updates the preview to the wallpaper. The same fresh
state contained `wallpaper.mode=fill` and a `wallpaper.raw` but an empty
`wallpaper.color`.

Fix direction: make Display Settings read/present the effective wallpaper
(including the startup default) and keep the compositor/Settings state in
sync; add a fresh-state test that opens Display Settings and verifies the
selected entry/preview matches the shown wallpaper.

### DEV-9 — Repeated TLS certificate parser warnings on app startup

**Severity:** Low. **Area:** certificate parser / TLS initialization used by
Browser, HackStudio, Help, Mail, Maps, Presenter.

Observation: launching Browser, HackStudio, Help, Mail, Maps or Presenter
repeatedly logs
`Failed to load certificate: [ "Certificate"sv, "TBSCertificate"sv,
"AlgorithmIdentifier"sv ]: Unknown algorithm [ 1, 2, 840, 10045, 4, 3, 4 ]`
to the application log (the OID is `ecdsa-with-SHA512`). It does not block the
local Browser page from rendering, but it suggests the certificate loader is
rejecting a standard signature algorithm and it spams logs on every launch.

Fix direction: verify the OID mapping in the certificate parser and add a
fixture certificate test; keep unsupported-certificate diagnostics at debug
level or deduplicated.

## Verification notes for follow-up

- Use the existing headless test patterns (`scripts/lib/testlib.sh`,
  `scripts/lib/test-env.sh`, `Tools/testing/virtual-input-test.c`,
  `scripts/run-frame-hit-stacking-test.sh`, `scripts/run-window-animation-test.sh`)
  for regression coverage. The installed runtime was tested with a private
  copy of the headless harness so no live-session files were touched.
- Do not regress the verified-good paths: right-click window menu on a
  maximized titlebar, Taskbar window activation/minimize when no hidden frame
  overlaps, Alt+Tab thumbnails/switching, edge snap preview/tiling, desktop
  context menus, and the app launch coverage above.
