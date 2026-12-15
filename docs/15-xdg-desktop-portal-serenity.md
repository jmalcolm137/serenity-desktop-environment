# xdg-desktop-portal-serenity (R5)

**Last updated:** 2026-12-14
**Status:** Phase 1 + Phase 2 landed, plus Clipboard and RemoteDesktop EIS. Metadata cursor mode and zero-copy DMA-BUF are in place and verified on a live TTY; Camera works via the frontend (§6); InputCapture is landed (P1–P5, [`17-input-capture.md`](17-input-capture.md)); the USB portal's backend is a real broker (§6.5); `Inhibit` (and the `Request` object machinery) is served (§2); `Clipboard` is served over `ext-data-control-v1`; RemoteDesktop `ConnectToEIS` is served by the backend-hosted libeis path; the dialogs run asynchronously (§6.6); grants are remembered in the freedesktop permission store (§6.6). Remaining work is host/GPU-gated, not interface work.
**Related:** [`08-compositor-gaps.md`](08-compositor-gaps.md) §3,
[`11-r4-implementation-plan.md`](11-r4-implementation-plan.md) §R5,
`Base/xdg-desktop-portal/`

## 1. What it is

A backend for the freedesktop **`xdg-desktop-portal`**: apps (sandboxed or not)
talk to the portal frontend, which routes to a backend implementing
`org.freedesktop.impl.portal.*`. KDE ships `xdg-desktop-portal-kde`, GNOME ships
`-gtk`; this is the SDE backend, **`xdg-desktop-portal-serenity`**.

It is a **portable host D-Bus service** (AK/LibCore over the `dbus-1` transport,
see `Tools/portal/dbus.h`; standard protocols only: P8/P9):
it runs under any compositor, and reaches SDE-specific behaviour through small,
overridable seams. It aims for **standards compliance** (the documented impl
interfaces, no vendor-private surface).

- Bus name: `org.freedesktop.impl.portal.desktop.serenity`
- Object path: `/org/freedesktop/portal/desktop`
- `.portal` file: `Base/xdg-desktop-portal/serenity.portal`
- Selection: `Base/xdg-desktop-portal/portals.conf` (prefer us where we
  implement an interface, fall back to `gtk` otherwise)

This supersedes the earlier single-interface `Tools/portal/settings-portal.cpp` (R4.4):
`Settings` now lives here alongside the other interfaces.

**Implementation.** The backend is Serenity-style C++ (AK/LibCore) over the
`dbus-1` transport, **no GLib/GIO**. `Tools/portal/dbus.h` is the AK value and
service layer (`Portal::Value`, `Portal::MethodCall`, `Portal::Service`); the
backend is split into `Tools/portal/backend.cpp` (the non-capture interfaces)
plus `screencast.cpp`, `remote-desktop.cpp`, `input-capture.cpp` and
`global-shortcuts.cpp`, each registering its own interface on the shared
`Portal::Service`. Image decoding/encoding (wallpaper, screenshots, colour
sampling) uses **LibGfx**; there is no gdk-pixbuf. The service also answers
`org.freedesktop.DBus.Introspectable` from the interfaces' definitions
(`Tools/portal/introspection.cpp`), so `gdbus introspect`, `busctl introspect`
and `d-feet` work (and clients type their arguments from it). The R4.4 Settings
portal is the standalone `Tools/portal/settings-portal.cpp` binary.

## 2. Interfaces

| Interface | Behaviour |
|---|---|
| `Settings` (v2) | `color-scheme` (from the active theme's `Window` luminance), `accent-color` (theme `Accent`/`Selection`), `contrast`, read from the theme broker (`$XDG_RUNTIME_DIR/sde-theme`); `SettingChanged` is emitted when the broker changes. |
| `Account` (v1) | `GetUserInformation` from the passwd entry (`name`, `id`; `image` empty). |
| `Lockdown` (v1) | Read-only properties; false by default, overridable by `SDE_PORTAL_LOCKDOWN_*`. |
| `Background` (v1) | `ApplicationName`/`ApplicationID`; `SetStatus`; `SetAutostart` writes an XDG autostart entry (the SDE supervisor honours XDG autostart); `SetWallpaperURI` writes the compositor wallpaper state. |
| `AppChooser` (v1) | `ChooseApplication` through the LibGUI **AppChooserDialog** app (`SDE_PORTAL_APP_CHOOSER`); falls back to the first offered application when no chooser is configured. |
| `Email` (v1) | `ComposeEmail` opens a `mailto:` URI. |
| `Location` (v1) | Reports "not available" (no location provider). |
| `ProxyResolver` (v1) | `Lookup` returns an empty list (direct connection). |
| `OpenURI` (v3) | `OpenURI`/`OpenDirectory`/`OpenFile` launch via `SDE_PORTAL_OPENER` (the session launcher) or `xdg-open`, the portable default-app launcher; `OpenFile` materialises its fd, `Activate` launches an app id. |
| `Notification` (v1) | `AddNotification`/`RemoveNotification` via `SDE_PORTAL_NOTIFIER` (the Serenity notify tool, called as `<id> <title> <body> <icon>`) or `notify-send`; exposes the `ActionInvoked`/`NotificationClosed` signals and passes a themed icon through. |
| `ScreenCast` (v6) | `CreateSession`/`SelectSources`/`Start`/`AvailableSourceTypes`/`AvailableCursorModes`. Captures an output **or a window** with the standard **`ext-image-copy-capture-v1`** and publishes a **PipeWire** video stream (`sde-screencast`); `Start` returns the stream node id + `pipewire-serial` (v6) + position/size/source_type/id. Cursor modes: hidden, embedded, **metadata** (`SPA_META_Cursor`). Buffers are DMA-BUF when the compositor/PipeWire support it, else memfd. Restore tokens (`persist_mode`) are persisted and returned from `SelectSources`/`Start`. |
| `Realtime` (v1) | Grants high-priority/realtime threads (accepted). |
| `PowerProfileMonitor` (v1) | `power-saver-enabled` (from `SDE_POWER_SAVER`). |
| `GameMode` (v1) | `RegisterGame`/`UnregisterGame`/`QueryStatus` (reports not active). |
| `MemoryMonitor` (v1) | `LowMemoryWarning` signal; `version` only. |
| `FileChooser` (v3) | `OpenFile`/`SaveFile`/`SaveFiles` (directory mode via the `directory` option) through the LibGUI **FileChooserDialog** app (`SDE_PORTAL_FILE_CHOOSER`); returns the chosen `uris`. |
| `Screenshot` (v2) | `Screenshot` captures the primary output (via the ScreenCast capture pipeline, on its own Wayland connection) into a PNG and returns its `uri`; with `interactive` the LibGUI **ScreenshotOverlay** app (`SDE_PORTAL_SCREENSHOT_OVERLAY`) lets the user drag an area, which is cropped out. `PickColor` freezes the frame and opens the LibGUI **ColorPicker** app (`SDE_PORTAL_COLOR_PICKER`); the clicked pixel is sampled and returned as a `(ddd)` color. |
| `Print` (v1) | `PreparePrint` via the LibGUI **PrintDialog** app (`SDE_PORTAL_PRINT_DIALOG`; printers from `lpstat`); `Print` feeds the document fd to `SDE_PORTAL_PRINT_CMD` (e.g. `lp`). |
| `RemoteDesktop` (v2) | `CreateSession`/`SelectDevices`/`Start` (devices + the paired ScreenCast stream) and the `Notify*` input methods (pointer motion/absolute/button/axis and keyboard keycodes), injected via `wlr-virtual-pointer` / `virtual-keyboard`. `ConnectToEIS` hands a sender libei context a backend-hosted libeis endpoint; its pointer/button/keyboard events use the same virtual-input path. `clipboard_enabled` reflects `Clipboard.RequestClipboard` for the session. `persist_mode` and `restore_data` are returned from `Start` (the frontend keeps them in the permission store). Covered by `scripts/run-portal-clipboard-remote-test.sh`. |
| `InputCapture` (v2) | **Landed** ([`17-input-capture.md`](17-input-capture.md)). The compositor runs the `libeis` implementation (private `serenity_input_capture` protocol) and this backend bridges `org.freedesktop.impl.portal.InputCapture`: zones, pointer barriers, enable/activation, pointer + keyboard capture, the `ConnectToEIS` fd and the `Activated`/`Deactivated`/`Disabled`/`ZonesChanged` signals (`scripts/run-input-capture-test.sh`, `scripts/run-input-capture-portal-test.sh`). |
| `GlobalShortcuts` (v1) | `CreateSession`/`BindShortcuts`/`ListShortcuts`. Shortcuts are stored in the SDE **config system** (`global-shortcuts.ini`, `[ShortcutN] Session/Id/Trigger`) for the compositor to bind like any other keybinding; activations are reported over a session FIFO (`sde-global-shortcuts.fifo`) and emitted as the `Activated` signal. |
| `Wallpaper` (v1) | `SetWallpaper` decodes the image and writes the compositor's wallpaper state (`wallpaper.raw`/`.mode`), so a sandboxed app can set the desktop background. |
| `Secret` (v1) | `RetrieveSecret` returns a stable per-app 64-byte secret, generated once and kept under `secrets/` in the state directory (application ids validated as single safe components; files are 0600 regular files opened with `O_NOFOLLOW` under a 0700 directory, plaintext at rest). |
| `Usb` (v1) | `AcquireDevices`: the **broker**. The frontend enumerates the devices with udev and opens the device node for the app; this backend decides whether it may have it: `SDE_PORTAL_USB` is `ask` (default: prompt once through the Access dialog, then remember the grant in the permission store, falling back to `usb-permissions` in the state directory), `allow` or `deny`, and the results carry the granted subset as `a(sa{sv})`. Covered by `scripts/run-usb-portal-test.sh`. |
| `DynamicLauncher` (v1) | `RequestInstallToken` (random token), `PrepareInstall` (echoes the name), `Launch` (launches the desktop file). |
| `Access` (v1) | `AccessDialog` through the LibGUI **AccessDialog** app (`SDE_PORTAL_ACCESS_DIALOG`); returns allowed (0) / denied (1). |
| `Inhibit` (v1) | `Inhibit` (logout / user-switch / suspend / idle flags). The impl method returns nothing, so the backend exports a `Request` object at the call's handle and the caller `Close`s it to release; the response arrives as the `Request.Response` signal. Inhibiting is layered and best-effort: **logind**'s block inhibitor on the system bus (`shutdown`/`sleep`/`idle`, held as an fd) when logind is available, plus the session seam `SDE_PORTAL_INHIBIT_CMD <flags>` (the OR of the live flags, 0 when none) that the session wires to its own idle/power path (`scripts/sde-idle`, `sde-power`). No `xdg-desktop-portal-gtk` fallback any more. Verified directly and through the real frontend by `scripts/run-portal-test.sh`. |
| `Clipboard` (v1) | Attached to a RemoteDesktop or InputCapture session (`RequestClipboard`). The backend is an `ext-data-control-v1` client: it mirrors the compositor selection, creates a data source for `SetSelection`, returns the source fd from `SelectionWrite`, and provides `SelectionRead` over a pipe. `SelectionOwnerChanged`/`SelectionTransfer` carry the standard MIME metadata. Covered by `scripts/run-portal-clipboard-remote-test.sh`. |

The **freedesktop notification daemon** is a separate session service, not a portal
interface: `sde-notifications` (`Tools/sde-notifications/`) owns
`org.freedesktop.Notifications`, implements `GetCapabilities`,
`GetServerInformation`, `Notify` and `CloseNotification` (plus
`NotificationClosed`), and forwards each notification to the same unmodified
`NotificationServer` through LibGUI's `Notification` IPC. GTK/Qt/X11
notifications therefore share the Serenity banner stack with SDE's own apps. It
advertises `body` and `icon-static`, honours `replaces_id` and `expire_timeout`
(default 6 s, except critical urgency), and is both started by the session and
D-Bus-activatable (`Base/dbus-1/services/org.freedesktop.Notifications.service`).
The portal's `Notification` backend uses the same daemon when no
`SDE_PORTAL_NOTIFIER` seam is set. Test: `scripts/run-notification-dbus-test.sh`.

### Consent and fail-closed decisions

- `ScreenCast.Start`, `RemoteDesktop.Start`, and non-interactive `Screenshot`/
  `PickColor` ask through `SDE_PORTAL_ACCESS_DIALOG` before capturing or
  injecting input. Interactive area selection and the colour picker are
  themselves user actions and serve as consent for those paths. If no prompt is
  configured, or the helper crashes, is cancelled, or prints something other
  than exact `0`/`1`, the request fails closed (never granted).
- `restore_data` only restores the remembered source; it never suppresses the
  consent prompt. `RemoteDesktop` also refuses `Notify*` and `ConnectToEIS`
  before an allowed `Start`.
- The backend accepts application-facing calls only from the current owner of
  `org.freedesktop.portal.Desktop` (the portal frontend), and
  `sde-polkit-agent` accepts `BeginAuthentication`/`CancelAuthentication` only
  from the owner of `org.freedesktop.PolicyKit1`. Standard `Peer`/
  `Introspectable` calls remain available for liveness and discovery.
  Tests that drive a backend directly set the explicit
  `SDE_PORTAL_INSECURE_ALLOW_ANY_SENDER=1` seam on a private session bus; the
  session never sets it.

### ScreenCast pipeline (niri-inspired)

The implementation follows **niri**'s producer design (`src/screencasting/`):

- The Wayland thread drives `ext-image-copy-capture-v1` on the selected output
  (`ext_output_image_capture_source_manager_v1` →
  `ext_image_copy_capture_session_v1`): it dequeues a PipeWire buffer and has
  the compositor render the next frame straight into it (a DMA-BUF, or a memfd
  wl_shm buffer).
- PipeWire runs on a `pw_thread_loop`; the stream is a `Video/Source` and the
  graph's **driver** (`PW_STREAM_FLAG_DRIVER`). `EnumFormat` offers the
  source's exact size at 30 fps; `SPA_PARAM_Buffers` and `SPA_PARAM_Meta`
  (`Header`, `VideoDamage`, `Cursor`) follow.
- Capture is damage-driven: a frame completes when the screen changes. Nothing
  waits for one. A finished frame is handed to the next processing cycle, which
  queues it, and the Wayland thread triggers cycles at the frame rate while the
  stream is streaming. The stream node is asynchronous (no `RT_PROCESS`), so a
  buffer queued in one cycle reaches the consumer in a later one. Steady cycles
  deliver it even on a static screen, where a one-off trigger could complete
  before the consumer's turn. Capture is paced to 30 fps.
- The video format follows the capture source. memfd buffers are created in the
  wl_shm format the source advertises (XRGB8888 under pixman; XBGR8888, or 24-bit
  BGR888 on llvmpipe, under GLES2): 32-bit layouts are announced as BGRx/BGRA or
  RGBx/RGBA, and a 24-bit one is captured into a staging buffer and converted to
  BGRx. The DMA-BUF format is one SPA can describe (preferring XRGB8888/ARGB8888)
  rather than whatever is listed first, which may be a 10-bit layout.
- Each capture damages the whole buffer, because the buffers rotate and the
  compositor otherwise copies only what changed since the session's last frame.
  A consumer that connects after earlier frames gets a new capture session,
  which starts fully damaged, so it sees the screen without waiting for a change.
- In the metadata cursor mode, a cursor change on a static screen is sent as an
  empty, `CORRUPTED` buffer carrying only `SPA_META_Cursor` (as KWin does).

This replaces a design that captured synchronously inside `process`: on a
static screen the frame never completed, PipeWire's thread blocked for good,
and the consumer was handed an unfilled (black) buffer.

Still to add (niri parity, Phase 2b): **DMA-BUF** capture/negotiation is landed
(§6.2) and the **metadata** cursor mode
(`ext_image_copy_capture_cursor_session_v1` + `SPA_META_Cursor`) is landed and
verified (§6.3). The interface advertises **v6** and returns the stream's
`pipewire-serial`. **Remembered sources** follow the backend half of the spec:
when the app sets `persist_mode`, `Start` returns `persist_mode` and a
self-contained `restore_data` (`("SDE", 2, a{sv})` with the source types, cursor
mode and window identifier); the frontend keeps it per app in the permission
store (table `screencast`, so `flatpak permission-show` lists and revokes it) and
hands it back to `SelectSources`, which then skips the chooser. A remembered
window that has since closed is not restored: the chooser runs again. The backend
stores nothing; the old `screencast-tokens` file is only read for version 1 data
a frontend stored before. RemoteDesktop (`SelectDevices`/`Start`) and InputCapture
(`Start`) use the same format. niri
extras (dynamic cast target, "block out from screencast") remain.

**Source selection is a LibGUI app.** As with all SDE UI, the picker is a
SerenityOS **LibGUI** app, `Dialogs/ScreenCastChooser/` (built by
`scripts/build-screen-cast-chooser.sh`), launched asynchronously by the backend
(`run_command_async()`, like the dialogs; §6.6) when `SDE_PORTAL_CHOOSER` is set,
with the monitor + window candidates as arguments; it prints the chosen index, and
`SelectSources` replies from the continuation. Window sources use
`ext_foreign_toplevel_image_capture_source_manager_v1`, and the embedded cursor
mode uses the capture session's `PAINT_CURSORS` option.

The **FileChooser** portal is likewise a LibGUI app, `Dialogs/FileChooser/`
(`scripts/build-file-chooser-dialog.sh`), wrapping `GUI::FilePicker`, launched
via `SDE_PORTAL_FILE_CHOOSER`. The **Print** dialog is `Dialogs/Print/`
(`scripts/build-print-dialog.sh`), and the permission prompt is `Dialogs/Access/`
(`scripts/build-access-dialog.sh`). The color picker is `Dialogs/ColorPicker/`
(`scripts/build-color-picker.sh`), and the application chooser is
`Dialogs/AppChooser/` (`scripts/build-app-chooser-dialog.sh`). The interactive
screenshot area selector is `Dialogs/ScreenshotOverlay/`
(`scripts/build-screenshot-overlay.sh`). `scripts/build-portal-apps.sh` builds
all of them in one go.

> Note: programmatic widgets that draw text (such as `GUI::Label`) are only
> visible when the root widget paints the window background, so the dialogs call
> `set_fill_with_background_color(true)` on their main widget, exactly what GML
> dialogs declare (`fill_with_background_color: true`). Without it the client
> buffer stays black and black label text disappears.

## 3. SDE integration seams

Environment variables let the session point the backend at SDE components without
hard-coding them (the backend stays portable, with fallbacks):

- `SDE_PORTAL_OPENER <uri>`: launch a URI (set to the SDE launcher / `xdg-open`
  replacement). Also used for `Activate`.
- `SDE_PORTAL_NOTIFIER <id> <title> <body> <icon>`: show a notification (set to
  the Serenity `notify` tool).
- `SDE_PORTAL_FILE_CHOOSER`: the LibGUI FileChooserDialog app.
- `SDE_PORTAL_PRINT_DIALOG` / `SDE_PORTAL_PRINT_CMD`: the Print dialog and the
  command that receives the document fd.
- `SDE_PORTAL_CHOOSER`: the ScreenCast source picker.
- `SDE_PORTAL_ACCESS_DIALOG`: the permission prompt.
- `SDE_PORTAL_INHIBIT_CMD <flags>`: run when the set of live Inhibit inhibitors
  changes (the OR of the flags, 0 when none), so the session can stop/restart its
  idle handling (`scripts/sde-idle`, `sde-power`).
- `SDE_PORTAL_APP_CHOOSER`: the application chooser.
- `SDE_PORTAL_COLOR_PICKER`: the color picker.
- `SDE_PORTAL_SCREENSHOT_OVERLAY`: the interactive area selector.
- `SDE_STATE_DIR`: where wallpaper/shortcut/secret state lives (and the legacy restore-token file).

## 4. Install & enable

```sh
# Backend binary (built by scripts/build-tools.sh):
build/tools/xdg-desktop-portal-serenity &

# Tell the frontend about it:
install -Dm644 Base/xdg-desktop-portal/serenity.portal \
    ~/.local/share/xdg-desktop-portal/portals/serenity.portal
install -Dm644 Base/xdg-desktop-portal/org.freedesktop.impl.portal.desktop.serenity.service \
    ~/.local/share/dbus-1/services/org.freedesktop.impl.portal.desktop.serenity.service
install -Dm644 Base/xdg-desktop-portal/portals.conf \
    ~/.config/xdg-desktop-portal/portals.conf
```

The D-Bus service file lets the frontend activate the backend on demand (install
the binary somewhere on `PATH`); the session also starts it directly.

`UseIn=SDE;Serenity` accepts both the SDE session identity (`XDG_CURRENT_DESKTOP=SDE`)
and legacy `Serenity` sessions. With the mapping above, e.g.
`gdbus call --session --dest org.freedesktop.portal.Desktop --object-path
/org/freedesktop/portal/desktop --method org.freedesktop.portal.Settings.Read
org.freedesktop.appearance color-scheme` is served by this backend.

## 5. Phase 2b (remaining)

To reach and surpass `xdg-desktop-portal-kde`:

- **ScreenCast / RemoteDesktop**: monitor + window sources, hidden/embedded/metadata
  cursor, zero-copy DMA-BUF (memfd fallback), `pipewire-serial` (v6), restore
  data (remembered sources) and virtual-pointer/keyboard input injection all landed (§6).
- **InputCapture**: **landed** ([`17-input-capture.md`](17-input-capture.md)):
  the compositor runs the EIS implementation (`libeis`) and this backend bridges
  `org.freedesktop.impl.portal.InputCapture` over the private
  `serenity_input_capture` protocol; `portals.conf` now prefers `serenity`.
- **Device / Camera**: no device broker to install: **Device** was superseded
  by the **USB** portal (our backend lists no devices); **Camera** is served by
  the frontend from PipeWire camera nodes, with our Access/Lockdown backends
  providing the prompt and the `disable-camera` lockdown. `IsCameraPresent` is
  already true here.
- The `Request`/`Response` choreography (the `Request` object machinery landed
  with `Inhibit`; see §6.6). The **permission store** integration is done: the
  USB broker remembers grants there (§2, §6.5).

## 6. Infrastructure (TTY) work

These ScreenCast items need a **real output** and a GPU renderer; the
compositor side is done and both are now landed and verified on a live TTY/DRM
session (`scripts/run-screencast-live-test.sh`,
`scripts/run-screencast-dmabuf-test.sh`, `Tools/capture-probe.c`).

| Item | State |
|---|---|
| ScreenCast **metadata cursor** | **Landed**: `AvailableCursorModes = hidden\|embedded\|metadata`; a pointer-cursor session supplies position/hotspot/enter/leave and the cursor bitmap, published as `SPA_META_Cursor` (+ Header, VideoDamage). Verified live: the consumer receives `SPA_META_Cursor` with a real 64×64 bitmap. |
| ScreenCast **DMA-BUF** (zero-copy) | **Landed**: the stream offers a pre-fixated DMA-BUF `EnumFormat`, allocates a GBM BO per buffer and imports it via `zwp_linux_dmabuf_v1`; the compositor renders into it. Verified live: the consumer receives `SPA_DATA_DmaBuf` (memfd fallback if the consumer does not accept the modifier). |
| **InputCapture** | **Landed**: compositor-hosted EIS (`libeis`) + the `xdg-desktop-portal-serenity` D-Bus backend ([`17-input-capture.md`](17-input-capture.md)). |
| **Device** | superseded by the **USB** portal (`org.freedesktop.portal.Usb`); there is no device broker to install. Our USB backend answers an empty list; a real broker is backend code we would write. |
| **Camera** | implemented by the **frontend**; needs a PipeWire camera producer (the built-in `v4l2` plugin, or `pipewire-libcamera`) plus our Access/Lockdown backends. Present and verified here. |

### 6.1 Environment and tooling

- A running SDE session with a **real output** (TTY/DRM or nested) and a
  **GLES2** renderer, not pixman:
  `WLR_RENDERER=gles2 WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128`.
- `Tools/capture-probe.c` reports what the live compositor can offer the
  portal: capture-session **DMA-BUF formats** (and captures a real frame into
  an imported DMA-BUF), plus the **pointer-cursor session** and a cursor
  bitmap frame. `scripts/run-screencast-live-test.sh` runs it against
  `$WAYLAND_DISPLAY`; it skips (pass) with no display, so CI stays green.
- `Tools/screencast-consumer.c` connects to the published PipeWire node and
  reports the delivered buffer type (`SPA_DATA_DmaBuf` vs `MemFd`) and whether
  `SPA_META_Cursor` is present. `CONSUMER_DMABUF=1` makes it advertise a
  fixated DMA-BUF modifier. `CONSUMER_SAMPLE=x,y` decodes that pixel of every
  buffer by the negotiated format, and `CONSUMER_UNTIL=#rrggbb` stops at the
  first buffer of that colour.
- `scripts/run-screencast-color-test.sh` runs a private PipeWire + WirePlumber,
  streams an orange wallpaper under the pixman and GLES2 renderers, requires the
  first frame to be orange, then turns the wallpaper green after a static pause
  and requires that to arrive as a new frame.
- `scripts/run-idle-repaint-test.sh` changes the desktop colour through the
  compositor's state file on an idle desktop and requires a frame to follow.
  wlroots schedules frames as Wayland idle sources, which the compositor (a
  LibCore loop dispatching Wayland from its fd) used to run only when unrelated
  Wayland traffic arrived, so such a change was never captured.
- `scripts/run-screencast-dmabuf-test.sh` runs a private PipeWire + WirePlumber
  and asserts the consumer gets DMA-BUF buffers.
- The headless `scripts/run-screencast-test.sh` forces
  `WLR_BACKENDS=headless` (pixman → SHM only), so it cannot exercise DMA-BUF.

### 6.2 ScreenCast DMA-BUF (zero-copy)

- **Compositor:** `ext-image-copy-capture-v1` advertises DMA-BUF formats; the
  compositor renders the captured frame into a client-provided DMA-BUF.
- **Backend:** the stream offers a **pre-fixated** DMA-BUF format (a single
  modifier GBM can allocate, preferring linear) plus a memfd fallback;
  `add_buffer` allocates a GBM BO and imports it as a `wl_buffer` through
  `zwp_linux_dmabuf_v1`, and the consumer's `wl_buffer` is what the capture
  frame is attached to.
- **Note:** the pre-fixated (rather than `DONT_FIXATE`) form is deliberate: a
  mid-stream modifier re-offer makes this daemon tear the link down. A consumer
  that advertises a compile-time modifier gets zero-copy; one that does not
  gets the memfd fallback.
- **Verify:** `scripts/run-screencast-dmabuf-test.sh`: the consumer reports
  `dmabuf=N memfd=0`.

### 6.3 ScreenCast metadata cursor mode

- **Compositor:** `ext_image_copy_capture_cursor_session_v1` is served
  (wlroots); `capture-probe` shows enter/position/hotspot and a cursor bitmap
  frame.
- **Backend:** `AvailableCursorModes` advertises `hidden|embedded|metadata`; in
  metadata mode the backend creates the pointer cursor session, tracks
  position/hotspot, captures the cursor bitmap and publishes `SPA_META_Cursor`
  (RGBA bitmap + hotspot), with `SPA_META_Header` and `SPA_META_VideoDamage`.
- **Verify:** `Tools/screencast-consumer.c` reports `cursor_meta` and
  `cursor_bitmap` (verified live).

### 6.4 InputCapture

- The frontend still routes `org.freedesktop.portal.InputCapture` to `gtk`. A
  backend can only implement it if the compositor can deliver input events to it,
  via libei/EIS or a `WindowServer` input-capture path.
- **Landed (P1–P5)** ([`17-input-capture.md`](17-input-capture.md)): the compositor
  hosts the EIS implementation (`libeis`) and the portal backend
  (`Tools/portal/input-capture.cpp`) is the D-Bus adapter, returning the session EIS
  fd from `ConnectToEIS`; zones, barriers and enable/disable travel over the
  private `serenity_input_capture` protocol, the compositor's
  Activated/Deactivated/Disabled/ZonesChanged events are forwarded as D-Bus
  signals, and `persist_mode`/`restore_data` persist permissions.

### 6.5 Device / Camera

Neither needs a "device broker" installed, and neither is (or can be) backend
code in the usual sense:

- **Device** no longer exists as a portal: it was superseded by
  `org.freedesktop.portal.Usb` (the frontend has no `Device` interface at all).
  The USB portal is the frontend plus a backend implementing
  `org.freedesktop.impl.portal.Usb` (`AcquireDevices`); there is no external
  daemon, and the frontend does the enumeration (udev) and the fd passing. Our
  backend is the broker: it applies the `SDE_PORTAL_USB` policy, prompts through
  the Access dialog, remembers grants in the **permission store** (table `usb`, id
  = device id, the app's permissions `["read"]`/`["read","write"]`; the flat file
  `usb-permissions` is the fallback when no store is on the bus, and a flat-file
  grant is migrated into the store on first use) and answers with the granted
  subset; see `Tools/portal/usb.cpp`, `Tools/portal/permission-store.{h,cpp}` and
  `scripts/run-usb-portal-test.sh`.
- **Camera** is implemented **inside the frontend** (`desktop-portal/camera.c`):
  it tracks the camera nodes PipeWire exposes, and for access it uses the
  **Access** backend (`org.freedesktop.impl.portal.Access`) and the **Lockdown**
  backend's `disable-camera`, both of which `xdg-desktop-portal-serenity`
  already provides. The only host dependency is a PipeWire camera producer: the
  built-in `v4l2` SPA plugin for UVC webcams (already present here), or
  `pipewire-libcamera` for libcamera-only cameras. `IsCameraPresent` is already
  `true` on this machine; `scripts/run-camera-test.sh` checks it live.

### 6.6 Not blocked (code-only, safe without a live session)

These live in §5 and are plain backend work:

- ~~**Async (non-blocking) dialogs**~~: **done**. Every interactive dialog
  (FileChooser, AppChooser, ScreenshotOverlay, ColorPicker, Print, Access, the USB
  portal's Access, InputCapture's Access, and the ScreenCast source chooser) runs
  through `run_command_async()` with a deferred reply (`MethodCall::take()` →
  `DeferredReply`), so a modal dialog no longer stalls the backend. Optional
  blocking D-Bus round trips (the permission-store client in USB and logind's
  inhibitor in Inhibit) run on a short-lived worker via
  `Portal::run_blocking_async()`, so even a hung peer does not stall portal
  requests. The only synchronous helper left is the local `lpstat` query. The
  helper is also reaped without blocking (`waitpid(WNOHANG)`, polled off a short
  timer in the rare case the child outlives its stdout), so even the teardown
  never stalls the loop. `scripts/run-portal-test.sh` proves dialogs are
  non-blocking, `run-input-capture-portal-test.sh` proves the InputCapture prompt
  is non-blocking, and `run-usb-portal-test.sh` proves a slow permission store
  does not block other calls; `run-screencast-test.sh` covers the chooser.
- ~~**Permission-store integration**~~: **done**. The USB broker remembers its
  grants in the freedesktop permission store
  (`org.freedesktop.impl.portal.PermissionStore`) instead of a private file, so
  they are visible to the standard tooling
  (`flatpak permission-show`). A small blocking client over a private session-bus
  connection (`Tools/portal/permission-store.{h,cpp}`, the `inhibit.cpp` idiom)
  does `Lookup`/`SetPermission`/`Delete`; when no store is on the bus it falls back
  to the legacy flat file, and a legacy grant is migrated into the store on first
  use (`scripts/run-usb-portal-test.sh`). The `Request`/`Response` choreography
  landed earlier with `Inhibit` (`Tools/portal/inhibit.cpp`: the service serves the
  request paths, and `Request.Close` releases).
- ~~**`Inhibit`**~~: **done**; the `Inhibit` interface (with the `Request`
  object) is served, wired to logind and to the `SDE_PORTAL_INHIBIT_CMD` seam
  (see §2).

## 7. Test

`scripts/run-portal-test.sh` starts the backend on a private bus and queries every
Phase-1 interface directly (Settings, Account, Lockdown, Background, AppChooser,
ProxyResolver, OpenURI, Notification) plus `Inhibit` (its `Request` object and the
seam), then, best effort, proves the real `xdg-desktop-portal` frontend routes
`Settings` and `Inhibit` to this backend.

`scripts/run-screencast-test.sh` starts a headless SDE compositor and the backend,
runs a ScreenCast session (CreateSession → SelectSources → Start), asserts the
returned stream node id, that the PipeWire node `sde-screencast` is published, and
that frames are captured (a consumer pull is best-effort). It also checks the
Screenshot portal writes a PNG and that PickColor returns a color (with a stub
picker); with an orange wallpaper, the whole-screen PNG, the cropped area and the
picked colour must all stay orange.

The Screenshot portal captures into whichever wl_shm layout the compositor
advertises (XRGB8888 under pixman; XBGR8888, or 24-bit BGR888 on llvmpipe, under
GLES2) and converts it to BGRA (`Tools/portal/shm-pixels.h`). It used to wrap
every frame as BGRA, which swapped red and blue on GLES2 compositors and failed
24-bit frames with "Invalid stride". `scripts/run-shm-pixel-conversion-test.sh`
checks every layout's channel order, and
`scripts/run-portal-screenshot-color-test.sh` compares the portal's screenshot
with `sde-screenshot` under both the pixman and GLES2 renderers.

`scripts/run-portal-ui-test.sh` launches each LibGUI dialog under a headless
compositor, screenshots it and asserts the client area rendered (a blank-dialog
regression guard).

`scripts/run-screencast-live-test.sh` (a real TTY session; skipped in CI)
drives `Tools/capture-probe` to prove the compositor offers DMA-BUF capture and
a pointer-cursor session, and captures real DMA-BUF and cursor-bitmap frames.
`scripts/run-screencast-dmabuf-test.sh` (also a real session) runs a private
PipeWire + WirePlumber and asserts the consumer receives `SPA_DATA_DmaBuf`.
`scripts/run-camera-test.sh` (a real session) checks the frontend's
`org.freedesktop.portal.Camera` (`IsCameraPresent`). The live tests skip (pass)
without a session so CI stays green.
`Tools/screencast-consumer.c` is a libpipewire consumer that reports the
delivered buffer type and `SPA_META_Cursor`.
