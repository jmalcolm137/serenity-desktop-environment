# Host Toolkit Theming (GTK 3, GTK 4, Qt 6 & KDE)

**Status:** Implemented · **Date:** 2026-12-21
**Related:** [`14-r4.4-config.md`](14-r4.4-config.md) §10 ·
[`15-xdg-desktop-portal-serenity.md`](15-xdg-desktop-portal-serenity.md) ·
[`10-font-parity-decision.md`](10-font-parity-decision.md) ·
[`03-engineering-conventions.md`](03-engineering-conventions.md)

## 1. Goal

An SDE user should not see three different desktops depending on which toolkit
an application uses. The selected SerenityOS theme (and the session font and
cursor brokers) is translated into the native configuration GTK 3, GTK 4
(including libadwaita), Qt 6 and KDE Frameworks applications read. A theme,
font or cursor change regenerates those files live; running Qt applications
also receive the palette change immediately.

The source of truth remains the compositor's existing channels:

- `$XDG_RUNTIME_DIR/sde-theme` — the active theme path (and the high-contrast
  override),
- `$XDG_RUNTIME_DIR/sde-fonts` — default / fixed-width / window-title font
  queries,
- `$SDE_STATE_DIR/cursor.ini` — cursor theme and size,
- `$SDE_STATE_DIR/WindowServer.ini` — `[Theme]`, `[Fonts]` and
  `[Accessibility] HighContrast`.

`Tools/sde-theme-export/` reads those inputs through the same LibGfx
`load_system_theme()` palette loader the compositor uses (so colors inherited
from a theme's `Paths ColorScheme=` resolve identically) and writes the
toolkit-facing files:

```
$XDG_DATA_HOME/themes/SDE/gtk-3.0/{gtk.css,gtk-dark.css}
$XDG_DATA_HOME/themes/SDE/gtk-4.0/{gtk.css,gtk-dark.css}
$XDG_DATA_HOME/themes/SDE/index.theme
$XDG_CONFIG_HOME/gtk-3.0/{settings.ini,gtk.css}
$XDG_CONFIG_HOME/gtk-4.0/{settings.ini,gtk.css}
$XDG_CONFIG_HOME/glib-2.0/settings/keyfile
$XDG_DATA_HOME/color-schemes/SDE.colors
$XDG_CONFIG_HOME/kdeglobals
$XDG_CONFIG_HOME/sde/toolkit-theme.ini
$XDG_CONFIG_HOME/sde/fonts.conf
```

All writes are atomic; existing user files are updated in place: only the
managed keys in `settings.ini`, the GSettings keyfile and `kdeglobals`, plus the
marker-delimited block in the user `gtk.css`, are replaced. Comments and
unmanaged keys survive.

## 2. GTK 3 and GTK 4

The generated CSS imports the built-in Adwaita (GTK 3) or Default (GTK 4)
stylesheet for complete widget geometry and overlays the SDE palette and widget
rules:

- **Surfaces:** `Window`/`WindowText` for windows, `Base`/`BaseText` for views
  and entries, `Button`/`ButtonText` for buttons.
- **Selection and focus:** `Selection`/`SelectionText`, `MenuSelection` for
  menus, `MenuBase`/`MenuBaseText` for menus, `Tooltip`/`TooltipText` for
  tooltips, `Link`/`VisitedLink`.
- **Classic detail:** `ThreedShadow1`/`ThreedShadow2`/`ThreedHighlight` give
  the 1px classic borders and bevels; `BorderRadius` from the theme metrics is
  honored.
- **SDE titlebars:** client-side `headerbar`/`.titlebar` widgets use the theme's
  `ActiveWindowBorder1` → `ActiveWindowBorder2` gradient, title colour, shadow
  and stripes palette (and the inactive equivalents when unfocused), so CSD apps
  sit beside SDE's compositor-drawn frames.
- **libadwaita names:** `window_bg_color`, `view_bg_color`, `accent_color`,
  `headerbar_*`, `card_*`, `popover_*`, `sidebar_*` and the semantic
  destructive/success/warning/error names are defined too. The user-level
  `$XDG_CONFIG_HOME/gtk-4.0/gtk.css` carries the same block so libadwaita apps
  (which ignore named GTK themes) follow the SDE palette.

`settings.ini` selects `gtk-theme-name=SDE`, the dark preference from the
theme's `IsDark` flag, the portable SDE font, icon theme and cursor
theme/size. In addition, `sde-theme-export` writes the GNOME desktop-interface
keys to GLib's keyfile backend (`$XDG_CONFIG_HOME/glib-2.0/settings/keyfile`)
and the session exports `GSETTINGS_BACKEND=keyfile`: GTK 3.24.52 and
libadwaita/GTK 4 consult those GSettings keys for `gtk-theme`, `font-name`,
`monospace-font-name`, `icon-theme`, `cursor-theme`, `cursor-size` and
`color-scheme`, so all of them agree.

### Icon theme and cursor

The icon theme is `SDE_ICON_THEME` when set, otherwise the first installed of
`Adwaita`, `breeze` and `hicolor`. The cursor name comes from `cursor.ini` with
the compositor's `Default` → `SerenityOS` and `Dark` → `SerenityOS-Dark`
mapping, and GTK's cursor size is the same value.

## 3. Qt 6 and KDE Frameworks

Qt 6 includes its KDE platform theme (`QKdeTheme`) on Wayland and XCB. The
session sets:

```sh
QT_QPA_PLATFORMTHEME=kde
KDE_SESSION_VERSION=6
QT_STYLE_OVERRIDE=Fusion
```

and exports a full KDE colour scheme:

- `$XDG_DATA_HOME/color-schemes/SDE.colors` — a regular KDE `.colors` scheme
  with `[Colors:Window]`, `[Colors:View]`, `[Colors:Button]`,
  `[Colors:Selection]`, `[Colors:Tooltip]`, `[Colors:Header]`,
  `[Colors:Complementary]` and the disabled/inactive effect definitions.
- `$XDG_CONFIG_HOME/kdeglobals` — `ColorScheme=SDE`, the same `[Colors:*]`
  groups (what `QKdeTheme` and KColorScheme read), the SDE font/fixed/menu/toolbar
  fonts, `[KDE] widgetStyle=Fusion`, `[Icons] Theme`, `[Mouse]` cursor theme and
  size, and `[WM]` titlebar colours.

Qt Widgets therefore receives the exact SDE palette (window, base, button,
selection, tooltip, links, disabled text), Fusion geometry and the SDE font.
KDE Frameworks applications read the same `kdeglobals`/`.colors` scheme for
their palettes, icons and decorations.

### Live updates

In `--watch` mode the daemon coalesces broker/config/theme changes and rewrites
the generated files. It also emits the standard
`org.freedesktop.portal.Settings.SettingChanged` signal at
`/org/freedesktop/portal/desktop` for the namespaces Qt's `QDBusListener`
watches (`org.kde.kdeglobals.General` `ColorScheme` and
`org.kde.kdeglobals.KDE` `widgetStyle`). A running Qt application refreshes its
palette/fonts immediately; `scripts/run-toolkit-theme-test.sh` proves this with a
real Qt 6 client staying open across a theme switch.

GTK 3/4 read the generated configuration at startup; a newly launched GTK app
always uses the current theme. `org.freedesktop.portal.Settings` continues to
publish `color-scheme`, `accent-color` and `contrast` live for libadwaita/GTK
apps that listen to the portal.

## 4. Fonts

SerenityOS's default faces (`Katica`, `Csilla`, the other `.font` bitmap
families) are Serenity-only bitmap formats that Pango and Qt cannot load. The
exporter maps them to the SDE's bundled scalable faces:

| SDE bitmap family | Portable face |
|---|---|
| Katica, Ataraxia, Cathode, ComicBook, Liza, Marieta, Pebbleton, Roman, Satori, Source, Tengchah, Tiny, Tinier | `SerenitySans` |
| Csilla, LucidityMono, SatoriMono | `Liberation Mono` |
| CJKBiáng | `SerenitySans` |

Any system family chosen in Display Settings passes through unchanged. Because
SerenityOS specifies font sizes at 72 DPI (1 pt == 1 px) while Pango and Qt on
Wayland render at 96 DPI, `sde-theme-export` converts Serenity point sizes to
96-DPI points (`round(size * 72 / 96)`, e.g. `10` → `8`, `12` → `9`) so GTK and
Qt text matches native SDE proportions. The exporter writes
`$XDG_CONFIG_HOME/sde/fonts.conf` including `/etc/fonts/fonts.conf` plus
`$SERENITY_RES_ROOT/fonts`, and the session exports `FONTCONFIG_FILE` (unless
the user already set one), so `SerenitySans` and the bundled Liberation faces
resolve in fontconfig, Pango and Qt. The original requested family is recorded
in `toolkit-theme.ini` for diagnostics.

## 5. Session integration and seams

`scripts/sde-toolkit-env.sh` is sourced by `start-sde-session.sh`,
`start-sde-nested.sh` and the supervisor `sde-session.sh`:

- `sde_export_toolkit_theme` runs `sde-theme-export --sync` before the shell or
  services start (resolved from `SDE_THEME_EXPORT_BIN`, `build/tools` in a
  checkout, or the installed `bin/`).
- `sde_export_toolkit_environment` exports `GTK_THEME=SDE`,
  `QT_QPA_PLATFORMTHEME=kde`, `KDE_SESSION_VERSION=6`,
  `QT_STYLE_OVERRIDE=Fusion`, `GSETTINGS_BACKEND=keyfile`, and `FONTCONFIG_FILE`
  when the generated fontconfig exists. Existing user values are respected.
- The supervisor runs `sde-theme-export --watch --quiet` for the session and
  stops it on exit. `SDE_SESSION_THEME_EXPORT=0` disables that watcher (the
  one-shot sync and environment still run; `sde-theme-export --sync` can be run
  manually).
- `sde-session.sh` includes the toolkit variables in the D-Bus/systemd
  activation environment, so session-bus-activated portals and services launched
  outside the compositor see the same toolkit configuration.

## 6. Verification

`scripts/run-toolkit-theme-test.sh` (fast tier) is hermetic and covers:

1. **Light export:** Redmond 2000 + font/cursor brokers produce the expected
   GTK 3/4 CSS, GSettings keyfile, KDE scheme/kdeglobals and state; existing
   user CSS/INI comments and unmanaged keys survive; a repeated sync is
   idempotent.
2. **Live watcher:** switching the broker to Dark regenerates the files; forcing
   `[Accessibility] HighContrast=true` switches the exported palette to
   Contrast; turning it off returns to the broker theme.
3. **Real toolkit clients:** a GTK 3 probe, a GTK 4 probe and a Qt 6 widget
   report the SDE Dark palette, `SerenitySans 12` font, selection/tooltip/link
   colours, cursor and icon theme. Screenshots of the rendered GTK 3 and Qt 6
   windows contain the SDE Dark window background (`#323232` in 70k+ pixels).
4. **Live Qt:** a running Qt 6 client receives the palette change when the
   broker switches back to Redmond 2000 (`window=#d4d0c8`, `base=#ffffff`).

The package pin tests (`run-release-pins-test.sh`, `run-install-layout-test.sh`)
cover the installed `sde-theme-export` binary and runtime script.
