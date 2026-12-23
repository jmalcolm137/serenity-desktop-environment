#!/usr/bin/env bash
# ci-tier: fast
# Host-toolkit theming (docs/40-toolkit-theming.md):
#   (A) sde-theme-export translates the active SDE theme, font broker and cursor
#       into GTK 3/GTK 4 CSS + settings.ini + GSettings keyfile, KDE/Qt colours
#       and the toolkit-theme state; user CSS/INI content outside managed keys
#       survives.
#   (B) --watch regenerates those files live when the theme broker changes and
#       when HighContrast forces the Contrast palette.
#   (C) real GTK 3, GTK 4 and Qt 6 clients read the generated configuration and
#       report the SDE palette/font under a headless SDE compositor; screenshots
#       show the SDE window colour in the rendered client.
#   (D) a running Qt application receives the live palette change signal when
#       the SDE theme switches.
set -euo pipefail

SDE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$SDE_ROOT/scripts/lib/test-env.sh"
. "$SDE_ROOT/scripts/lib/testlib.sh"
sde_test_init toolkit-theme
sde_test_export_roots
sde_test_private_runtime_dir
sde_test_build WindowServer sde-tools

EXPORT="$SDE_ROOT/build/tools/sde-theme-export"
SHOT="$SDE_ROOT/build/tools/sde-screenshot"
LIGHT="$SERENITY/Base/res/themes/Redmond 2000.ini"
DARK="$SERENITY/Base/res/themes/Dark.ini"
CONTRAST="$SERENITY/Base/res/themes/Contrast.ini"
for theme in "$LIGHT" "$DARK" "$CONTRAST"; do
    [[ -f "$theme" ]] || { echo "SKIP: SerenityOS themes not found under $SERENITY/Base/res/themes"; exit 0; }
done

mkdir -p "$RUNTIME/config" "$RUNTIME/data" "$RUNTIME/cache" "$RUNTIME/home"
export XDG_CONFIG_HOME="$RUNTIME/config"
export XDG_DATA_HOME="$RUNTIME/data"
export XDG_CACHE_HOME="$RUNTIME/cache"
export HOME="$RUNTIME/home"

WATCH_PID=""
DBUS_PID=""
sde_test_cleanup_extra() {
    [[ -n "$WATCH_PID" ]] && kill "$WATCH_PID" 2>/dev/null || true
    [[ -n "$DBUS_PID" ]] && kill "$DBUS_PID" 2>/dev/null || true
    return 0
}

check_fixed() {
    local file="$1" needle="$2" description="$3"
    if grep -qF "$needle" "$file" 2>/dev/null; then
        echo "  ok: $description"
    else
        echo "  FAIL: $description ($file lacks '$needle')"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
}

check_count() {
    local file="$1" needle="$2" expected="$3" description="$4"
    local count
    count="$(grep -cF "$needle" "$file" 2>/dev/null || true)"
    if [[ "$count" == "$expected" ]]; then
        echo "  ok: $description"
    else
        echo "  FAIL: $description (expected $expected occurrence(s), found $count)"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
}

wait_contains() {
    local file="$1" needle="$2" tries="${3:-50}"
    for _ in $(seq 1 "$tries"); do
        grep -qF "$needle" "$file" 2>/dev/null && return 0
        sleep 0.1
    done
    return 1
}

ppm_count_color() {
    python3 - "$1" "$2" <<'PY'
import sys
path, color = sys.argv[1], sys.argv[2].lstrip("#")
target = bytes.fromhex(color)
data = open(path, "rb").read()
i = 0
tokens = []
while len(tokens) < 4:
    while data[i : i + 1] in b" \t\r\n":
        i += 1
    if data[i : i + 1] == b"#":
        while data[i : i + 1] not in b"\r\n":
            i += 1
        continue
    j = i
    while data[j : j + 1] not in b" \t\r\n":
        j += 1
    tokens.append(data[i:j])
    i = j
if tokens[0] != b"P6":
    raise SystemExit("not a P6 PPM")
while data[i : i + 1] in b" \t\r\n":
    i += 1
pixels = data[i:]
print(sum(1 for k in range(0, len(pixels) - 2, 3) if pixels[k : k + 3] == target))
PY
}

# Optional private session bus so running Qt applications can receive the live
# refresh signal. Without dbus-daemon the file-generation phases still run.
if command -v dbus-daemon >/dev/null 2>&1; then
    info="$(dbus-daemon --session --fork --print-address=1 --print-pid=1)"
    DBUS_ADDRESS="$(sed -n '1p' <<<"$info")"
    DBUS_PID="$(sed -n '2p' <<<"$info")"
    export DBUS_SESSION_BUS_ADDRESS="$DBUS_ADDRESS"
fi

# Seed pre-existing user configuration with comments and keys the exporter must
# preserve while updating only the SDE-managed appearance keys.
mkdir -p "$XDG_CONFIG_HOME/gtk-3.0"
printf '%s\n' '/* user custom rule */' '.keep-me { color: #123456; }' > "$XDG_CONFIG_HOME/gtk-3.0/gtk.css"
cat > "$XDG_CONFIG_HOME/gtk-3.0/settings.ini" <<'INI'
[Settings]
gtk-decoration-layout=menu:
INI
cat > "$XDG_CONFIG_HOME/kdeglobals" <<'INI'
# user comment
[General]
Foo=bar
font=OldFont,9,-1,5,400,0,0,0,0,0,0,0,0,0,0,1,,0,0
[Colors:Window]
BackgroundNormal=1,2,3
CustomKey=keep
INI
cat > "$RUNTIME/cursor.ini" <<'INI'
[Cursor]
Theme=Adwaita
Size=32
INI
printf '%s\n' "$LIGHT" > "$XDG_RUNTIME_DIR/sde-theme"
printf '%s\n' 'SerenitySans 12 400 0' 'Csilla 10 400 0' 'SerenitySans 12 700 0' > "$XDG_RUNTIME_DIR/sde-fonts"

echo "=== (A) export the active SDE theme ==="
"$EXPORT" --sync > "$RUNTIME/sync-light.log" 2>&1
check_fixed "$RUNTIME/sync-light.log" "exported theme 'Redmond 2000'" "the light theme is reported as exported"

GTK3_SETTINGS="$XDG_CONFIG_HOME/gtk-3.0/settings.ini"
GTK4_SETTINGS="$XDG_CONFIG_HOME/gtk-4.0/settings.ini"
GTK3_CSS="$XDG_DATA_HOME/themes/SDE/gtk-3.0/gtk.css"
GTK4_CSS="$XDG_DATA_HOME/themes/SDE/gtk-4.0/gtk.css"
GTK3_USER_CSS="$XDG_CONFIG_HOME/gtk-3.0/gtk.css"
GSETTINGS="$XDG_CONFIG_HOME/glib-2.0/settings/keyfile"
KDEGLOBALS="$XDG_CONFIG_HOME/kdeglobals"
KDE_SCHEME="$XDG_DATA_HOME/color-schemes/SDE.colors"
TOOLKIT_STATE="$XDG_CONFIG_HOME/sde/toolkit-theme.ini"
FONTS_CONF="$XDG_CONFIG_HOME/sde/fonts.conf"

check_fixed "$GTK3_SETTINGS" "gtk-theme-name=SDE" "GTK 3 selects the SDE theme"
check_fixed "$GTK3_SETTINGS" "gtk-application-prefer-dark-theme=false" "GTK 3 light preference"
check_fixed "$GTK3_SETTINGS" "gtk-font-name=SerenitySans 9" "GTK 3 uses the SDE font broker (96 DPI scaled)"
check_fixed "$GTK3_SETTINGS" "gtk-icon-theme-name=Adwaita" "GTK 3 picks the available icon theme"
check_fixed "$GTK3_SETTINGS" "gtk-cursor-theme-name=Adwaita" "GTK 3 applies the cursor broker theme"
check_fixed "$GTK3_SETTINGS" "gtk-cursor-theme-size=32" "GTK 3 applies the cursor broker size"
check_fixed "$GTK3_SETTINGS" "gtk-decoration-layout=menu:" "GTK 3 keeps the user's unmanaged setting"
check_count "$GTK3_SETTINGS" "gtk-theme-name=" 1 "GTK 3 settings.ini has no duplicate managed key"
check_fixed "$GTK4_SETTINGS" "gtk-font-name=SerenitySans 9" "GTK 4 uses the SDE font broker (96 DPI scaled)"
check_fixed "$GTK4_SETTINGS" "gtk-decoration-layout=menu:minimize,maximize,close" "GTK 4 defaults to SDE window controls when unset"

check_fixed "$GTK3_CSS" '@import url("resource:///org/gtk/libgtk/theme/Adwaita/gtk-contained.css");' "GTK 3 theme extends Adwaita"
check_fixed "$GTK3_CSS" "@define-color theme_bg_color #d4d0c8;" "GTK 3 window colour follows the SDE theme"
check_fixed "$GTK3_CSS" "@define-color theme_selected_bg_color #1a3584;" "GTK 3 selection colour follows the SDE theme"
check_fixed "$GTK3_CSS" "@define-color theme_button_bg_color #d4d0c8;" "GTK 3 button colour follows the SDE theme"
check_fixed "$GTK3_CSS" "@define-color theme_menu_bg_color #ffffff;" "GTK 3 menu colour follows the SDE theme"
check_fixed "$GTK3_CSS" "@define-color theme_tooltip_bg_color #ffffe1;" "GTK 3 tooltip colour follows the SDE theme"
check_fixed "$GTK4_CSS" '@import url("resource:///org/gtk/libgtk/theme/Default/Default-light.css");' "GTK 4 light theme uses the Default light base"
check_fixed "$GTK4_CSS" "@define-color window_bg_color #d4d0c8;" "GTK 4/libadwaita window colour follows the SDE theme"
check_fixed "$GTK4_CSS" "@define-color accent_color #4a6eab;" "GTK 4/libadwaita accent follows the SDE theme"
check_fixed "$GTK3_CSS" "linear-gradient(to right, @theme_title_gradient_start, @theme_title_gradient_end)" "GTK 3 titlebar uses the horizontal SDE gradient"
check_fixed "$GTK3_CSS" "headerbar button.titlebutton" "GTK 3 styles square SDE titlebar buttons"
check_fixed "$GTK3_USER_CSS" ".keep-me { color: #123456; }" "user GTK CSS outside the managed block is preserved"
check_fixed "$GTK3_USER_CSS" "/* SDE theme begin" "user GTK CSS contains the managed SDE block"
check_fixed "$GTK3_USER_CSS" "@define-color theme_bg_color #d4d0c8;" "user GTK CSS also carries the SDE palette"

check_fixed "$GSETTINGS" "gtk-theme='SDE'" "GSettings keyfile selects SDE for GTK 3.24"
check_fixed "$GSETTINGS" "font-name='SerenitySans 9'" "GSettings keyfile carries the scaled font"
check_fixed "$GSETTINGS" "button-layout='menu:minimize,maximize,close'" "GSettings keyfile sets SDE window buttons"
check_fixed "$GSETTINGS" "icon-theme='Adwaita'" "GSettings keyfile carries the icon theme"
check_fixed "$GSETTINGS" "cursor-theme='Adwaita'" "GSettings keyfile carries the cursor theme"
check_fixed "$GSETTINGS" "cursor-size=32" "GSettings keyfile carries the cursor size"
check_fixed "$GSETTINGS" "color-scheme='default'" "GSettings keyfile reports the light preference"

check_fixed "$KDEGLOBALS" "# user comment" "user kdeglobals comments are preserved"
check_fixed "$KDEGLOBALS" "Foo=bar" "unmanaged kdeglobals keys are preserved"
check_fixed "$KDEGLOBALS" "ColorScheme=SDE" "kdeglobals selects the SDE colour scheme"
check_fixed "$KDEGLOBALS" "font=SerenitySans,9,-1,5,400," "kdeglobals carries the 96-DPI scaled SDE font (not the old user font)"
check_fixed "$KDEGLOBALS" "fixed=Liberation Mono,8,-1,5,400," "kdeglobals maps the bitmap fixed font to a portable face"
check_fixed "$KDEGLOBALS" "widgetStyle=Fusion" "kdeglobals uses the Fusion widget style"
check_fixed "$KDEGLOBALS" "CustomKey=keep" "user keys in a managed kdeglobals section are preserved"
check_fixed "$KDE_SCHEME" "BackgroundNormal=212,208,200" "SDE.colors has the theme window background"
check_fixed "$KDE_SCHEME" "BackgroundNormal=26,53,132" "SDE.colors has the theme selection colour"
check_fixed "$TOOLKIT_STATE" "Name=Redmond 2000" "toolkit-theme state names the active theme"
check_fixed "$TOOLKIT_STATE" "IsDark=false" "toolkit-theme state records the light scheme"
check_fixed "$TOOLKIT_STATE" "DefaultFamily=SerenitySans" "toolkit-theme state records the portable default font"
check_fixed "$TOOLKIT_STATE" "FixedFamily=Liberation Mono" "toolkit-theme state records the portable fixed font"
check_fixed "$TOOLKIT_STATE" "Size=32" "toolkit-theme state records the cursor size"
check_fixed "$FONTS_CONF" "$SERENITY_RES_ROOT/fonts" "fontconfig is pointed at the SDE resource fonts"
check_fixed "$FONTS_CONF" "$XDG_CACHE_HOME/fontconfig" "fontconfig cache lives in the user cache directory"

# Verify section-relative updates did not leave the old values in place.
if grep -qF "BackgroundNormal=1,2,3" "$KDEGLOBALS"; then
    echo "  FAIL: old kdeglobals colour value was not replaced"
    SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
else
    echo "  ok: old kdeglobals colour value was replaced"
fi
# A second sync reports up to date and does not duplicate keys.
"$EXPORT" --sync > "$RUNTIME/sync-again.log" 2>&1
check_fixed "$RUNTIME/sync-again.log" "up to date" "a repeated export is idempotent"
check_count "$KDEGLOBALS" "ColorScheme=SDE" 1 "kdeglobals has no duplicate ColorScheme key"

echo "=== (B) live switch to Dark, then HighContrast, through the watcher ==="
"$EXPORT" --watch --quiet > "$RUNTIME/watch.log" 2>&1 &
WATCH_PID=$!
sleep 0.4
printf '%s\n' "$DARK" > "$XDG_RUNTIME_DIR/sde-theme"
if wait_contains "$GTK4_CSS" "window_bg_color #323232" 60; then
    echo "  ok: the watcher regenerated the GTK CSS for the Dark theme"
else
    echo "  FAIL: the watcher did not regenerate the GTK CSS for the Dark theme"
    SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
fi
check_fixed "$GTK4_CSS" '@import url("resource:///org/gtk/libgtk/theme/Default/Default-dark.css");' "GTK 4 switches to the Default dark base"
check_fixed "$GTK3_SETTINGS" "gtk-application-prefer-dark-theme=true" "GTK 3 switches to the dark preference"
check_fixed "$GSETTINGS" "color-scheme='prefer-dark'" "GSettings reports prefer-dark"
check_fixed "$KDE_SCHEME" "BackgroundNormal=50,50,50" "SDE.colors updated to the Dark window background"
check_fixed "$KDE_SCHEME" "BackgroundNormal=20,20,26" "SDE.colors updated to the Dark selection colour"
check_fixed "$TOOLKIT_STATE" "Name=Dark" "toolkit-theme state updated to Dark"
check_fixed "$TOOLKIT_STATE" "IsDark=true" "toolkit-theme state recorded the dark scheme"

# HighContrast forces the Contrast palette even with another theme in the broker.
cat > "$RUNTIME/WindowServer.ini" <<'INI'
[Accessibility]
HighContrast=true
INI
if wait_contains "$TOOLKIT_STATE" "Name=Contrast" 60; then
    echo "  ok: HighContrast forces the Contrast theme in the toolkit export"
else
    echo "  FAIL: HighContrast did not force the Contrast theme in the toolkit export"
    SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
fi
check_fixed "$GTK4_CSS" "window_bg_color #000000;" "Contrast palette sets the black window background"
check_fixed "$GTK4_CSS" "@define-color theme_selected_bg_color #00f9ff;" "Contrast palette sets the cyan selection"
cat > "$RUNTIME/WindowServer.ini" <<'INI'
[Accessibility]
HighContrast=false
INI
if wait_contains "$TOOLKIT_STATE" "Name=Dark" 60; then
    echo "  ok: turning HighContrast off returns to the broker theme"
else
    echo "  FAIL: turning HighContrast off did not return to the broker theme"
    SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
fi
check_fixed "$GTK4_CSS" "window_bg_color #323232;" "Dark palette restored after HighContrast off"

echo "=== (C) real GTK 3, GTK 4 and Qt 6 clients read the generated theme ==="
CC_BIN="${CC:-cc}"
CXX_BIN="${CXX:-c++}"
GTK3_PROBE=""
GTK4_PROBE=""
QT6_PROBE=""
if command -v "$CC_BIN" >/dev/null 2>&1 && pkg-config --exists gtk+-3.0; then
    GTK3_PROBE="$RUNTIME/gtk3-theme-probe"
    # shellcheck disable=SC2046
    "$CC_BIN" -O2 -Wno-deprecated-declarations $(pkg-config --cflags gtk+-3.0) \
        "$SDE_ROOT/Tools/testing/gtk3-theme-probe.c" $(pkg-config --libs gtk+-3.0) -o "$GTK3_PROBE" >/dev/null 2>&1 || GTK3_PROBE=""
fi
if command -v "$CC_BIN" >/dev/null 2>&1 && pkg-config --exists gtk4; then
    GTK4_PROBE="$RUNTIME/gtk4-theme-probe"
    # shellcheck disable=SC2046
    "$CC_BIN" -O2 -Wno-deprecated-declarations $(pkg-config --cflags gtk4) \
        "$SDE_ROOT/Tools/testing/gtk4-theme-probe.c" $(pkg-config --libs gtk4) -o "$GTK4_PROBE" >/dev/null 2>&1 || GTK4_PROBE=""
fi
if command -v "$CXX_BIN" >/dev/null 2>&1 && pkg-config --exists Qt6Widgets Qt6Gui Qt6Core; then
    QT6_PROBE="$RUNTIME/qt6-theme-probe"
    # shellcheck disable=SC2046
    "$CXX_BIN" -std=c++17 -O2 -fPIC $(pkg-config --cflags Qt6Widgets Qt6Gui Qt6Core) \
        "$SDE_ROOT/Tools/testing/qt6-theme-probe.cpp" $(pkg-config --libs Qt6Widgets Qt6Gui Qt6Core) -o "$QT6_PROBE" >/dev/null 2>&1 || QT6_PROBE=""
fi

run_probe() {
    local -a dbus_env=()
    [[ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]] && dbus_env=(DBUS_SESSION_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS")
    env -u DISPLAY \
        WAYLAND_DISPLAY="$SOCK" \
        XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
        XDG_CONFIG_HOME="$XDG_CONFIG_HOME" \
        XDG_DATA_HOME="$XDG_DATA_HOME" \
        XDG_CACHE_HOME="$XDG_CACHE_HOME" \
        HOME="$HOME" \
        XDG_CURRENT_DESKTOP=SDE \
        GDK_BACKEND=wayland \
        GTK_THEME=SDE \
        GSETTINGS_BACKEND=keyfile \
        FONTCONFIG_FILE="$FONTS_CONF" \
        QT_QPA_PLATFORM=wayland \
        QT_QPA_PLATFORMTHEME=kde \
        KDE_SESSION_VERSION=6 \
        QT_STYLE_OVERRIDE=Fusion \
        QT_NO_XDG_DESKTOP_PORTAL=1 \
        "${dbus_env[@]}" \
        "$@"
}

sde_test_compositor

if [[ -z "$GTK3_PROBE$GTK4_PROBE$QT6_PROBE" ]]; then
    echo "SKIP: no GTK/Qt development files are installed for the real-client probes"
    sde_test_finish
fi

if [[ -n "$GTK3_PROBE" ]]; then
    run_probe "$GTK3_PROBE" > "$RUNTIME/gtk3-probe.log" 2>&1
    check_fixed "$RUNTIME/gtk3-probe.log" "theme=SDE" "GTK 3 probe loaded the SDE theme"
    check_fixed "$RUNTIME/gtk3-probe.log" "font=SerenitySans 9" "GTK 3 probe loaded the SDE font"
    check_fixed "$RUNTIME/gtk3-probe.log" "icon=Adwaita" "GTK 3 probe loaded the icon theme"
    check_fixed "$RUNTIME/gtk3-probe.log" "cursor=Adwaita" "GTK 3 probe loaded the cursor theme"
    check_fixed "$RUNTIME/gtk3-probe.log" "cursor_size=32" "GTK 3 probe loaded the cursor size"
    check_fixed "$RUNTIME/gtk3-probe.log" "prefer_dark=1" "GTK 3 probe loaded the dark preference"
    check_fixed "$RUNTIME/gtk3-probe.log" "named_bg=#323232" "GTK 3 computed window background matches SDE Dark"
    check_fixed "$RUNTIME/gtk3-probe.log" "named_fg=#ffffff" "GTK 3 computed foreground matches SDE Dark"
    check_fixed "$RUNTIME/gtk3-probe.log" "named_selected_bg=#14141a" "GTK 3 computed selection matches SDE Dark"
    check_fixed "$RUNTIME/gtk3-probe.log" "named_button_bg=#555555" "GTK 3 computed button matches SDE Dark"
    check_fixed "$RUNTIME/gtk3-probe.log" "window_bg=#323232" "GTK 3 window widget background matches SDE Dark"
    check_fixed "$RUNTIME/gtk3-probe.log" "window_fg=#ffffff" "GTK 3 window widget foreground matches SDE Dark"
else
    echo "SKIP: GTK 3 development files are not installed"
fi

if [[ -n "$GTK4_PROBE" ]]; then
    run_probe "$GTK4_PROBE" > "$RUNTIME/gtk4-probe.log" 2>&1
    check_fixed "$RUNTIME/gtk4-probe.log" "theme=SDE" "GTK 4 probe loaded the SDE theme"
    check_fixed "$RUNTIME/gtk4-probe.log" "font=SerenitySans 9" "GTK 4 probe loaded the SDE font"
    check_fixed "$RUNTIME/gtk4-probe.log" "icon=Adwaita" "GTK 4 probe loaded the icon theme"
    check_fixed "$RUNTIME/gtk4-probe.log" "cursor=Adwaita" "GTK 4 probe loaded the cursor theme"
    check_fixed "$RUNTIME/gtk4-probe.log" "cursor_size=32" "GTK 4 probe loaded the cursor size"
    check_fixed "$RUNTIME/gtk4-probe.log" "prefer_dark=1" "GTK 4 probe loaded the dark preference"
    check_fixed "$RUNTIME/gtk4-probe.log" "named_bg=#323232" "GTK 4 named window background matches SDE Dark"
    check_fixed "$RUNTIME/gtk4-probe.log" "named_fg=#ffffff" "GTK 4 named foreground matches SDE Dark"
    check_fixed "$RUNTIME/gtk4-probe.log" "named_selected_bg=#14141a" "GTK 4 named selection matches SDE Dark"
    check_fixed "$RUNTIME/gtk4-probe.log" "named_button_bg=#555555" "GTK 4 named button matches SDE Dark"
    check_fixed "$RUNTIME/gtk4-probe.log" "window_fg=#ffffff" "GTK 4 widget foreground matches SDE Dark"
    check_fixed "$RUNTIME/gtk4-probe.log" "label_fg=#ffffff" "GTK 4 label foreground matches SDE Dark"
else
    echo "SKIP: GTK 4 development files are not installed"
fi

if [[ -n "$QT6_PROBE" ]]; then
    run_probe "$QT6_PROBE" > "$RUNTIME/qt6-probe.log" 2>&1
    check_fixed "$RUNTIME/qt6-probe.log" "style=fusion" "Qt 6 uses the Fusion style"
    check_fixed "$RUNTIME/qt6-probe.log" "scheme=2" "Qt 6 reports the dark colour scheme"
    check_fixed "$RUNTIME/qt6-probe.log" "window=#323232" "Qt 6 palette window matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "text=#ffffff" "Qt 6 palette text matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "base=#424242" "Qt 6 palette base matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "base_text=#ffffff" "Qt 6 palette base text matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "button=#555555" "Qt 6 palette button matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "button_text=#ffffff" "Qt 6 palette button text matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "highlight=#14141a" "Qt 6 palette highlight matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "highlight_text=#ffffff" "Qt 6 palette highlighted text matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "tooltip=#444444" "Qt 6 palette tooltip matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "tooltip_text=#ffffff" "Qt 6 palette tooltip text matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "link=#8888cc" "Qt 6 palette link matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "visited=#cc88cc" "Qt 6 palette visited link matches SDE Dark"
    check_fixed "$RUNTIME/qt6-probe.log" "font_family=SerenitySans" "Qt 6 resolved the SDE font family"

    echo "=== (D) screenshot the rendered Qt 6 client ==="
    run_probe "$QT6_PROBE" linger > "$RUNTIME/qt6-linger.log" 2>&1 &
    QL_PID=$!
    if wait_contains "$RUNTIME/qt6-linger.log" "ready=1" 40; then
        sleep 0.5
        WAYLAND_DISPLAY="$SOCK" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" "$SHOT" "$RUNTIME/qt6-dark.ppm" > "$RUNTIME/qt6-shot.log" 2>&1 || true
        if [[ -s "$RUNTIME/qt6-dark.ppm" ]]; then
            bg_pixels="$(ppm_count_color "$RUNTIME/qt6-dark.ppm" "#323232" 2>/dev/null || echo 0)"
            if [[ "$bg_pixels" -gt 5000 ]]; then
                echo "  ok: the Qt 6 window renders the SDE Dark background ($bg_pixels pixels)"
            else
                echo "  FAIL: the Qt 6 screenshot lacks the SDE Dark background ($bg_pixels pixels)"
                SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
            fi
        else
            echo "  FAIL: the Qt 6 screenshot was not captured"
            SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
        fi
    else
        echo "  FAIL: the Qt 6 linger probe did not become ready"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
    kill "$QL_PID" 2>/dev/null || true
    wait "$QL_PID" 2>/dev/null || true
fi

if [[ -n "$GTK3_PROBE" ]]; then
    echo "=== (D) screenshot the rendered GTK 3 client ==="
    run_probe "$GTK3_PROBE" linger > "$RUNTIME/gtk3-linger.log" 2>&1 &
    GL_PID=$!
    if wait_contains "$RUNTIME/gtk3-linger.log" "ready=1" 40; then
        sleep 0.5
        WAYLAND_DISPLAY="$SOCK" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" "$SHOT" "$RUNTIME/gtk3-dark.ppm" > "$RUNTIME/gtk3-shot.log" 2>&1 || true
        if [[ -s "$RUNTIME/gtk3-dark.ppm" ]]; then
            bg_pixels="$(ppm_count_color "$RUNTIME/gtk3-dark.ppm" "#323232" 2>/dev/null || echo 0)"
            if [[ "$bg_pixels" -gt 5000 ]]; then
                echo "  ok: the GTK 3 window renders the SDE Dark background ($bg_pixels pixels)"
            else
                echo "  FAIL: the GTK 3 screenshot lacks the SDE Dark background ($bg_pixels pixels)"
                SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
            fi
        else
            echo "  FAIL: the GTK 3 screenshot was not captured"
            SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
        fi
    else
        echo "  FAIL: the GTK 3 linger probe did not become ready"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 5))
    fi
    kill "$GL_PID" 2>/dev/null || true
    wait "$GL_PID" 2>/dev/null || true
fi

if [[ -n "$QT6_PROBE" && -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]]; then
    echo "=== (E) live Qt palette refresh on a theme switch ==="
    run_probe "$QT6_PROBE" --watch > "$RUNTIME/qt6-watch.log" 2>&1 &
    QW_PID=$!
    if wait_contains "$RUNTIME/qt6-watch.log" "ready=1" 40; then
        printf '%s\n' "$LIGHT" > "$XDG_RUNTIME_DIR/sde-theme"
        if wait_contains "$RUNTIME/qt6-watch.log" "changed window=#d4d0c8" 60; then
            echo "  ok: the running Qt application received the live palette change"
        else
            echo "  FAIL: the running Qt application did not receive the live palette change"
            SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
        fi
        check_fixed "$RUNTIME/qt6-watch.log" "base=#ffffff" "the live Qt palette also updated the base colour"
        check_fixed "$GSETTINGS" "color-scheme='default'" "the watcher updated the GSettings keyfile to light"
        check_fixed "$KDEGLOBALS" "BackgroundNormal=212,208,200" "the watcher updated kdeglobals to light"
    else
        echo "  FAIL: the Qt 6 watch probe did not become ready"
        SDE_TEST_FAILURES=$((SDE_TEST_FAILURES + 1))
    fi
    kill "$QW_PID" 2>/dev/null || true
    wait "$QW_PID" 2>/dev/null || true
else
    echo "SKIP: no session D-Bus available for the live Qt palette-refresh check"
fi

kill "$WATCH_PID" 2>/dev/null || true
wait "$WATCH_PID" 2>/dev/null || true
WATCH_PID=""
sde_test_stop_compositor
sde_test_finish
