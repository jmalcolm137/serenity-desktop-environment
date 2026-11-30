# Accessibility

**Status:** implemented · sticky keys, high contrast, magnifier and AT-SPI · **Date:** 2026-10-17

`docs/04-known-gaps.md` lists four things still absent under R5: **AT-SPI**, **sticky
keys**, **magnifier** and **high contrast**. This is the plan for them: what each
actually needs, what already exists to build on, and the order to do them in.

Accessibility here means the desktop-level pieces, not (only) the applications':
the compositor owns input, the theme and the screen, so it is the compositor that
has to provide the assistive input behaviour and the high-contrast mode, and it is
the compositor plus LibGUI that have to expose the accessibility tree.

## What already exists

* **A high-contrast palette.** The framework ships `Base/res/themes/Contrast.ini`,
  selectable in Display Settings → Themes. It is a theme, though, not an
  accessibility mode: nothing keeps it on, nothing forces applications to it, and
  the window frame is drawn from whatever theme happens to be selected.
* **A magnifier application.** SerenityOS's `Magnifier` is built (`docs/04`,
  Demos/Utilities; `scripts/run-demos-test.sh`). It captures the screen itself.
* **A theme broker.** Changing the theme in Display Settings publishes it to
  `/run/user/<uid>/sde-theme`, and the compositor hands the theme in effect to
  every client in its host settings (`theme.path`), so one place can change the
  whole desktop's palette at runtime.
* **Input routing to test.** `Tools/virtual-input-test.c` injects key and pointer
  events through the wlroots virtual-input protocols and reads back what a client
  received (`scripts/run-terminal-keys-test.sh`), so an assistive *input* feature
  can be asserted end to end and headless.

## 1. Sticky keys

**Done.** `[Accessibility] StickyKeys` (default off) in `WindowServer.ini`.

A modifier pressed and released on its own latches: the compositor keeps it active
so the next key press is delivered with it, then clears it. Shift → `a` produces
`A`; Ctrl → `c` is delivered as Ctrl-C. Pressing two modifiers holds both (Shift
then Ctrl → Shift+Ctrl for the next key), and pressing the same modifier twice in a
row cancels the latch, so a user who latches by accident is not stuck.

The latch is applied where the compositor already computes the modifier masks, so
everything downstream sees it: xkb symbol lookup (which is what makes `a` come out
as `A`), the `wl_keyboard.modifiers` a client receives, keybindings, and
InputCapture. Guarded by `scripts/run-sticky-keys-test.sh`.

## 2. High contrast

**Done.** `[Accessibility] HighContrast` (default off).

When it is on the compositor applies the `Contrast` palette to its own chrome *and*
advertises it as the theme in effect in its host settings, so every client follows;
and a theme change does not turn the mode off: the compositor says so in its log,
puts the broker back to what is actually applied (only when they differ, so this
cannot loop) and re-sends the host settings, so a client that restyled itself
returns to the Contrast palette. Guarded by `scripts/run-high-contrast-test.sh`, which asserts the
control (off is inert) as well.

## 3. Screen magnifier

**Working.** The application was already there and already mapping a 248x248
toplevel; two stubs in the port kept it empty.

**It was blank for two reasons, not one.** The obvious one: it captures the screen
through `GUI::ConnectionToWindowServer::the().get_screen_bitmap_around_cursor()` /
`…_around_location()`, and both resolved to the null bitmap in
`WindowServerDefaultStub.h`. The one that hid behind it: the magnifier captures from a
`GUI::DisplayLink` callback (its capture loop *is* the display link), and
`enable_display_link` / `disable_display_link` were also empty stubs — so `sync()` was
never called at all, and serving the bitmap alone would still have shown nothing.
Both are implemented now; the second is why the test waits for *several* captures
rather than one.

**The wire format already existed.** `serenity_window_manager` already moved raw
bitmaps both ways for the wallpaper: `(width, height, pitch, format, fd)` where
`format` is a `wl_shm` value. A capture is the same shape, so no new encoding.
`request_capture(serial, x, y, w, h)` asks; `captured(serial, w, h, pitch, format, fd)`
answers.

**Push, not request/reply.** The shim has no synchronous Wayland request: every sync
answer it gives comes from state the compositor *pushes*. A capture keeps that shape —
the shim asks for a region and returns the most recent bitmap it was sent, so the
magnifier sees the previous frame. At one refresh interval that is invisible, and
blocking the UI thread on a round trip is the one thing this architecture deliberately
avoids.

**The capture comes from the frame that is on screen.** The first design was to render
the scene offscreen into a swapchain of our own. That does not work here: wlroots does
not export `wlr_swapchain_create`/`acquire` (they are internal to its own capture
implementations), and the visible frame's buffer is a DMA-BUF on a GL/DRM session, so
it cannot simply be mapped. Instead the compositor answers on the next frame it
commits: `output_commit` already fires with the state carrying the presented
`wlr_buffer`, so the request is queued and served there — `wlr_texture_from_buffer` +
`wlr_texture_read_pixels` into a `Gfx::Bitmap`, which works for DMA-BUF and SHM alike.
This reads exactly what the user sees, leaves the visible frame untouched, needs no
swapchain, and costs one refresh interval — which the push model already accepts. A
request is queued and answered by the next committed frame, so the request also
schedules one: on a static screen (which is exactly when `shot` runs) nothing would
otherwise repaint and the caller's timeout would expire. A pending request is dropped
if its manager resource goes away. `scripts/run-libgui-capture-test.sh` captures a
static window and covers the scheduling; `run-magnifier-test.sh` covers the
continuously repainting app.

**The display link is paced by the window surface.** SerenityOS drives
`DisplayLink` from the window server's frame loop. Here the shim arms one
`wl_surface_frame` callback on the most recently presented window while a link is
enabled, and re-arms it after each callback; the callback becomes
`async_display_link_notification()` to the app. A surface the compositor renders
receives `frame_done` every refresh, and the app's repaint in response is the damage
that keeps it coming. The first connection owns the hook, as with host settings, and
its destructor clears it.

**Order of work, as built:** compositor region capture from the committed frame →
the protocol request and event (mirrored in the framework's copy of the XML) → the
shim's cache, the two stub overrides and the display link → `run-magnifier-test.sh`,
which asserts the window maps, that *more than one* capture is served, that the
capture is not empty, and that the app stays up.

**Still true from the original plan:** the magnifier also has to be usable without
the pointer leaving it, i.e. the region it covers must not steal clicks. The pointer
stays where it is; the magnifier's own "lock location" mode is the app's job.

## 4. AT-SPI

**Done.** The widget tree is published over a separate `LibAccessibility` library;
LibGUI only builds the snapshot and receives change notifications. The Linux
`dbus-1` backend publishes `Accessible`, `Component`, `Action`, `Value`,
`Selection`, `Table`, `Text` and `EditableText`, and emits `StateChanged`,
`NameChanged` and `TextChanged` under `org.a11y.atspi.Event.Object`. The
transport is the reference `dbus-1` library. The session discovers the standard D-Bus-activated `org.a11y.Bus`
(at-spi2-core) and exports its address to every client before starting the
services and the compositor (`scripts/sde-accessibility.sh`), so a real login
gets accessibility without extra setup. An `AT_SPI_BUS_ADDRESS` already in the
environment wins, and `SDE_ACCESSIBILITY=0` opts out; with no bus, no surface
starts and applications behave exactly as before.

`Value` covers sliders, scroll bars and progress bars (`GetCurrentValue`,
`GetMinimumValue`, `GetMaximumValue`, `GetMinimumIncrement`, `SetCurrentValue`).
`Selection` covers tab widgets and list/tree/table rows. `ListView`,
`TreeView` and `TableView` publish model-backed child nodes, and `Table` exposes
rows, columns, cell access and row/column selection. Adjacent label/input pairs
are exposed as `label-for` / `labelled-by`; `NameChanged` announces dynamic
labels and buttons (the live-region path). Widget roles use the unqualified
`class_name()` (`"Button"`, `"Label"`, ...), as LibGUI generates it — the old
`"GUI::Button"` strings all fell back to `Panel`.

### Wayland keys and the pointer: `org.freedesktop.a11y.Manager`

A Wayland client only sees keys typed into its own windows, so a screen reader
cannot receive its own keybindings. The compositor therefore serves the
session-bus object at-spi2-core builds its input device from:

* `org.freedesktop.a11y.KeyboardMonitor` (`GrabKeyboard`, `UngrabKeyboard`,
  `WatchKeyboard`, `UnwatchKeyboard`, `SetKeyGrabs`, and the `KeyEvent` signal);
* `org.freedesktop.a11y.PointerLocator` (`QueryPointer` and
  `PointerPositionChanged`), which Orca uses for mouse review. Serving only the
  keyboard half makes libatspi give up on the device entirely, so both are
  implemented.

Only the owner of the well-known name `org.gnome.Orca.KeyboardMonitor` may call
the methods (the rule GNOME uses). Watched keys are reported and still handled
normally; grabbed keys are reported to the screen reader and not delivered to
the app or the compositor's shortcuts. The monitor stands aside while the
session is locked, and the virtual-terminal switch keys can never be grabbed.
The compositor and `LibAccessibility` both use the reference `dbus-1` library
(the latter through a small sd-bus-compatible shim), so neither adds a
libsystemd dependency; `scripts/run-a11y-keyboard-monitor-test.sh` drives a fake
Orca on a private session bus and asserts watching, grabbing, access control and
`QueryPointer`.

The implementation lives in:
* `LibAccessibility` (framework) — the node model and Linux AT-SPI transport;
  `Linux/SdBusCompat.*` is the small sd-bus-compatible layer over `dbus-1`.
* `GUI::AccessibilityServer` (LibGUI) — widget-tree snapshot, roles, model-backed
  rows/cells, actions, value/selection relations and event hooks.
* `scripts/sde-accessibility.sh` — the session's bus discovery/export.
* `scripts/run-atspi-test.sh` — headless walk of a window containing a label,
  button, editor, slider, tab widget, table and a labelled text field; asserts
  roles, extents, `Value`, `Selection`, `Table`, relations, `Text`, `Action`,
  `EditableText`, `StateChanged`, `NameChanged` and `TextChanged`.
* `scripts/run-accessibility-env-test.sh` — discovery, parsing, export and the
  no-bus/opt-out paths.

See [`30-at-spi.md`](30-at-spi.md) for the interface/object mapping.

## Order

1. Sticky keys: done.
2. High contrast: done.
3. Magnifier: done.
4. AT-SPI: done (tree, events, actions, Value/Selection/Table, relations and text interfaces).

## Testing notes

Everything here is assertable headless, which is the constraint the rest of R5
already works under: input features through `Tools/virtual-input-test.c`, theme and
mode features by reading the broker file and the compositor's own logs, and AT-SPI
over D-Bus. None of them needs a real display, a session, or an assistive
technology installed.

## The PDF guide

[`SDE-Accessibility-Guide.pdf`](SDE-Accessibility-Guide.pdf) is the
user-facing version of this document and [`30-at-spi.md`](30-at-spi.md). It is
generated by [`tools/make-accessibility-guide.py`](tools/make-accessibility-guide.py);
that script needs ReportLab (`python3 -m venv /tmp/pdfvenv && /tmp/pdfvenv/bin/pip
install reportlab`, then run it). The guide is committed because the README
links it.
