/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// sde-theme-export — translate the active SerenityOS theme into native
// configurations for the host toolkits (GTK 3, GTK 4, Qt 6 and KDE).
//
// The compositor's theme broker ($XDG_RUNTIME_DIR/sde-theme), font broker
// ($XDG_RUNTIME_DIR/sde-fonts), cursor.ini and WindowServer.ini are the source
// of truth. This tool reads the same palette and writes:
//
//   $XDG_DATA_HOME/themes/SDE/gtk-3.0/{gtk.css,gtk-dark.css}
//   $XDG_DATA_HOME/themes/SDE/gtk-4.0/{gtk.css,gtk-dark.css}
//   $XDG_CONFIG_HOME/gtk-3.0/{settings.ini,gtk.css}
//   $XDG_CONFIG_HOME/gtk-4.0/{settings.ini,gtk.css}
//   $XDG_DATA_HOME/color-schemes/SDE.colors
//   $XDG_CONFIG_HOME/kdeglobals (only the managed appearance keys/sections)
//   $XDG_CONFIG_HOME/sde/{toolkit-theme.ini,fonts.conf}
//
// Existing user CSS/INI content outside the managed keys and CSS block is
// preserved. In --watch mode the files are regenerated live when the brokers,
// settings or theme file change, and the standard portal SettingChanged signal
// for the KDE platform-theme keys is emitted so running Qt applications refresh
// their palette.

#include <AK/Array.h>
#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/StringBuilder.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibCore/ArgsParser.h>
#include <LibCore/ConfigFile.h>
#include <LibCore/Directory.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/FileWatcher.h>
#include <LibCore/Timer.h>
#include <LibGfx/Palette.h>
#include <LibGfx/SystemTheme.h>
#include <LibMain/Main.h>
#include <LibXDG/BaseDirs.h>

#include <dbus/dbus.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

// --- Small file helpers -----------------------------------------------------

bool path_exists(ByteString const& path)
{
    struct stat status { };
    return ::stat(path.characters(), &status) == 0;
}

Optional<ByteString> read_file(ByteString const& path)
{
    auto file = Core::File::open(path, Core::File::OpenMode::Read);
    if (file.is_error())
        return { };
    auto contents = file.value()->read_until_eof();
    if (contents.is_error())
        return { };
    auto bytes = contents.release_value();
    return StringView { reinterpret_cast<char const*>(bytes.data()), bytes.size() }.to_byte_string();
}

ErrorOr<void> write_file_atomic(ByteString const& path, StringView contents)
{
    auto directory = LexicalPath(path).dirname().to_byte_string();
    TRY(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));
    auto temporary = ByteString::formatted("{}.sde-tmp.{}", path, getpid());
    auto file = TRY(Core::File::open(temporary, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    TRY(file->write_until_depleted(contents.bytes()));
    ::chmod(temporary.characters(), 0644);
    if (::rename(temporary.characters(), path.characters()) < 0) {
        auto error = errno;
        ::unlink(temporary.characters());
        return Error::from_errno(error);
    }
    return { };
}

ErrorOr<bool> write_file_if_changed(ByteString const& path, StringView contents)
{
    if (auto existing = read_file(path); existing.has_value() && existing->bytes() == contents.bytes())
        return false;
    TRY(write_file_atomic(path, contents));
    return true;
}

ByteString replace_all(ByteString text, StringView needle, ByteString const& replacement)
{
    if (needle.is_empty())
        return text;
    StringBuilder builder;
    size_t position = 0;
    while (position < text.length()) {
        auto remaining = StringView { text }.substring_view(position);
        auto found = remaining.find(needle);
        if (!found.has_value()) {
            builder.append(remaining);
            break;
        }
        builder.append(remaining.substring_view(0, found.value()));
        builder.append(replacement);
        position += found.value() + needle.length();
    }
    return builder.to_byte_string();
}

// --- INI updates (preserve comments and unmanaged keys) ---------------------

struct IniUpdate {
    ByteString section;
    ByteString key;
    ByteString value;
};

struct IniSection {
    ByteString name;
    ByteString header;
    Vector<ByteString> lines;
};

bool parse_ini_header(ByteString const& line, ByteString& name)
{
    auto trimmed = StringView { line }.trim_whitespace();
    if (trimmed.length() < 2 || !trimmed.starts_with('[') || !trimmed.ends_with(']'))
        return false;
    name = trimmed.substring_view(1, trimmed.length() - 2).trim_whitespace().to_byte_string();
    return !name.is_empty();
}

bool parse_ini_assignment(ByteString const& line, ByteString& key)
{
    auto trimmed = StringView { line }.trim_whitespace();
    if (trimmed.is_empty() || trimmed.starts_with('#') || trimmed.starts_with(';'))
        return false;
    auto equal = trimmed.find('=');
    if (!equal.has_value())
        return false;
    key = trimmed.substring_view(0, equal.value()).trim_whitespace().to_byte_string();
    return !key.is_empty();
}

ErrorOr<ByteString> apply_ini_updates(ByteString const& existing, Vector<IniUpdate> updates)
{
    Vector<ByteString> preamble;
    Vector<IniSection> sections;
    Vector<ByteString> lines;

    if (!existing.is_empty()) {
        auto view = StringView { existing };
        if (view.ends_with('\n'))
            view = view.substring_view(0, view.length() - 1);
        for (auto line : view.split_view('\n'))
            lines.append(line.to_byte_string());
    }

    IniSection* current = nullptr;
    for (auto& line : lines) {
        ByteString header_name;
        if (parse_ini_header(line, header_name)) {
            sections.append({ move(header_name), line, { } });
            current = &sections.last();
        } else if (current) {
            current->lines.append(move(line));
        } else {
            preamble.append(move(line));
        }
    }

    Vector<IniUpdate> pending = updates;
    for (auto& section : sections) {
        for (auto& line : section.lines) {
            ByteString key;
            if (!parse_ini_assignment(line, key))
                continue;
            for (size_t i = 0; i < pending.size(); ++i) {
                if (pending[i].section == section.name && pending[i].key == key) {
                    line = ByteString::formatted("{}={}", key, pending[i].value);
                    pending.remove(i);
                    break;
                }
            }
        }
    }

    for (auto& update : pending) {
        IniSection* section = nullptr;
        for (auto& candidate : sections) {
            if (candidate.name == update.section) {
                section = &candidate;
                break;
            }
        }
        if (!section) {
            if (!sections.is_empty() || !preamble.is_empty())
                sections.append({ ""sv, ""sv, { } });
            sections.append({ update.section, ByteString::formatted("[{}]", update.section), { } });
            section = &sections.last();
        }
        section->lines.append(ByteString::formatted("{}={}", update.key, update.value));
    }

    StringBuilder builder;
    for (auto const& line : preamble) {
        builder.append(line);
        builder.append('\n');
    }
    for (auto const& section : sections) {
        if (!section.header.is_empty()) {
            builder.append(section.header);
            builder.append('\n');
        }
        for (auto const& line : section.lines) {
            builder.append(line);
            builder.append('\n');
        }
    }
    return builder.to_byte_string();
}

ErrorOr<bool> update_ini_file(ByteString const& path, Vector<IniUpdate> const& updates)
{
    auto existing = read_file(path).value_or(ByteString { });
    auto updated = TRY(apply_ini_updates(existing, updates));
    return write_file_if_changed(path, updated);
}

// --- Theme / appearance resolution ------------------------------------------

struct FontSpec {
    ByteString family;
    ByteString requested_family;
    int size { 10 };
    int weight { 400 };
    int slope { 0 };

    bool italic() const { return slope != 0; }
};

struct Appearance {
    ByteString theme_name;
    ByteString theme_path;
    bool is_dark { false };
    NonnullRefPtr<Gfx::PaletteImpl> palette_impl;
    FontSpec default_font;
    FontSpec fixed_font;
    FontSpec title_font;
    ByteString cursor_theme;
    int cursor_size { 24 };
    ByteString icon_theme;
    int border_radius { 0 };

    Gfx::Palette palette() const { return Gfx::Palette { palette_impl }; }
    Gfx::Color color(Gfx::ColorRole role) const { return palette().color(role); }
};

ByteString resource_root()
{
    if (auto const* root = getenv("SERENITY_RES_ROOT"); root && *root)
        return ByteString { root };
    return ByteString { "/res"sv };
}

ByteString state_directory()
{
    return XDG::sde_config_dir();
}

ByteString toolkit_config_directory()
{
    return ByteString::formatted("{}/sde", XDG::config_home());
}

Optional<ByteString> config_value_in_file(ByteString const& path, StringView group, StringView key)
{
    auto config = Core::ConfigFile::open(path);
    if (config.is_error())
        return { };
    auto value = config.value()->read_entry(group, key);
    if (value.is_empty())
        return { };
    return value.trim_whitespace();
}

Optional<ByteString> state_config_value(StringView group, StringView key)
{
    if (auto value = config_value_in_file(ByteString::formatted("{}/WindowServer.ini", state_directory()), group, key); value.has_value())
        return value;
    auto defaults = ByteString::formatted("{}/../etc/WindowServer.ini", resource_root());
    if (path_exists(defaults))
        return config_value_in_file(defaults, group, key);
    return { };
}

Optional<bool> parse_bool(StringView value)
{
    auto lowered = value.trim_whitespace().to_lowercase_string();
    if (lowered == "true"sv || lowered == "1"sv || lowered == "yes"sv || lowered == "on"sv)
        return true;
    if (lowered == "false"sv || lowered == "0"sv || lowered == "no"sv || lowered == "off"sv)
        return false;
    return { };
}

Optional<ByteString> broker_first_line(ByteString const& path)
{
    auto contents = read_file(path);
    if (!contents.has_value())
        return { };
    auto view = StringView { contents.value() };
    auto newline = view.find('\n');
    auto line = newline.has_value() ? view.substring_view(0, newline.value()) : view;
    line = line.trim_whitespace();
    if (line.is_empty())
        return { };
    return line.to_byte_string();
}

bool high_contrast_enabled()
{
    auto value = state_config_value("Accessibility"sv, "HighContrast"sv);
    if (!value.has_value())
        return false;
    return parse_bool(value.value()).value_or(false);
}

ByteString resolve_theme_path(ByteString& resolved_name)
{
    auto root = resource_root();
    if (high_contrast_enabled()) {
        auto contrast = ByteString::formatted("{}/themes/Contrast.ini", root);
        if (path_exists(contrast)) {
            resolved_name = "Contrast"sv;
            return contrast;
        }
    }

    auto broker = ByteString::formatted("{}/sde-theme", XDG::runtime_dir());
    if (auto requested = broker_first_line(broker); requested.has_value() && path_exists(requested.value())) {
        resolved_name = LexicalPath(requested.value()).title();
        return requested.value();
    }

    if (auto configured = state_config_value("Theme"sv, "Path"sv); configured.has_value() && path_exists(configured.value())) {
        resolved_name = LexicalPath(configured.value()).title();
        return configured.value();
    }

    resolved_name = "Default"sv;
    return ByteString::formatted("{}/themes/Default.ini", root);
}

FontSpec parse_font_query(ByteString const& query)
{
    FontSpec result;
    result.family = query;
    result.requested_family = query;

    auto trimmed = StringView { query }.trim_whitespace();
    if (trimmed.is_empty()) {
        result.family = ""sv;
        return result;
    }

    Vector<StringView> tokens;
    for (auto token : trimmed.split_view(' ')) {
        if (!token.is_empty())
            tokens.append(token);
    }
    if (tokens.size() >= 4) {
        auto size = tokens[tokens.size() - 3].to_number<int>();
        auto weight = tokens[tokens.size() - 2].to_number<int>();
        auto slope = tokens[tokens.size() - 1].to_number<int>();
        if (size.has_value() && weight.has_value() && slope.has_value() && size.value() > 0) {
            StringBuilder family;
            for (size_t i = 0; i < tokens.size() - 3; ++i) {
                if (i > 0)
                    family.append(' ');
                family.append(tokens[i]);
            }
            result.family = family.to_byte_string();
            result.requested_family = result.family;
            result.size = size.value();
            result.weight = weight.value();
            result.slope = slope.value();
            return result;
        }
    }

    result.family = trimmed.to_byte_string();
    result.requested_family = result.family;
    return result;
}

// Bitmap-only Serenity faces (.font) cannot be loaded by Pango/Qt; the bundled
// scalable faces are the portable equivalents. Any system family passes through.
ByteString portable_family(ByteString const& family, bool fixed_width)
{
    if (family.is_empty())
        return fixed_width ? ByteString { "Liberation Mono" } : ByteString { "SerenitySans" };

    static constexpr Array bitmap_proportional = {
        "Katica"sv,
        "Ataraxia"sv,
        "Cathode"sv,
        "ComicBook"sv,
        "Liza"sv,
        "Marieta"sv,
        "Pebbleton"sv,
        "Roman"sv,
        "Satori"sv,
        "Source"sv,
        "Tengchah"sv,
        "Tiny"sv,
        "Tinier"sv,
    };
    static constexpr Array bitmap_monospace = {
        "Csilla"sv,
        "LucidityMono"sv,
        "SatoriMono"sv,
    };
    static constexpr Array bitmap_cjk = { "CJKBiáng"sv };

    for (auto name : bitmap_proportional) {
        if (family == name)
            return fixed_width ? ByteString { "Liberation Mono" } : ByteString { "SerenitySans" };
    }
    for (auto name : bitmap_monospace) {
        if (family == name)
            return ByteString { "Liberation Mono" };
    }
    for (auto name : bitmap_cjk) {
        if (family == name)
            return ByteString { "SerenitySans" };
    }
    return family;
}

// SerenityOS specifies font sizes at 72 DPI (1 pt == 1 px, so Katica 10 is
// 10 px tall). GTK (Pango) and Qt on Wayland render at 96 DPI (1 pt == 1.33 px),
// so passing Serenity's raw point size makes host-toolkit fonts ~33% too large.
int toolkit_font_size(int serenity_size)
{
    int scaled = static_cast<int>((serenity_size * 72 + 48) / 96);
    return max(6, scaled);
}

FontSpec resolve_portable_font(FontSpec spec, bool fixed_width)
{
    spec.family = portable_family(spec.family, fixed_width);
    spec.size = toolkit_font_size(spec.size);
    return spec;
}

bool icon_theme_available(ByteString const& name)
{
    if (path_exists(ByteString::formatted("{}/icons/{}/index.theme", XDG::data_home(), name)))
        return true;
    for (auto const& dir : XDG::data_dirs()) {
        if (path_exists(ByteString::formatted("{}/icons/{}/index.theme", dir, name)))
            return true;
    }
    return false;
}

ByteString resolve_icon_theme()
{
    if (auto const* override_name = getenv("SDE_ICON_THEME"); override_name && *override_name)
        return ByteString { override_name };
    for (auto candidate : { "Adwaita"sv, "breeze"sv, "hicolor"sv }) {
        if (icon_theme_available(candidate.to_byte_string()))
            return candidate.to_byte_string();
    }
    return "hicolor"sv;
}

ByteString resolve_kde_icon_theme(bool is_dark, ByteString const& fallback)
{
    if (auto const* override_name = getenv("SDE_ICON_THEME"); override_name && *override_name)
        return ByteString { override_name };
    if (is_dark && icon_theme_available("breeze-dark"sv))
        return "breeze-dark"sv;
    if (icon_theme_available("breeze"sv))
        return "breeze"sv;
    return fallback;
}

ByteString strip_kde_gtk_modules(ByteString const& existing)
{
    StringBuilder filtered;
    for (auto module : StringView { existing }.split_view(':')) {
        auto trimmed = module.trim_whitespace();
        if (trimmed.is_empty() || trimmed == "window-decorations-gtk-module"sv || trimmed == "colorreload-gtk-module"sv)
            continue;
        if (!filtered.is_empty())
            filtered.append(':');
        filtered.append(trimmed);
    }
    return filtered.to_byte_string();
}

ErrorOr<Appearance> resolve_appearance()
{
    ByteString theme_name;
    auto theme_path = resolve_theme_path(theme_name);
    auto theme_buffer = TRY(Gfx::load_system_theme(theme_path, { }));

    Appearance appearance {
        .theme_name = theme_name,
        .theme_path = theme_path,
        .is_dark = false,
        .palette_impl = Gfx::PaletteImpl::create_with_anonymous_buffer(theme_buffer),
        .default_font = { },
        .fixed_font = { },
        .title_font = { },
        .cursor_theme = { },
        .cursor_size = 24,
        .icon_theme = { },
        .border_radius = 0,
    };
    appearance.is_dark = appearance.palette().is_dark();
    appearance.border_radius = max(0, appearance.palette().window_border_radius());

    ByteString default_query;
    ByteString fixed_query;
    ByteString title_query;

    auto fonts_broker = ByteString::formatted("{}/sde-fonts", XDG::runtime_dir());
    if (auto contents = read_file(fonts_broker); contents.has_value()) {
        size_t index = 0;
        for (auto line : StringView { contents.value() }.split_view('\n')) {
            auto trimmed = line.trim_whitespace();
            if (index == 0)
                default_query = trimmed.to_byte_string();
            else if (index == 1)
                fixed_query = trimmed.to_byte_string();
            else if (index == 2) {
                title_query = trimmed.to_byte_string();
                break;
            }
            ++index;
        }
    }
    if (default_query.is_empty())
        default_query = state_config_value("Fonts"sv, "Default"sv).value_or(ByteString { "Katica 10 400 0" });
    if (fixed_query.is_empty())
        fixed_query = state_config_value("Fonts"sv, "FixedWidth"sv).value_or(ByteString { "Csilla 10 400 0" });
    if (title_query.is_empty())
        title_query = state_config_value("Fonts"sv, "WindowTitle"sv).value_or(ByteString { "Katica 10 700 0" });

    appearance.default_font = resolve_portable_font(parse_font_query(default_query), false);
    appearance.fixed_font = resolve_portable_font(parse_font_query(fixed_query), true);
    appearance.title_font = resolve_portable_font(parse_font_query(title_query), false);

    ByteString cursor_theme = "SerenityOS"sv;
    int cursor_size = 24;
    if (auto config = Core::ConfigFile::open(ByteString::formatted("{}/cursor.ini", state_directory())); !config.is_error()) {
        cursor_theme = config.value()->read_entry("Cursor"sv, "Theme"sv, "SerenityOS"sv).trim_whitespace();
        cursor_size = config.value()->read_num_entry<int>("Cursor"sv, "Size"sv, 24);
    }
    if (cursor_theme.is_empty())
        cursor_theme = "SerenityOS"sv;
    if (cursor_theme == "Default"sv)
        cursor_theme = "SerenityOS"sv;
    else if (cursor_theme == "Dark"sv)
        cursor_theme = "SerenityOS-Dark"sv;
    if (cursor_size <= 0)
        cursor_size = 24;
    appearance.cursor_theme = cursor_theme;
    appearance.cursor_size = cursor_size;
    appearance.icon_theme = resolve_icon_theme();
    return appearance;
}

// --- Colour formatting -------------------------------------------------------

ByteString hex_color(Gfx::Color color)
{
    return ByteString::formatted("#{:02x}{:02x}{:02x}", color.red(), color.green(), color.blue());
}

ByteString css_color(Gfx::Color color)
{
    if (color.alpha() == 255)
        return hex_color(color);
    return ByteString::formatted("rgba({}, {}, {}, {:.3f})", color.red(), color.green(), color.blue(), color.alpha() / 255.0);
}

ByteString kde_color(Gfx::Color color)
{
    return ByteString::formatted("{},{},{}", color.red(), color.green(), color.blue());
}

// --- GTK CSS -----------------------------------------------------------------

ByteString build_gtk_css(Appearance const& appearance, bool gtk4, bool user_stylesheet)
{
    auto color = [&](Gfx::ColorRole role) { return appearance.color(role); };
    auto window = color(Gfx::ColorRole::Window);
    auto window_text = color(Gfx::ColorRole::WindowText);
    auto base = color(Gfx::ColorRole::Base);
    auto base_text = color(Gfx::ColorRole::BaseText);
    auto button = color(Gfx::ColorRole::Button);
    auto button_text = color(Gfx::ColorRole::ButtonText);
    auto selection = color(Gfx::ColorRole::Selection);
    auto selection_text = color(Gfx::ColorRole::SelectionText);
    auto inactive_selection = color(Gfx::ColorRole::InactiveSelection);
    auto inactive_selection_text = color(Gfx::ColorRole::InactiveSelectionText);
    auto disabled_fg = color(Gfx::ColorRole::DisabledTextFront);
    auto disabled_bg = color(Gfx::ColorRole::DisabledTextBack);
    auto hover = color(Gfx::ColorRole::HoverHighlight);
    auto border = color(Gfx::ColorRole::ThreedShadow1);
    auto shadow = color(Gfx::ColorRole::ThreedShadow2);
    auto highlight = color(Gfx::ColorRole::ThreedHighlight);
    auto menu_bg = color(Gfx::ColorRole::MenuBase);
    auto menu_fg = color(Gfx::ColorRole::MenuBaseText);
    auto menu_selection = color(Gfx::ColorRole::MenuSelection);
    auto menu_selection_text = color(Gfx::ColorRole::MenuSelectionText);
    auto menu_stripe = color(Gfx::ColorRole::MenuStripe);
    auto tooltip = color(Gfx::ColorRole::Tooltip);
    auto tooltip_text = color(Gfx::ColorRole::TooltipText);
    auto link = color(Gfx::ColorRole::Link);
    auto active_link = color(Gfx::ColorRole::ActiveLink);
    auto visited_link = color(Gfx::ColorRole::VisitedLink);
    auto accent = color(Gfx::ColorRole::Accent);
    auto title = color(Gfx::ColorRole::ActiveWindowTitle);
    auto title_shadow = color(Gfx::ColorRole::ActiveWindowTitleShadow);
    auto title_start = color(Gfx::ColorRole::ActiveWindowBorder1);
    auto title_end = color(Gfx::ColorRole::ActiveWindowBorder2);
    auto inactive_title = color(Gfx::ColorRole::InactiveWindowTitle);
    auto inactive_title_shadow = color(Gfx::ColorRole::InactiveWindowTitleShadow);
    auto inactive_title_start = color(Gfx::ColorRole::InactiveWindowBorder1);
    auto inactive_title_end = color(Gfx::ColorRole::InactiveWindowBorder2);
    auto text_cursor = color(Gfx::ColorRole::TextCursor);
    auto focus_outline = color(Gfx::ColorRole::FocusOutline);
    auto placeholder = color(Gfx::ColorRole::PlaceholderText);
    auto tray = color(Gfx::ColorRole::Tray);
    auto tray_text = color(Gfx::ColorRole::TrayText);
    auto red = color(Gfx::ColorRole::Red);
    auto green = color(Gfx::ColorRole::Green);
    auto yellow = color(Gfx::ColorRole::Yellow);
    auto card_bg = base.mixed_with(button, 0.15f);
    auto card_fg = base_text;

    struct Definition {
        StringView name;
        Gfx::Color color;
    };
    Vector<Definition> definitions;
    definitions.append({ "theme_bg_color"sv, window });
    definitions.append({ "theme_fg_color"sv, window_text });
    definitions.append({ "theme_base_color"sv, base });
    definitions.append({ "theme_text_color"sv, base_text });
    definitions.append({ "theme_selected_bg_color"sv, selection });
    definitions.append({ "theme_selected_fg_color"sv, selection_text });
    definitions.append({ "theme_unfocused_bg_color"sv, window });
    definitions.append({ "theme_unfocused_fg_color"sv, window_text });
    definitions.append({ "theme_unfocused_selected_bg_color"sv, inactive_selection });
    definitions.append({ "theme_unfocused_selected_fg_color"sv, inactive_selection_text });
    definitions.append({ "theme_button_bg_color"sv, button });
    definitions.append({ "theme_button_fg_color"sv, button_text });
    definitions.append({ "theme_disabled_bg_color"sv, disabled_bg });
    definitions.append({ "theme_disabled_fg_color"sv, disabled_fg });
    definitions.append({ "theme_hover_color"sv, hover });
    definitions.append({ "theme_border_color"sv, border });
    definitions.append({ "theme_shadow_color"sv, shadow });
    definitions.append({ "theme_highlight_color"sv, highlight });
    definitions.append({ "theme_menu_bg_color"sv, menu_bg });
    definitions.append({ "theme_menu_fg_color"sv, menu_fg });
    definitions.append({ "theme_menu_selected_bg_color"sv, menu_selection });
    definitions.append({ "theme_menu_selected_fg_color"sv, menu_selection_text });
    definitions.append({ "theme_menu_stripe_color"sv, menu_stripe });
    definitions.append({ "theme_tooltip_bg_color"sv, tooltip });
    definitions.append({ "theme_tooltip_fg_color"sv, tooltip_text });
    definitions.append({ "theme_link_color"sv, link });
    definitions.append({ "theme_active_link_color"sv, active_link });
    definitions.append({ "theme_visited_link_color"sv, visited_link });
    definitions.append({ "theme_accent_color"sv, accent });
    definitions.append({ "theme_title_fg_color"sv, title });
    definitions.append({ "theme_title_shadow_color"sv, title_shadow });
    definitions.append({ "theme_title_gradient_start"sv, title_start });
    definitions.append({ "theme_title_gradient_end"sv, title_end });
    definitions.append({ "theme_inactive_title_fg_color"sv, inactive_title });
    definitions.append({ "theme_inactive_title_shadow_color"sv, inactive_title_shadow });
    definitions.append({ "theme_inactive_title_gradient_start"sv, inactive_title_start });
    definitions.append({ "theme_inactive_title_gradient_end"sv, inactive_title_end });
    definitions.append({ "theme_text_cursor_color"sv, text_cursor });
    definitions.append({ "theme_focus_outline_color"sv, focus_outline });
    definitions.append({ "theme_placeholder_text_color"sv, placeholder });
    definitions.append({ "theme_tray_bg_color"sv, tray });
    definitions.append({ "theme_tray_fg_color"sv, tray_text });
    definitions.append({ "theme_error_color"sv, red });
    definitions.append({ "theme_success_color"sv, green });
    definitions.append({ "theme_warning_color"sv, yellow });
    definitions.append({ "borders"sv, border });
    definitions.append({ "content_view_bg"sv, base });
    definitions.append({ "insensitive_bg_color"sv, disabled_bg });
    definitions.append({ "insensitive_fg_color"sv, disabled_fg });
    definitions.append({ "unfocused_borders"sv, border });
    definitions.append({ "wm_title"sv, title });
    definitions.append({ "wm_unfocused_title"sv, inactive_title });
    definitions.append({ "wm_bg"sv, window });
    definitions.append({ "wm_border"sv, border });
    definitions.append({ "wm_highlight"sv, title_end });
    // libadwaita named colours (GTK 4)
    definitions.append({ "accent_color"sv, accent });
    definitions.append({ "accent_bg_color"sv, accent });
    definitions.append({ "accent_fg_color"sv, accent.luminosity() < 128 ? Gfx::Color::White : Gfx::Color::Black });
    definitions.append({ "window_bg_color"sv, window });
    definitions.append({ "window_fg_color"sv, window_text });
    definitions.append({ "view_bg_color"sv, base });
    definitions.append({ "view_fg_color"sv, base_text });
    definitions.append({ "headerbar_bg_color"sv, title_start });
    definitions.append({ "headerbar_fg_color"sv, title });
    definitions.append({ "headerbar_border_color"sv, border });
    definitions.append({ "headerbar_backdrop_color"sv, inactive_title_start });
    definitions.append({ "card_bg_color"sv, card_bg });
    definitions.append({ "card_fg_color"sv, card_fg });
    definitions.append({ "dialog_bg_color"sv, window });
    definitions.append({ "dialog_fg_color"sv, window_text });
    definitions.append({ "popover_bg_color"sv, menu_bg });
    definitions.append({ "popover_fg_color"sv, menu_fg });
    definitions.append({ "sidebar_bg_color"sv, base });
    definitions.append({ "sidebar_fg_color"sv, base_text });
    definitions.append({ "sidebar_backdrop_color"sv, window });
    definitions.append({ "secondary_sidebar_bg_color"sv, window });
    definitions.append({ "secondary_sidebar_fg_color"sv, window_text });
    definitions.append({ "secondary_sidebar_backdrop_color"sv, window });
    definitions.append({ "shade_color"sv, shadow.with_alpha(40) });
    definitions.append({ "scrollbar_outline_color"sv, border });
    definitions.append({ "destructive_color"sv, red });
    definitions.append({ "destructive_bg_color"sv, red });
    definitions.append({ "destructive_fg_color"sv, Gfx::Color::White });
    definitions.append({ "success_bg_color"sv, green });
    definitions.append({ "success_fg_color"sv, green.luminosity() < 128 ? Gfx::Color::White : Gfx::Color::Black });
    definitions.append({ "warning_bg_color"sv, yellow });
    definitions.append({ "warning_fg_color"sv, yellow.luminosity() < 128 ? Gfx::Color::White : Gfx::Color::Black });
    definitions.append({ "error_bg_color"sv, red });
    definitions.append({ "error_fg_color"sv, Gfx::Color::White });
    definitions.append({ "headerbar_shade_color"sv, shadow.with_alpha(40) });
    definitions.append({ "headerbar_darker_shade_color"sv, shadow.with_alpha(70) });
    definitions.append({ "sidebar_border_color"sv, border });
    definitions.append({ "sidebar_shade_color"sv, shadow.with_alpha(40) });
    definitions.append({ "card_shade_color"sv, shadow.with_alpha(30) });
    definitions.append({ "headerbar_backdrop_fg_color"sv, inactive_title });

    StringBuilder builder;
    if (!user_stylesheet) {
        builder.appendff("/* Generated by sde-theme-export from the SDE theme '{}'. */\n", appearance.theme_name);
        builder.appendff("/* Theme path: {} */\n", appearance.theme_path);
        if (gtk4) {
            builder.append("/* Native SDE palette on top of GTK's Default theme. */\n"sv);
            builder.appendff("@import url(\"resource:///org/gtk/libgtk/theme/Default/Default-{}.css\");\n\n", appearance.is_dark ? "dark"sv : "light"sv);
        } else {
            builder.append("/* Native SDE palette on top of the built-in Adwaita theme. */\n"sv);
            builder.appendff("@import url(\"resource:///org/gtk/libgtk/theme/Adwaita/gtk-contained{}.css\");\n\n", appearance.is_dark ? "-dark"sv : ""sv);
        }
    }

    for (auto const& definition : definitions)
        builder.appendff("@define-color {} {};\n", definition.name, css_color(definition.color));

    builder.appendff("/* SDE theme '{}' ({}): window {} / {}, selection {} / {}, button {} / {} */\n",
        appearance.theme_name,
        appearance.is_dark ? "dark"sv : "light"sv,
        css_color(window),
        css_color(window_text),
        css_color(selection),
        css_color(selection_text),
        css_color(button),
        css_color(button_text));

    builder.append(R"CSS(
* {
  outline-color: @theme_focus_outline_color;
}
window, .background, dialog, messagedialog, window.dialog {
  background-color: @theme_bg_color;
  color: @theme_fg_color;
}
window.csd, window.solid-csd, decoration {
  border-radius: @THEME_RADIUS@px;
  border: 1px solid @theme_shadow_color;
  box-shadow: inset 1px 1px @theme_highlight_color, inset -1px -1px @theme_border_color;
}
window.csd:backdrop, window.solid-csd:backdrop, decoration:backdrop {
  box-shadow: inset 1px 1px @theme_border_color, inset -1px -1px @theme_shadow_color;
}
.view, viewport, iconview, list, listbox, gridview, textview text, columnview {
  background-color: @theme_base_color;
  color: @theme_text_color;
}
window.dialog {
  border: 1px solid @theme_border_color;
  border-radius: @THEME_RADIUS@px;
  box-shadow: none;
}
button, .button {
  background-image: none;
  background-color: @theme_button_bg_color;
  color: @theme_button_fg_color;
  border: 1px solid @theme_border_color;
  border-radius: @THEME_RADIUS@px;
  box-shadow: inset 1px 1px @theme_highlight_color, inset -1px -1px @theme_shadow_color;
  padding: 3px 8px;
  min-height: 16px;
  text-shadow: none;
  -gtk-icon-shadow: none;
}
button:hover, .button:hover {
  background-color: @theme_hover_color;
  color: @theme_button_fg_color;
}
button:active, button:checked, .button:active {
  background-color: @theme_selected_bg_color;
  color: @theme_selected_fg_color;
  box-shadow: inset 1px 1px @theme_shadow_color;
}
button:disabled, .button:disabled {
  background-color: @theme_disabled_bg_color;
  color: @theme_disabled_fg_color;
  box-shadow: none;
}
button.flat, .flat {
  background-color: transparent;
  border-color: transparent;
  box-shadow: none;
}
headerbar, .titlebar, headerbar.titlebar, headerbar.default-decoration, .titlebar:not(headerbar) {
  background-image: linear-gradient(to right, @theme_title_gradient_start, @theme_title_gradient_end);
  background-color: @theme_title_gradient_start;
  color: @theme_title_fg_color;
  border: none;
  border-bottom: 1px solid @theme_shadow_color;
  border-radius: @THEME_RADIUS@px @THEME_RADIUS@px 0 0;
  box-shadow: none;
  min-height: 22px;
  padding: 2px 4px;
  margin: 0;
  text-shadow: 1px 1px @theme_title_shadow_color;
}
headerbar:backdrop, .titlebar:backdrop, headerbar.titlebar:backdrop, headerbar.default-decoration:backdrop, .titlebar:not(headerbar):backdrop {
  background-image: linear-gradient(to right, @theme_inactive_title_gradient_start, @theme_inactive_title_gradient_end);
  background-color: @theme_inactive_title_gradient_start;
  color: @theme_inactive_title_fg_color;
  text-shadow: 1px 1px @theme_inactive_title_shadow_color;
}
headerbar .title, .titlebar .title {
  color: @theme_title_fg_color;
  text-shadow: 1px 1px @theme_title_shadow_color;
  font-family: "@FONT_TITLE_FAMILY@";
  font-size: @FONT_TITLE_SIZE@pt;
  font-weight: @FONT_TITLE_WEIGHT@;
  padding: 0 4px;
}
headerbar:backdrop .title, .titlebar:backdrop .title {
  color: @theme_inactive_title_fg_color;
  text-shadow: 1px 1px @theme_inactive_title_shadow_color;
}
headerbar button, .titlebar button {
  background-color: @theme_button_bg_color;
  background-image: none;
  color: @theme_button_fg_color;
  border: 1px solid @theme_shadow_color;
  border-radius: @THEME_RADIUS@px;
  box-shadow: inset 1px 1px @theme_highlight_color, inset -1px -1px @theme_border_color;
  min-width: 16px;
  min-height: 16px;
  padding: 1px 6px;
  margin: 1px;
  text-shadow: none;
  -gtk-icon-shadow: none;
}
headerbar button.titlebutton, .titlebar button.titlebutton, headerbar.default-decoration button.titlebutton, windowcontrols button {
  background-color: @theme_button_bg_color;
  background-image: none;
  color: @theme_button_fg_color;
  border: 1px solid @theme_shadow_color;
  border-radius: 0;
  box-shadow: inset 1px 1px @theme_highlight_color, inset -1px -1px @theme_border_color;
  min-width: 16px;
  min-height: 16px;
  padding: 0;
  margin: 1px;
  text-shadow: none;
  -gtk-icon-shadow: none;
}
headerbar button:hover, .titlebar button:hover, headerbar button.titlebutton:hover, .titlebar button.titlebutton:hover, windowcontrols button:hover {
  background-color: @theme_hover_color;
  color: @theme_button_fg_color;
}
headerbar button:active, headerbar button:checked, .titlebar button:active, headerbar button.titlebutton:active, .titlebar button.titlebutton:active, windowcontrols button:active {
  background-color: @theme_selected_bg_color;
  color: @theme_selected_fg_color;
  box-shadow: inset 1px 1px @theme_shadow_color;
}
entry, spinbutton, .entry {
  background-image: none;
  background-color: @theme_base_color;
  color: @theme_text_color;
  border: 1px solid @theme_border_color;
  border-radius: @THEME_RADIUS@px;
  box-shadow: inset 1px 1px @theme_shadow_color;
  padding: 4px 6px;
  caret-color: @theme_text_cursor_color;
}
entry:focus, spinbutton:focus, .entry:focus {
  border-color: @theme_focus_outline_color;
  box-shadow: 0 0 0 1px @theme_focus_outline_color;
}
entry:disabled, spinbutton:disabled {
  background-color: @theme_disabled_bg_color;
  color: @theme_disabled_fg_color;
}
entry placeholder, entry text placeholder {
  color: @theme_placeholder_text_color;
}
entry selection, textview text selection, label selection, selection {
  background-color: @theme_selected_bg_color;
  color: @theme_selected_fg_color;
}
menu, .menu, .context-menu, popover, popover.background {
  background-color: @theme_menu_bg_color;
  color: @theme_menu_fg_color;
  border: 1px solid @theme_border_color;
  border-radius: @THEME_RADIUS@px;
  box-shadow: none;
  padding: 2px;
}
menuitem, .menu menuitem, popover modelbutton {
  padding: 3px 6px;
  border-radius: 0;
}
menuitem:hover, .menu menuitem:hover, popover modelbutton:hover {
  background-color: @theme_menu_selected_bg_color;
  color: @theme_menu_selected_fg_color;
}
menu separator, menuitem separator {
  background-color: @theme_border_color;
  min-height: 1px;
}
menubar {
  background-color: @theme_menu_bg_color;
  color: @theme_menu_fg_color;
  border-bottom: 1px solid @theme_border_color;
}
menubar > menuitem:hover {
  background-color: @theme_menu_selected_bg_color;
  color: @theme_menu_selected_fg_color;
}
tooltip, .tooltip, tooltip.background {
  background-color: @theme_tooltip_bg_color;
  color: @theme_tooltip_fg_color;
  border: 1px solid @theme_border_color;
  border-radius: @THEME_RADIUS@px;
  box-shadow: none;
}
notebook, notebook > header, notebook tab {
  background-color: @theme_bg_color;
  color: @theme_fg_color;
  border-radius: 0;
}
notebook tab {
  background-color: @theme_button_bg_color;
  color: @theme_button_fg_color;
  border: 1px solid @theme_border_color;
  padding: 3px 8px;
}
notebook tab:checked {
  background-color: @theme_bg_color;
  color: @theme_fg_color;
  border-bottom-color: @theme_selected_bg_color;
}
treeview.view, treeview.view header button, flowboxchild, row {
  background-color: @theme_base_color;
  color: @theme_text_color;
}
treeview.view header button {
  background-color: @theme_button_bg_color;
  color: @theme_button_fg_color;
  border: 1px solid @theme_border_color;
  border-radius: 0;
  box-shadow: none;
}
treeview.view:selected, list row:selected, listbox row:selected, flowboxchild:selected, iconview:selected {
  background-color: @theme_selected_bg_color;
  color: @theme_selected_fg_color;
}
treeview.view:hover, list row:hover, listbox row:hover, flowboxchild:hover {
  background-color: @theme_hover_color;
  color: @theme_button_fg_color;
}
scrollbar {
  background-color: @theme_bg_color;
  border: none;
}
scrollbar slider {
  background-color: @theme_button_bg_color;
  border: 1px solid @theme_border_color;
  border-radius: 0;
  min-width: 10px;
  min-height: 10px;
}
scrollbar slider:hover {
  background-color: @theme_hover_color;
}
switch {
  background-color: @theme_disabled_bg_color;
  color: @theme_link_color;
  border: 1px solid @theme_border_color;
  border-radius: 0;
}
switch:checked {
  background-color: @theme_selected_bg_color;
  color: @theme_selected_fg_color;
}
switch slider {
  background-color: @theme_button_bg_color;
  border: 1px solid @theme_border_color;
  border-radius: 0;
  box-shadow: none;
  min-width: 16px;
  min-height: 16px;
}
check, radio {
  background-color: @theme_base_color;
  color: @theme_text_color;
  border: 1px solid @theme_border_color;
  border-radius: 0;
  box-shadow: inset 1px 1px @theme_shadow_color;
}
check:checked, radio:checked {
  background-color: @theme_selected_bg_color;
  color: @theme_selected_fg_color;
  border-color: @theme_selected_bg_color;
}
progressbar trough, levelbar trough {
  background-color: @theme_disabled_bg_color;
  border: 1px solid @theme_border_color;
  border-radius: 0;
}
progressbar progress, levelbar block.filled {
  background-color: @theme_selected_bg_color;
  border-radius: 0;
}
scale trough {
  background-color: @theme_disabled_bg_color;
  border: 1px solid @theme_border_color;
}
scale highlight, scale fill {
  background-color: @theme_selected_bg_color;
}
scale slider {
  background-color: @theme_button_bg_color;
  border: 1px solid @theme_border_color;
  border-radius: 0;
}
*:link, link, .link {
  color: @theme_link_color;
}
*:visited {
  color: @theme_visited_link_color;
}
*:disabled {
  color: @theme_disabled_fg_color;
}
)CSS"sv);

    if (gtk4) {
        builder.append(R"CSS(
/* GTK 4 / libadwaita window and card refinements. */
.solid-csd, window.csd, window.solid-csd {
  border-radius: 0;
  box-shadow: none;
}
.card, .card > box, list.boxed-list, list.boxed-list > row {
  background-color: @card_bg_color;
  color: @card_fg_color;
  border: 1px solid @theme_border_color;
  border-radius: @THEME_RADIUS@px;
  box-shadow: none;
}
)CSS"sv);
    }

    auto result = builder.to_byte_string();
    result = replace_all(move(result), "@THEME_RADIUS@"sv, ByteString::number(appearance.border_radius));
    result = replace_all(move(result), "@FONT_TITLE_FAMILY@"sv, appearance.title_font.family);
    result = replace_all(move(result), "@FONT_TITLE_SIZE@"sv, ByteString::number(appearance.title_font.size));
    result = replace_all(move(result), "@FONT_TITLE_WEIGHT@"sv, ByteString::number(appearance.title_font.weight));
    return result;
}

ErrorOr<bool> update_managed_css(ByteString const& path, ByteString const& block)
{
    static constexpr auto begin_marker = "/* SDE theme begin (managed by sde-theme-export; edits between markers are overwritten) */"sv;
    static constexpr auto end_marker = "/* SDE theme end */"sv;

    auto existing = read_file(path).value_or(ByteString { });
    ByteString updated;
    auto view = StringView { existing };
    auto begin = view.find(begin_marker);
    auto end = begin.has_value() ? view.substring_view(begin.value() + begin_marker.length()).find(end_marker) : Optional<size_t> { };
    if (begin.has_value() && end.has_value()) {
        auto end_offset = begin.value() + begin_marker.length() + end.value() + end_marker.length();
        StringBuilder builder;
        builder.append(view.substring_view(0, begin.value()));
        builder.append(begin_marker);
        builder.append('\n');
        builder.append(block);
        if (!block.ends_with('\n'))
            builder.append('\n');
        builder.append(end_marker);
        builder.append(view.substring_view(end_offset));
        updated = builder.to_byte_string();
    } else {
        StringBuilder builder;
        builder.append(existing);
        if (!existing.is_empty() && !existing.ends_with('\n'))
            builder.append('\n');
        builder.append(begin_marker);
        builder.append('\n');
        builder.append(block);
        if (!block.ends_with('\n'))
            builder.append('\n');
        builder.append(end_marker);
        builder.append('\n');
        updated = builder.to_byte_string();
    }
    return write_file_if_changed(path, updated);
}

// --- KDE colour scheme -------------------------------------------------------

struct KdeTheme {
    Vector<IniUpdate> palette_updates;
    ByteString colors_file;
    Gfx::Color window_bg;
    Gfx::Color window_fg;
    Gfx::Color title_bg;
    Gfx::Color title_fg;
    Gfx::Color inactive_title_bg;
    Gfx::Color inactive_title_fg;
    Gfx::Color title_blend;
    Gfx::Color inactive_blend;
    Gfx::Color frame;
};

ByteString kde_font_string(FontSpec const& spec, bool fixed_width)
{
    return ByteString::formatted("{},{},-1,5,{},{},0,0,{},0,0,0,0,0,0,1,,0,0",
        spec.family,
        spec.size,
        spec.weight,
        spec.italic() ? 1 : 0,
        fixed_width ? 1 : 0);
}

ByteString gvariant_string(ByteString const& value)
{
    StringBuilder builder;
    builder.append('\'');
    for (char character : StringView { value }) {
        if (character == '\'' || character == '\\')
            builder.append('\\');
        builder.append(character);
    }
    builder.append('\'');
    return builder.to_byte_string();
}

KdeTheme build_kde_theme(Appearance const& appearance)
{
    auto color = [&](Gfx::ColorRole role) { return appearance.color(role); };
    auto window = color(Gfx::ColorRole::Window);
    auto window_text = color(Gfx::ColorRole::WindowText);
    auto base = color(Gfx::ColorRole::Base);
    auto base_text = color(Gfx::ColorRole::BaseText);
    auto button = color(Gfx::ColorRole::Button);
    auto button_text = color(Gfx::ColorRole::ButtonText);
    auto selection = color(Gfx::ColorRole::Selection);
    auto selection_text = color(Gfx::ColorRole::SelectionText);
    auto inactive_selection = color(Gfx::ColorRole::InactiveSelection);
    auto inactive_selection_text = color(Gfx::ColorRole::InactiveSelectionText);
    auto disabled_fg = color(Gfx::ColorRole::DisabledTextFront);
    auto hover = color(Gfx::ColorRole::HoverHighlight);
    auto border = color(Gfx::ColorRole::ThreedShadow1);
    auto tooltip = color(Gfx::ColorRole::Tooltip);
    auto tooltip_text = color(Gfx::ColorRole::TooltipText);
    auto link = color(Gfx::ColorRole::Link);
    auto visited_link = color(Gfx::ColorRole::VisitedLink);
    auto accent = color(Gfx::ColorRole::Accent);
    auto focus_outline = color(Gfx::ColorRole::FocusOutline);
    auto placeholder = color(Gfx::ColorRole::PlaceholderText);
    auto red = color(Gfx::ColorRole::Red);
    auto green = color(Gfx::ColorRole::Green);
    auto yellow = color(Gfx::ColorRole::Yellow);
    auto title_bg = color(Gfx::ColorRole::ActiveWindowBorder1);
    auto title_fg = color(Gfx::ColorRole::ActiveWindowTitle);
    auto title_blend = color(Gfx::ColorRole::ActiveWindowBorder2);
    auto inactive_title_bg = color(Gfx::ColorRole::InactiveWindowBorder1);
    auto inactive_title_fg = color(Gfx::ColorRole::InactiveWindowTitle);
    auto inactive_blend = color(Gfx::ColorRole::InactiveWindowBorder2);

    Vector<IniUpdate> updates;
    auto add = [&](StringView section, StringView key, Gfx::Color value) {
        updates.append({ section.to_byte_string(), key.to_byte_string(), kde_color(value) });
    };
    auto add_text = [&](StringView section, StringView key, ByteString const& value) {
        updates.append({ section.to_byte_string(), key.to_byte_string(), value });
    };
    auto add_section = [&](StringView section,
                           Gfx::Color background,
                           Gfx::Color background_alternate,
                           Gfx::Color foreground,
                           Gfx::Color foreground_inactive,
                           Gfx::Color foreground_active,
                           Gfx::Color foreground_link,
                           Gfx::Color foreground_visited,
                           Gfx::Color foreground_negative,
                           Gfx::Color foreground_neutral,
                           Gfx::Color foreground_positive,
                           Gfx::Color decoration_focus,
                           Gfx::Color decoration_hover) {
        add(section, "BackgroundNormal"sv, background);
        add(section, "BackgroundAlternate"sv, background_alternate);
        add(section, "ForegroundNormal"sv, foreground);
        add(section, "ForegroundInactive"sv, foreground_inactive);
        add(section, "ForegroundActive"sv, foreground_active);
        add(section, "ForegroundLink"sv, foreground_link);
        add(section, "ForegroundVisited"sv, foreground_visited);
        add(section, "ForegroundNegative"sv, foreground_negative);
        add(section, "ForegroundNeutral"sv, foreground_neutral);
        add(section, "ForegroundPositive"sv, foreground_positive);
        add(section, "DecorationFocus"sv, decoration_focus);
        add(section, "DecorationHover"sv, decoration_hover);
    };

    auto window_alt = window.mixed_with(button, 0.25f);
    auto base_alt = base.mixed_with(window, 0.20f);
    auto button_alt = button.mixed_with(window, 0.15f);
    auto selection_alt = selection.mixed_with(window, 0.15f);
    auto tooltip_alt = tooltip.mixed_with(window, 0.15f);
    auto header_alt = title_bg.mixed_with(title_blend, 0.25f);
    auto complementary_bg = window.mixed_with(window_text, 0.08f);
    auto complementary_alt = complementary_bg.mixed_with(window_text, 0.05f);
    auto complementary_fg = window.mixed_with(window_text, 0.92f);

    add_section("Colors:Window"sv, window, window_alt, window_text, disabled_fg, accent, link, visited_link, red, yellow, green, accent, hover);
    add_section("Colors:View"sv, base, base_alt, base_text, placeholder, accent, link, visited_link, red, yellow, green, accent, hover);
    add_section("Colors:Button"sv, button, button_alt, button_text, disabled_fg, accent, link, visited_link, red, yellow, green, focus_outline, hover);
    add_section("Colors:Selection"sv, selection, selection_alt, selection_text, inactive_selection_text, accent, link, visited_link, red, yellow, green, accent, hover);
    add_section("Colors:Tooltip"sv, tooltip, tooltip_alt, tooltip_text, disabled_fg, accent, link, visited_link, red, yellow, green, accent, hover);
    add_section("Colors:Header"sv, title_bg, header_alt, title_fg, inactive_title_fg, accent, link, visited_link, red, yellow, green, accent, hover);
    add_section("Colors:Complementary"sv, complementary_bg, complementary_alt, complementary_fg, disabled_fg, accent, link, visited_link, red, yellow, green, accent, hover);

    add_text("ColorEffects:Disabled"sv, "Color"sv, kde_color(disabled_fg));
    add_text("ColorEffects:Disabled"sv, "ColorAmount"sv, "0"sv);
    add_text("ColorEffects:Disabled"sv, "ColorEffect"sv, "0"sv);
    add_text("ColorEffects:Disabled"sv, "ContrastAmount"sv, "0.65"sv);
    add_text("ColorEffects:Disabled"sv, "ContrastEffect"sv, "1"sv);
    add_text("ColorEffects:Disabled"sv, "IntensityAmount"sv, "0.1"sv);
    add_text("ColorEffects:Disabled"sv, "IntensityEffect"sv, "2"sv);
    add_text("ColorEffects:Inactive"sv, "ChangeSelectionColor"sv, "true"sv);
    add_text("ColorEffects:Inactive"sv, "Color"sv, kde_color(inactive_selection));
    add_text("ColorEffects:Inactive"sv, "ColorAmount"sv, "0.025"sv);
    add_text("ColorEffects:Inactive"sv, "ColorEffect"sv, "2"sv);
    add_text("ColorEffects:Inactive"sv, "ContrastAmount"sv, "0.1"sv);
    add_text("ColorEffects:Inactive"sv, "ContrastEffect"sv, "2"sv);
    add_text("ColorEffects:Inactive"sv, "Enable"sv, "false"sv);
    add_text("ColorEffects:Inactive"sv, "IntensityAmount"sv, "0"sv);
    add_text("ColorEffects:Inactive"sv, "IntensityEffect"sv, "0"sv);

    StringBuilder colors_builder;
    colors_builder.append("[General]\nName=SDE\nColorScheme=SDE\n"sv);
    ByteString current_section;
    for (auto const& update : updates) {
        if (update.section != current_section) {
            colors_builder.append('\n');
            colors_builder.appendff("[{}]\n", update.section);
            current_section = update.section;
        }
        colors_builder.appendff("{}={}\n", update.key, update.value);
    }

    KdeTheme theme;
    theme.palette_updates = move(updates);
    theme.colors_file = colors_builder.to_byte_string();
    theme.window_bg = window;
    theme.window_fg = window_text;
    theme.title_bg = title_bg;
    theme.title_fg = title_fg;
    theme.inactive_title_bg = inactive_title_bg;
    theme.inactive_title_fg = inactive_title_fg;
    theme.title_blend = title_blend;
    theme.inactive_blend = inactive_blend;
    theme.frame = border;
    return theme;
}

ErrorOr<bool> write_kde_files(Appearance const& appearance)
{
    auto theme = build_kde_theme(appearance);
    bool changed = false;
    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/color-schemes/SDE.colors", XDG::data_home()), theme.colors_file));

    Vector<IniUpdate> globals = theme.palette_updates;
    auto append = [&](StringView section, StringView key, ByteString value) {
        globals.append({ section.to_byte_string(), key.to_byte_string(), move(value) });
    };
    FontSpec smallest_font = appearance.default_font;
    smallest_font.size = max(6, smallest_font.size - 1);
    append("General"sv, "ColorScheme"sv, "SDE"sv);
    append("General"sv, "font"sv, kde_font_string(appearance.default_font, false));
    append("General"sv, "fixed"sv, kde_font_string(appearance.fixed_font, true));
    append("General"sv, "smallestReadableFont"sv, kde_font_string(smallest_font, false));
    append("General"sv, "menuFont"sv, kde_font_string(appearance.default_font, false));
    append("General"sv, "toolBarFont"sv, kde_font_string(appearance.default_font, false));
    append("General"sv, "widgetStyle"sv, "Fusion"sv);
    append("KDE"sv, "widgetStyle"sv, "Fusion"sv);
    append("KDE"sv, "SingleClick"sv, "false"sv);
    append("KDE"sv, "ShowIconsOnPushButtons"sv, "true"sv);
    append("Icons"sv, "Theme"sv, resolve_kde_icon_theme(appearance.is_dark, appearance.icon_theme));
    append("Mouse"sv, "cursorTheme"sv, appearance.cursor_theme);
    append("Mouse"sv, "cursorSize"sv, ByteString::number(appearance.cursor_size));
    append("WM"sv, "activeFont"sv, kde_font_string(appearance.title_font, false));
    append("WM"sv, "activeBackground"sv, kde_color(theme.title_bg));
    append("WM"sv, "activeForeground"sv, kde_color(theme.title_fg));
    append("WM"sv, "activeBlend"sv, kde_color(theme.title_blend));
    append("WM"sv, "inactiveBackground"sv, kde_color(theme.inactive_title_bg));
    append("WM"sv, "inactiveForeground"sv, kde_color(theme.inactive_title_fg));
    append("WM"sv, "inactiveBlend"sv, kde_color(theme.inactive_blend));
    append("WM"sv, "frame"sv, kde_color(theme.frame));
    changed |= TRY(update_ini_file(ByteString::formatted("{}/kdeglobals", XDG::config_home()), globals));
    return changed;
}

// --- Other generated files ---------------------------------------------------

ByteString build_toolkit_theme_ini(Appearance const& appearance)
{
    StringBuilder builder;
    builder.appendff("[Theme]\nName={}\nPath={}\nIsDark={}\n\n", appearance.theme_name, appearance.theme_path, appearance.is_dark ? "true"sv : "false"sv);
    builder.append("[Colors]\n"sv);
    for (int index = 1; index < static_cast<int>(Gfx::ColorRole::__Count); ++index) {
        auto role = static_cast<Gfx::ColorRole>(index);
        builder.appendff("{}={}\n", Gfx::to_string(role), css_color(appearance.color(role)));
    }
    builder.append("\n[Fonts]\n"sv);
    builder.appendff("DefaultRequestedFamily={}\n", appearance.default_font.requested_family);
    builder.appendff("DefaultFamily={}\n", appearance.default_font.family);
    builder.appendff("DefaultSize={}\n", appearance.default_font.size);
    builder.appendff("DefaultWeight={}\n", appearance.default_font.weight);
    builder.appendff("DefaultItalic={}\n", appearance.default_font.italic() ? "true"sv : "false"sv);
    builder.appendff("FixedFamily={}\n", appearance.fixed_font.family);
    builder.appendff("WindowTitleFamily={}\n", appearance.title_font.family);
    builder.appendff("WindowTitleSize={}\n", appearance.title_font.size);
    builder.appendff("WindowTitleWeight={}\n", appearance.title_font.weight);
    builder.appendff("\n[Icons]\nTheme={}\n\n[Cursor]\nTheme={}\nSize={}\n", appearance.icon_theme, appearance.cursor_theme, appearance.cursor_size);
    return builder.to_byte_string();
}

ByteString xml_escape(StringView text)
{
    StringBuilder builder;
    for (char ch : text) {
        switch (ch) {
        case '&':
            builder.append("&amp;"sv);
            break;
        case '<':
            builder.append("&lt;"sv);
            break;
        case '>':
            builder.append("&gt;"sv);
            break;
        case '"':
            builder.append("&quot;"sv);
            break;
        case '\'':
            builder.append("&apos;"sv);
            break;
        default:
            builder.append(ch);
            break;
        }
    }
    return builder.to_byte_string();
}

ByteString build_fontconfig_file()
{
    auto fonts_directory = ByteString::formatted("{}/fonts", resource_root());
    auto cache_directory = ByteString::formatted("{}/fontconfig", XDG::cache_home());
    return ByteString::formatted(
        "<?xml version=\"1.0\"?>\n"
        "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
        "<fontconfig>\n"
        "  <include ignore_missing=\"yes\">/etc/fonts/fonts.conf</include>\n"
        "  <dir>{}</dir>\n"
        "  <cachedir>{}</cachedir>\n"
        "</fontconfig>\n",
        xml_escape(fonts_directory),
        xml_escape(cache_directory));
}

// --- Export ------------------------------------------------------------------

ErrorOr<bool> write_toolkit_theme(Appearance const& appearance)
{
    bool changed = false;

    auto gtk3_css = build_gtk_css(appearance, false, false);
    auto gtk4_css = build_gtk_css(appearance, true, false);
    auto gtk3_user_css = build_gtk_css(appearance, false, true);
    auto gtk4_user_css = build_gtk_css(appearance, true, true);

    auto gtk3_theme_dir = ByteString::formatted("{}/themes/SDE/gtk-3.0", XDG::data_home());
    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/gtk.css", gtk3_theme_dir), gtk3_css));
    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/gtk-dark.css", gtk3_theme_dir), gtk3_css));
    auto gtk4_theme_dir = ByteString::formatted("{}/themes/SDE/gtk-4.0", XDG::data_home());
    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/gtk.css", gtk4_theme_dir), gtk4_css));
    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/gtk-dark.css", gtk4_theme_dir), gtk4_css));
    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/themes/SDE/index.theme", XDG::data_home()),
        ByteString::formatted("[Desktop Entry]\nType=X-GNOME-Metatheme\nName=SDE\nComment=Serenity Desktop Environment native theme\nEncoding=UTF-8\n[X-GNOME-Metatheme]\nGtkTheme=SDE\nIconTheme={}\nCursorTheme={}\n",
            appearance.icon_theme,
            appearance.cursor_theme)));

    changed |= TRY(update_managed_css(ByteString::formatted("{}/gtk-3.0/gtk.css", XDG::config_home()), gtk3_user_css));
    changed |= TRY(update_managed_css(ByteString::formatted("{}/gtk-4.0/gtk.css", XDG::config_home()), gtk4_user_css));

    auto gtk_font_name = ByteString::formatted("{} {}", appearance.default_font.family, appearance.default_font.size);
    Vector<IniUpdate> gtk_settings {
        { "Settings"sv, "gtk-theme-name"sv, "SDE"sv },
        { "Settings"sv, "gtk-application-prefer-dark-theme"sv, appearance.is_dark ? "true"sv : "false"sv },
        { "Settings"sv, "gtk-font-name"sv, gtk_font_name },
        { "Settings"sv, "gtk-icon-theme-name"sv, appearance.icon_theme },
        { "Settings"sv, "gtk-cursor-theme-name"sv, appearance.cursor_theme },
        { "Settings"sv, "gtk-cursor-theme-size"sv, ByteString::number(appearance.cursor_size) },
    };
    auto update_gtk_settings = [&](ByteString const& path) -> ErrorOr<bool> {
        Vector<IniUpdate> settings = gtk_settings;
        if (!config_value_in_file(path, "Settings"sv, "gtk-decoration-layout"sv).has_value())
            settings.append({ "Settings"sv, "gtk-decoration-layout"sv, "menu:minimize,maximize,close"sv });
        if (auto modules = config_value_in_file(path, "Settings"sv, "gtk-modules"sv); modules.has_value()) {
            auto cleaned = strip_kde_gtk_modules(modules.value());
            if (cleaned != modules.value())
                settings.append({ "Settings"sv, "gtk-modules"sv, move(cleaned) });
        }
        return update_ini_file(path, settings);
    };
    changed |= TRY(update_gtk_settings(ByteString::formatted("{}/gtk-3.0/settings.ini", XDG::config_home())));
    changed |= TRY(update_gtk_settings(ByteString::formatted("{}/gtk-4.0/settings.ini", XDG::config_home())));

    changed |= TRY(write_kde_files(appearance));

    // GTK 3.24's settings backend reads the GNOME desktop-interface schema (and
    // libadwaita/GTK 4 apps may too). The session selects GLib's keyfile backend
    // so these settings stay inside the SDE session without a dconf service.
    auto gtk_font = ByteString::formatted("{} {}", appearance.default_font.family, appearance.default_font.size);
    auto mono_font = ByteString::formatted("{} {}", appearance.fixed_font.family, appearance.fixed_font.size);
    Vector<IniUpdate> gsettings {
        { "org/gnome/desktop/interface"sv, "gtk-theme"sv, gvariant_string("SDE"sv) },
        { "org/gnome/desktop/interface"sv, "font-name"sv, gvariant_string(gtk_font) },
        { "org/gnome/desktop/interface"sv, "document-font-name"sv, gvariant_string(gtk_font) },
        { "org/gnome/desktop/interface"sv, "monospace-font-name"sv, gvariant_string(mono_font) },
        { "org/gnome/desktop/interface"sv, "icon-theme"sv, gvariant_string(appearance.icon_theme) },
        { "org/gnome/desktop/interface"sv, "cursor-theme"sv, gvariant_string(appearance.cursor_theme) },
        { "org/gnome/desktop/interface"sv, "cursor-size"sv, ByteString::number(appearance.cursor_size) },
        { "org/gnome/desktop/interface"sv, "color-scheme"sv, gvariant_string(appearance.is_dark ? "prefer-dark"sv : "default"sv) },
        { "org/gnome/desktop/wm/preferences"sv, "button-layout"sv, gvariant_string("menu:minimize,maximize,close"sv) },
    };
    changed |= TRY(update_ini_file(ByteString::formatted("{}/glib-2.0/settings/keyfile", XDG::config_home()), gsettings));

    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/toolkit-theme.ini", toolkit_config_directory()), build_toolkit_theme_ini(appearance)));
    changed |= TRY(write_file_if_changed(ByteString::formatted("{}/fonts.conf", toolkit_config_directory()), build_fontconfig_file()));
    return changed;
}

// --- Live Qt refresh signal --------------------------------------------------

void emit_kde_setting_changed(ByteString const& namespace_name, ByteString const& key, ByteString const& value)
{
    if (!getenv("DBUS_SESSION_BUS_ADDRESS") || !*getenv("DBUS_SESSION_BUS_ADDRESS"))
        return;
    DBusError error;
    dbus_error_init(&error);
    auto* connection = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!connection) {
        if (dbus_error_is_set(&error))
            dbus_error_free(&error);
        return;
    }
    dbus_connection_set_exit_on_disconnect(connection, false);

    auto* signal = dbus_message_new_signal("/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings", "SettingChanged");
    if (signal) {
        DBusMessageIter iter;
        dbus_message_iter_init_append(signal, &iter);
        char const* namespace_pointer = namespace_name.characters();
        char const* key_pointer = key.characters();
        char const* value_pointer = value.characters();
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &namespace_pointer);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &key_pointer);
        DBusMessageIter variant;
        dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "s", &variant);
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value_pointer);
        dbus_message_iter_close_container(&iter, &variant);
        dbus_connection_send(connection, signal, nullptr);
        dbus_connection_flush(connection);
        dbus_message_unref(signal);
    }
    dbus_connection_close(connection);
    dbus_connection_unref(connection);
}

void emit_live_refresh_signals()
{
    emit_kde_setting_changed("org.kde.kdeglobals.General"sv, "ColorScheme"sv, "SDE"sv);
    emit_kde_setting_changed("org.kde.kdeglobals.KDE"sv, "widgetStyle"sv, "Fusion"sv);
}

// --- Watch mode --------------------------------------------------------------

struct WatchedFileStamp {
    bool exists { false };
    i64 mtime_seconds { 0 };
    i64 mtime_nanoseconds { 0 };
    i64 size { 0 };
    u64 inode { 0 };

    bool operator==(WatchedFileStamp const&) const = default;
};

WatchedFileStamp file_stamp(ByteString const& path)
{
    struct stat status { };
    if (::stat(path.characters(), &status) < 0)
        return { };
    return {
        .exists = true,
        .mtime_seconds = status.st_mtim.tv_sec,
        .mtime_nanoseconds = status.st_mtim.tv_nsec,
        .size = status.st_size,
        .inode = status.st_ino,
    };
}

Vector<ByteString> watch_paths_for(Optional<ByteString> const& theme_path)
{
    Vector<ByteString> paths;
    paths.append(ByteString::formatted("{}/sde-theme", XDG::runtime_dir()));
    paths.append(ByteString::formatted("{}/sde-fonts", XDG::runtime_dir()));
    paths.append(ByteString::formatted("{}/WindowServer.ini", state_directory()));
    paths.append(ByteString::formatted("{}/cursor.ini", state_directory()));
    if (theme_path.has_value() && !theme_path->is_empty())
        paths.append(theme_path.value());
    return paths;
}

Vector<WatchedFileStamp> watch_stamps(Optional<ByteString> const& theme_path)
{
    Vector<WatchedFileStamp> stamps;
    for (auto const& path : watch_paths_for(theme_path))
        stamps.append(file_stamp(path));
    return stamps;
}

ErrorOr<int> run_watch(bool quiet)
{
    Core::EventLoop event_loop;
    Optional<ByteString> last_theme_path;

    bool pending = false;
    auto run_sync = [&]() {
        pending = false;
        auto result = resolve_appearance();
        if (result.is_error()) {
            if (!quiet)
                warnln("sde-theme-export: could not resolve the SDE theme: {}", result.error());
            return;
        }
        auto appearance = result.release_value();
        auto changed = write_toolkit_theme(appearance);
        if (changed.is_error()) {
            warnln("sde-theme-export: could not write toolkit theme files: {}", changed.error());
            return;
        }
        last_theme_path = appearance.theme_path;
        if (changed.value()) {
            if (!quiet)
                outln("sde-theme-export: exported theme '{}' ({})", appearance.theme_name, appearance.is_dark ? "dark"sv : "light"sv);
            emit_live_refresh_signals();
        }
    };

    run_sync();

    auto coalesce = Core::Timer::create_single_shot(80, [&]() { run_sync(); });
    auto trigger = [&]() {
        pending = true;
        coalesce->restart();
    };

    auto watcher = TRY(Core::FileWatcher::create());
    watcher->on_change = [&](Core::FileWatcherEvent const& event) {
        auto paths = watch_paths_for(last_theme_path);
        for (auto const& path : paths) {
            if (event.event_path == path) {
                trigger();
                return;
            }
        }
    };

    auto refresh_watches = [&]() {
        for (auto const& path : watch_paths_for(last_theme_path)) {
            if (path_exists(path) && !watcher->is_watching(path)) {
                if (watcher->add_watch(path, Core::FileWatcherEvent::Type::ContentModified | Core::FileWatcherEvent::Type::MetadataModified | Core::FileWatcherEvent::Type::Deleted).is_error())
                    dbgln("sde-theme-export: could not watch '{}'", path);
            }
        }
        auto runtime = XDG::runtime_dir();
        if (path_exists(runtime) && !watcher->is_watching(runtime))
            (void)watcher->add_watch(runtime, Core::FileWatcherEvent::Type::ChildCreated | Core::FileWatcherEvent::Type::ChildDeleted);
        auto state = state_directory();
        if (path_exists(state) && !watcher->is_watching(state))
            (void)watcher->add_watch(state, Core::FileWatcherEvent::Type::ChildCreated | Core::FileWatcherEvent::Type::ChildDeleted);
    };
    refresh_watches();

    auto last_stamps = watch_stamps(last_theme_path);
    auto poll_timer = Core::Timer::create_repeating(1000, [&]() {
        auto stamps = watch_stamps(last_theme_path);
        if (stamps != last_stamps) {
            last_stamps = move(stamps);
            trigger();
        }
        refresh_watches();
    });
    poll_timer->start();

    Core::EventLoop::register_signal(SIGTERM, [](int) { Core::EventLoop::current().quit(0); });
    Core::EventLoop::register_signal(SIGINT, [](int) { Core::EventLoop::current().quit(0); });
    return event_loop.exec();
}

ErrorOr<int> run_sync(bool quiet)
{
    auto appearance = TRY(resolve_appearance());
    auto changed = TRY(write_toolkit_theme(appearance));
    if (!quiet) {
        if (changed)
            outln("sde-theme-export: exported theme '{}'", appearance.theme_name);
        else
            outln("sde-theme-export: up to date: theme '{}'", appearance.theme_name);
    }
    if (changed)
        emit_live_refresh_signals();
    return 0;
}

}

ErrorOr<int> serenity_main(Main::Arguments arguments)
{
    bool sync = false;
    bool watch = false;
    bool quiet = false;

    Core::ArgsParser parser;
    parser.add_option(sync, "Export the active SDE theme once and exit", "sync", 0);
    parser.add_option(watch, "Export once, then watch the brokers/config and update live", "watch", 0);
    parser.add_option(quiet, "Suppress informational output", "quiet", 'q');
    parser.parse(arguments);

    if (!sync && !watch)
        watch = true;

    if (sync && !watch)
        return TRY(run_sync(quiet));
    return TRY(run_watch(quiet));
}
