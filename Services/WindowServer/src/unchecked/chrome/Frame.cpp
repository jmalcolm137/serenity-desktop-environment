/*
 * Copyright (c) 2026, the Serenity Desktop Environment developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "Compositor.h"
#include "Focus.h"
#include "Frame.h"
#include "Output.h"
#include "Pointer.h"
#include "Resources.h"
#include "WindowManager.h"
#include "WindowMenu.h"
#include "WindowSwitcher.h"
#include "XdgShell.h"

#include <LibCore/File.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibGfx/Painter.h>
#include <LibGfx/Palette.h>
#include <LibGfx/StylePainter.h>
#include <LibGfx/WindowTheme.h>
#include <WindowServer/WindowType.h>
#include <WindowServer/WindowMode.h>

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "unchecked/Wlroots.h"

FrameHit hit_test_frame(Server& server, double x, double y)
{
    FrameHit hit;

    // Hit-test the windows in *stacking* order, topmost first.
    //
    // server.toplevels is in creation order and is never reordered, so scanning it
    // let a window that was created later and then occluded take the press -- and
    // when the point fell inside its hidden titlebar band the press began an
    // interactive *move* of a window the user cannot see ("trying to click a tab in
    // Firefox drags the Terminal that is running behind it"). The toplevel trees are
    // siblings under windows_tree and raising one moves it to the end of that list,
    // so walking the list backwards is the real z-order.
    wl_list* children = &server.windows_tree->children;
    for (wl_list* link = children->prev; link != children; link = link->prev) {
        struct wlr_scene_node* child_node;
        child_node = wl_container_of(link, child_node, link);
        if (child_node->type != WLR_SCENE_NODE_TREE)
            continue;
        struct wlr_scene_tree* tree;
        tree = wl_container_of(child_node, tree, node);

        Toplevel* window = nullptr;
        for (auto& candidate : server.toplevels) {
            if (candidate->scene_tree == tree) {
                window = candidate.ptr();
                break;
            }
        }
        // An X11 window's tree: x11_hit_test_frame() handles those.
        if (!window)
            continue;

        auto& toplevel = *window;
        // Hidden windows are not there to hit: minimised, or on another workspace
        // (their scene node is disabled).
        if (toplevel.minimized || !toplevel.scene_tree->node.enabled)
            continue;

        auto* node = &toplevel.scene_tree->node;
        Gfx::IntRect frame_rect { static_cast<int>(node->x), static_cast<int>(node->y), toplevel.frame_size.width(), toplevel.frame_size.height() };
        if (frame_rect.is_empty() || !frame_rect.contains({ static_cast<int>(x), static_cast<int>(y) }))
            continue;

        // The point is over this window and it is the topmost one, so the press
        // belongs to it -- and this is where the search must *stop*. A
        // client-side-decorated window (Firefox) has no compositor frame because it
        // draws its own titlebar and buttons, so there is no frame region to return
        // here; carrying on to the next window behind meant a press on Firefox's
        // titlebar was taken by a window underneath it, which is why clicking there
        // dragged or maximised the Terminal behind it.
        if (toplevel.client_side_decorations)
            return hit;

        hit.toplevel = &toplevel;
        hit.local = { static_cast<int>(x) - static_cast<int>(node->x), static_cast<int>(y) - static_cast<int>(node->y) };

        for (size_t button_index = 0; button_index < toplevel.button_rects.size(); ++button_index) {
            if (toplevel.button_rects[button_index].contains(hit.local)) {
                hit.region = FrameRegion::Button;
                hit.button_index = static_cast<int>(button_index);
                return hit;
            }
        }

        // The titlebar, expanded two pixels downwards (as in SerenityOS) so the
        // seam between it and the content is not a resize handle.
        Gfx::IntRect titlebar_rect {
            toplevel.frame_left, 0,
            toplevel.frame_size.width() - toplevel.frame_left - toplevel.frame_right,
            min(toplevel.frame_top + 2, toplevel.frame_size.height())
        };
        if (titlebar_rect.contains(hit.local)) {
            hit.region = FrameRegion::Titlebar;
            return hit;
        }

        constexpr int resize_border = 8;
        uint32_t edges = 0;
        if (hit.local.x() < resize_border)
            edges |= WLR_EDGE_LEFT;
        if (hit.local.x() >= toplevel.frame_size.width() - resize_border)
            edges |= WLR_EDGE_RIGHT;
        if (hit.local.y() < resize_border)
            edges |= WLR_EDGE_TOP;
        if (hit.local.y() >= toplevel.frame_size.height() - resize_border)
            edges |= WLR_EDGE_BOTTOM;
        if (edges) {
            hit.region = FrameRegion::Border;
            hit.edges = edges;
        }
        return hit;
    }
    return hit;
}

char const* resize_cursor_name(uint32_t edges)
{
    // wlroots resolves the legacy Xcursor names (nw-resize, e-resize, ...) in
    // every theme, including the built-in fallback used when no Xcursor theme
    // is installed. That fallback has no CSS-style aliases, so asking for
    // "nwse-resize" or "ew-resize" would leave the cursor image unchanged over
    // the resize border.
    if (!edges)
        return "default";
    return wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(edges));
}

void update_button_hover(Server& server, FrameHit const& hit)
{
    for (auto& toplevel : server.toplevels) {
        int hovered = -1;
        if (toplevel.ptr() == hit.toplevel && hit.region == FrameRegion::Button)
            hovered = hit.button_index;
        if (toplevel->hovered_button != hovered) {
            toplevel->hovered_button = hovered;
            toplevel_update_frame(*toplevel);
        }
    }
}

void update_button_pressed(Server& server, FrameHit const& hit)
{
    auto* toplevel = server.frame_press.toplevel;
    if (!toplevel)
        return;
    bool over = hit.toplevel == toplevel && hit.region == FrameRegion::Button && hit.button_index == server.frame_press.button_index;
    int pressed = over ? server.frame_press.button_index : -1;
    if (toplevel->pressed_button != pressed) {
        toplevel->pressed_button = pressed;
        toplevel_update_frame(*toplevel);
    }
}

static void set_scene_rect_color(wlr_scene_rect* rect, Gfx::Color color)
{
    float const alpha = color.alpha() / 255.0f;
    float const rgba[4] = {
        color.red() / 255.0f * alpha,
        color.green() / 255.0f * alpha,
        color.blue() / 255.0f * alpha,
        alpha,
    };
    wlr_scene_rect_set_color(rect, rgba);
}

void frame_buffers_set_visible(FrameBuffers& buffers, bool visible)
{
    if (buffers.tree)
        wlr_scene_node_set_enabled(&buffers.tree->node, visible);
    if (!visible) {
        // Release strip pixel buffers while hidden (e.g. fullscreen or CSD).
        for (wlr_scene_buffer* strip : { buffers.top, buffers.bottom, buffers.left, buffers.right }) {
            if (strip)
                wlr_scene_buffer_set_buffer(strip, nullptr);
        }
    }
}

FramePaintResult paint_and_update_frame_buffers(
    FrameBuffers& buffers, wlr_scene_tree* parent, FramePaintParams const& params)
{
    FramePaintResult result;
    if (!g_palette || params.frame_size.is_empty())
        return result;

    auto& theme = g_palette->window_theme();
    static auto const blank_icon = Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, { 16, 16 }).release_value_but_fixme_should_propagate_errors();
    Gfx::Bitmap const& icon = params.icon ? *params.icon : *blank_icon;

    auto buttons = theme.layout_buttons(Gfx::WindowTheme::WindowType::Normal, Gfx::WindowTheme::WindowMode::Other, params.content_rect, *g_palette, 3, false);
    result.titlebar_icon_rect = theme.titlebar_icon_rect(Gfx::WindowTheme::WindowType::Normal, Gfx::WindowTheme::WindowMode::Other, params.content_rect, *g_palette);
    Gfx::IntRect leftmost_button = buttons.is_empty() ? Gfx::IntRect { } : buttons.last();
    for (auto const& button_rect : buttons)
        result.button_rects.append(button_rect);

    auto state = params.active ? Gfx::WindowTheme::WindowState::Active : Gfx::WindowTheme::WindowState::Inactive;
    if (params.highlighted)
        state = Gfx::WindowTheme::WindowState::Highlighted;

    float const icon_opacity = params.active ? 1.0f : (g_palette->window_title_button_inactive_alpha() / 255.0f);
    auto paint_frame = [&](Gfx::Painter& painter, bool include_buttons) {
        painter.fill_rect(Gfx::IntRect { { }, params.frame_size }, g_palette->window());
        theme.paint_normal_frame(painter, state, Gfx::WindowTheme::WindowMode::Other, params.content_rect, params.title, icon, *g_palette, leftmost_button, 0, false);
        if (!include_buttons)
            return;
        for (size_t index = 0; index < buttons.size(); ++index) {
            auto button_rect = buttons[index];
            bool pressed = params.pressed_button == static_cast<int>(index);
            bool hovered = params.hovered_button == static_cast<int>(index);
            if (!g_palette->title_buttons_icon_only())
                Gfx::StylePainter::paint_button(painter, button_rect, *g_palette, Gfx::ButtonStyle::Normal, pressed, hovered);
            RefPtr<Gfx::Bitmap> button_icon;
            if (index == 0)
                button_icon = g_frame_icons.close;
            else if (index == 1)
                button_icon = params.maximized ? g_frame_icons.restore : g_frame_icons.maximize;
            else if (index == 2)
                button_icon = g_frame_icons.minimize;
            if (button_icon) {
                auto icon_location = button_rect.center().translated(-(button_icon->width() / 2), -(button_icon->height() / 2));
                if (pressed)
                    icon_location.translate_by(1, 1);
                painter.blit(icon_location, *button_icon, button_icon->rect(), icon_opacity);
            }
        }
    };

    if (!buffers.tree) {
        buffers.tree = wlr_scene_tree_create(parent);
        wlr_scene_node_lower_to_bottom(&buffers.tree->node);
    }
    wlr_scene_node_set_enabled(&buffers.tree->node, true);

    if (!buffers.background) {
        float const transparent[4] = { 0, 0, 0, 0 };
        buffers.background = wlr_scene_rect_create(buffers.tree, params.frame_size.width(), params.frame_size.height(), transparent);
    }
    wlr_scene_rect_set_size(buffers.background, params.frame_size.width(), params.frame_size.height());
    // Keep the area behind the client transparent. The frame strips already
    // paint every decoration pixel; filling the whole frame with the palette
    // colour made a translucent client (Terminal's background opacity) blend
    // against opaque grey instead of the desktop behind it. Opaque clients
    // cover this rect anyway, so this is also correct for them.
    float const transparent[4] = { 0, 0, 0, 0 };
    wlr_scene_rect_set_color(buffers.background, transparent);
    wlr_scene_node_set_position(&buffers.background->node, 0, 0);

    // Paint directly into each decoration strip using Painter translation, so
    // we never allocate a full-window scratch bitmap (which would be ~33 MB at
    // 4K/2x HiDPI) or perform a second cropped() copy.
    int const scale = output_scale();
    auto paint_strip = [&](wlr_scene_buffer*& node, Gfx::IntRect rect, bool include_buttons) {
        if (!node)
            node = wlr_scene_buffer_create(buffers.tree, nullptr);
        if (rect.is_empty()) {
            wlr_scene_node_set_enabled(&node->node, false);
            wlr_scene_buffer_set_buffer(node, nullptr);
            return;
        }
        auto strip_or_error = Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, rect.size(), scale);
        if (strip_or_error.is_error()) {
            wlr_scene_node_set_enabled(&node->node, false);
            wlr_scene_buffer_set_buffer(node, nullptr);
            return;
        }
        auto strip = strip_or_error.release_value();
        Gfx::Painter painter(*strip);
        painter.translate(-rect.location());
        paint_frame(painter, include_buttons);

        auto* buffer = bitmap_buffer_create(move(strip));
        wlr_scene_buffer_set_buffer(node, buffer);
        wlr_buffer_drop(buffer);
        wlr_scene_node_set_position(&node->node, rect.x(), rect.y());
        wlr_scene_buffer_set_dest_size(node, rect.width(), rect.height());
        use_nearest_filter(&node->node);
        wlr_scene_node_set_enabled(&node->node, true);
    };

    int const content_height = max(0, params.frame_size.height() - params.frame_top - params.frame_bottom);
    paint_strip(buffers.top, { 0, 0, params.frame_size.width(), params.frame_top }, true);
    paint_strip(buffers.bottom, { 0, params.frame_size.height() - params.frame_bottom, params.frame_size.width(), params.frame_bottom }, false);
    paint_strip(buffers.left, { 0, params.frame_top, params.frame_left, content_height }, false);
    paint_strip(buffers.right, { params.frame_size.width() - params.frame_right, params.frame_top, params.frame_right, content_height }, false);

    if (params.dump_path && *params.dump_path) {
        if (auto dump_bitmap = Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, params.frame_size, scale); !dump_bitmap.is_error()) {
            Gfx::Painter painter(*dump_bitmap.value());
            paint_frame(painter, true);
            if (auto encoded = Gfx::PNGWriter::encode(*dump_bitmap.value()); !encoded.is_error()) {
                if (auto file = Core::File::open(StringView { params.dump_path, strlen(params.dump_path) }, Core::File::OpenMode::Write); !file.is_error()) {
                    if (auto write_result = file.value()->write_until_depleted(encoded.value()); write_result.is_error())
                        warnln("WindowServer: could not write the frame dump: {}", write_result.error());
                }
            }
        }
    }

    return result;
}

void toplevel_update_frame(Toplevel& toplevel)
{
    if (!g_palette)
        return;

    auto* xdg_toplevel = toplevel.xdg_toplevel;
    int content_width = xdg_toplevel->base->geometry.width;
    int content_height = xdg_toplevel->base->geometry.height;
    if (content_width <= 0 || content_height <= 0) {
        content_width = xdg_toplevel->base->surface->current.width;
        content_height = xdg_toplevel->base->surface->current.height;
    }
    if (content_width <= 0 || content_height <= 0)
        return;

    // A client that draws its own decorations (Firefox/GTK CSD), or one that
    // asked to be frameless (SerenityOS Window::set_frameless), gets no
    // compositor frame: its content fills the whole window.
    if (toplevel.client_side_decorations) {
        toplevel.frame_left = 0;
        toplevel.frame_top = 0;
        toplevel.frame_right = 0;
        toplevel.frame_bottom = 0;
        toplevel.frame_size = { content_width, content_height };
        toplevel.button_rects.clear_with_capacity();
        toplevel.frame_cache.clear();
        frame_buffers_set_visible(toplevel.frame_buffers, false);
        wlr_scene_node_set_position(&toplevel.content_tree->node, 0, 0);
        wlr_scene_node_set_enabled(&toplevel.content_tree->node, true);
        return;
    }

    // A fullscreen window is frameless: the client content fills the output.
    if (toplevel.fullscreen) {
        toplevel.frame_left = 0;
        toplevel.frame_top = 0;
        toplevel.frame_right = 0;
        toplevel.frame_bottom = 0;
        toplevel.frame_size = { content_width, content_height };
        toplevel.button_rects.clear_with_capacity();
        toplevel.frame_cache.clear();
        frame_buffers_set_visible(toplevel.frame_buffers, false);
        wlr_scene_node_set_position(&toplevel.content_tree->node, 0, 0);
        wlr_scene_node_set_enabled(&toplevel.content_tree->node, true);
        return;
    }
    // The frame is visible again after leaving fullscreen.
    frame_buffers_set_visible(toplevel.frame_buffers, true);

    auto& theme = g_palette->window_theme();
    // The client may reserve a menubar strip above its surface. The client
    // presents that strip from a small subsurface at y = -inset; the scene tree
    // for the client surface is moved down by the same amount so the strip lands
    // at the frame's content top.
    int const menubar_inset = toplevel.menubar_inset;
    // A rolled-up window keeps only its frame: the content is hidden and the
    // frame is laid out as if the content had zero height.
    int frame_content_height = toplevel.rolled_up ? 0 : content_height + menubar_inset;
    Gfx::IntRect content_rect { 0, 0, content_width, frame_content_height };
    auto frame_rect = theme.frame_rect_for_window(Gfx::WindowTheme::WindowType::Normal, Gfx::WindowTheme::WindowMode::Other, content_rect, *g_palette, 0);
    auto frame_size = frame_rect.size();
    if (frame_size.is_empty())
        return;

    toplevel.frame_left = -frame_rect.x();
    toplevel.frame_top = -frame_rect.y();
    toplevel.frame_right = frame_size.width() - content_width - toplevel.frame_left;
    toplevel.frame_bottom = frame_size.height() - frame_content_height - toplevel.frame_top;
    toplevel.frame_size = frame_size;

    // The layout above is cheap and always kept current. Rendering the pixels is
    // not: a client commits new content every frame, but its decoration only
    // changes when one of these inputs does. Without this cache an idle window
    // re-rendered (and re-uploaded) its whole frame on every commit, which kept
    // the compositor's main thread busy even when nothing on screen changed.
    StringView const title_view = xdg_toplevel->title ? StringView { xdg_toplevel->title, strlen(xdg_toplevel->title) } : StringView { };
    bool const highlighted = &toplevel == WindowSwitcher::highlighted();
    bool const frame_dump_requested = getenv("WINDOWSERVER_DUMP_FRAME") != nullptr;
    auto const& frame_cache = toplevel.frame_cache;
    if (!frame_dump_requested && frame_cache.has_value()
        && frame_cache->content_width == content_width
        && frame_cache->content_height == content_height
        && frame_cache->active == toplevel.frame_active
        && frame_cache->maximized == toplevel.maximized
        && frame_cache->rolled_up == toplevel.rolled_up
        && frame_cache->highlighted == highlighted
        && frame_cache->hovered_button == toplevel.hovered_button
        && frame_cache->pressed_button == toplevel.pressed_button
        && frame_cache->menubar_inset == menubar_inset
        && frame_cache->icon == toplevel.icon.ptr()
        && frame_cache->scale == output_scale()
        && frame_cache->title == title_view)
        return;

    // Titlebar icon: the window's icon (set_icon), scaled to 16x16, else blank.
    RefPtr<Gfx::Bitmap> scaled_icon;
    if (toplevel.icon && toplevel.icon->width() > 0 && toplevel.icon->height() > 0) {
        if (auto scaled = toplevel.icon->scaled(16.0f / toplevel.icon->width(), 16.0f / toplevel.icon->height()); !scaled.is_error())
            scaled_icon = scaled.release_value();
    }

    auto painted = paint_and_update_frame_buffers(toplevel.frame_buffers, toplevel.scene_tree, {
        .content_rect = content_rect,
        .frame_size = frame_size,
        .frame_left = toplevel.frame_left,
        .frame_top = toplevel.frame_top,
        .frame_right = toplevel.frame_right,
        .frame_bottom = toplevel.frame_bottom,
        .title = title_view,
        .icon = scaled_icon.ptr(),
        .active = toplevel.frame_active,
        .highlighted = highlighted,
        .maximized = toplevel.maximized,
        .hovered_button = toplevel.hovered_button,
        .pressed_button = toplevel.pressed_button,
        .dump_path = getenv("WINDOWSERVER_DUMP_FRAME"),
    });
    toplevel.titlebar_icon_rect = painted.titlebar_icon_rect;
    toplevel.button_rects = move(painted.button_rects);

    wlr_scene_node_set_position(&toplevel.content_tree->node, toplevel.frame_left, toplevel.frame_top + menubar_inset);
    wlr_scene_node_set_enabled(&toplevel.content_tree->node, !toplevel.rolled_up);

    // Remember what produced these pixels so identical commits skip the render.
    toplevel.frame_cache = FrameCache {
        .content_width = content_width,
        .content_height = content_height,
        .active = toplevel.frame_active,
        .maximized = toplevel.maximized,
        .rolled_up = toplevel.rolled_up,
        .highlighted = highlighted,
        .hovered_button = toplevel.hovered_button,
        .pressed_button = toplevel.pressed_button,
        .menubar_inset = menubar_inset,
        .icon = toplevel.icon.ptr(),
        .scale = output_scale(),
        .title = ByteString { title_view },
    };
}

// Decide and apply a toplevel's decoration mode. Wayland-first (P8): a client
// that does not bind xdg-decoration or explicitly requests CLIENT_SIDE draws
// its own decorations (Firefox/GTK CSD), so the compositor draws no frame; a
// client that requests SERVER_SIDE or leaves the choice to the compositor
// (NONE, e.g. Qt 6 / KDE apps) gets the compositor frame. `set_mode` schedules
// a configure, so it only runs once the surface is initialized.
void apply_toplevel_decoration(Toplevel& toplevel)
{
    if (!toplevel.decoration || !toplevel.xdg_toplevel->base->initialized)
        return;

    bool client_side = toplevel.decoration->requested_mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    // set_mode() schedules a configure, so only send it when we have not yet, or
    // when the client changed its mind — never on every commit (that would
    // configure-storm the client, which then repaints forever).
    if (toplevel.decoration_mode_applied && toplevel.client_side_decorations == client_side)
        return;

    toplevel.client_side_decorations = client_side;
    toplevel.decoration_mode_applied = true;
    dbgln("WindowServer: toplevel wm_id={} decoration mode={}", toplevel.wm_id, client_side ? "client-side" : "server-side");
    if (toplevel.xdg_toplevel->base->surface->mapped)
        toplevel_update_frame(toplevel);
    wlr_xdg_toplevel_decoration_v1_set_mode(toplevel.decoration,
        client_side ? WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
                    : WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

bool handle_frame_press(Server& server, uint32_t button, uint32_t time)
{
    auto hit = hit_test_frame(server, server.cursor->x, server.cursor->y);
    auto* toplevel = hit.toplevel;
    if (!toplevel)
        return false;

    // The window menu: right-clicking the titlebar, or left-clicking the window
    // icon at its left edge, opens it (as in SerenityOS).
    if (hit.region == FrameRegion::Titlebar) {
        bool icon_click = button == BTN_LEFT && !toplevel->titlebar_icon_rect.is_empty() && toplevel->titlebar_icon_rect.contains(hit.local);
        if (button == BTN_RIGHT || icon_click) {
            focus_toplevel(server, toplevel);
            server.frame_press.titlebar_toplevel = nullptr;
            server.frame_press.titlebar_dragging = false;
            server.frame_press.double_click_pending = false;
            open_window_menu(server, *toplevel, Gfx::IntPoint { static_cast<int>(server.cursor->x), static_cast<int>(server.cursor->y) });
            return true;
        }
    }

    if (button == BTN_LEFT) {
        if (hit.region == FrameRegion::Button) {
            // Track the button until release, like SerenityOS's Button: the
            // action fires only if the cursor is still over it on mouse up.
            server.frame_press.toplevel = toplevel;
            server.frame_press.button_index = hit.button_index;
            server.frame_press.titlebar_toplevel = nullptr;
            server.frame_press.titlebar_dragging = false;
            server.frame_press.double_click_pending = false;
            toplevel->hovered_button = hit.button_index;
            toplevel->pressed_button = hit.button_index;
            toplevel_update_frame(*toplevel);
            return true;
        }

        if (hit.region == FrameRegion::Titlebar) {
            focus_toplevel(server, toplevel);
            // Do not start moving a window on press: a click only focuses it,
            // and a maximized window must not restore until a drag crosses the
            // threshold or a double-click toggles it on release.
            bool same_window = server.frame_press.last_titlebar_toplevel == toplevel
                && server.frame_press.last_x11_titlebar_toplevel == nullptr;
            double dx = server.cursor->x - server.frame_press.last_titlebar_x;
            double dy = server.cursor->y - server.frame_press.last_titlebar_y;
            server.frame_press.double_click_pending = same_window
                && (time - server.frame_press.last_titlebar_time) < static_cast<uint32_t>(Config::input().mouse.double_click_speed)
                && (dx * dx + dy * dy) <= (6 * 6);
            server.frame_press.last_titlebar_toplevel = toplevel;
            server.frame_press.last_x11_titlebar_toplevel = nullptr;
            server.frame_press.last_titlebar_time = time;
            server.frame_press.last_titlebar_x = server.cursor->x;
            server.frame_press.last_titlebar_y = server.cursor->y;
            server.frame_press.titlebar_toplevel = toplevel;
            server.frame_press.titlebar_press_x = server.cursor->x;
            server.frame_press.titlebar_press_y = server.cursor->y;
            server.frame_press.titlebar_dragging = false;
            return true;
        }

        if (hit.region == FrameRegion::Border) {
            focus_toplevel(server, toplevel);
            server.frame_press.titlebar_toplevel = nullptr;
            server.frame_press.titlebar_dragging = false;
            server.frame_press.double_click_pending = false;
            toplevel_begin_interactive(*toplevel, CursorMode::Resize, hit.edges);
            return true;
        }
    }

    return false;
}

void update_titlebar_drag(Server& server)
{
    auto* toplevel = server.frame_press.titlebar_toplevel;
    if (!toplevel || server.frame_press.titlebar_dragging)
        return;

    double const dx = server.cursor->x - server.frame_press.titlebar_press_x;
    double const dy = server.cursor->y - server.frame_press.titlebar_press_y;
    if ((dx * dx + dy * dy) < (titlebar_drag_threshold * titlebar_drag_threshold))
        return;

    server.frame_press.titlebar_dragging = true;
    // A drag is not a click, so a subsequent press must not be treated as the
    // second half of a double-click.
    server.frame_press.double_click_pending = false;
    server.frame_press.last_titlebar_toplevel = nullptr;
    server.frame_press.last_x11_titlebar_toplevel = nullptr;
    server.frame_press.last_titlebar_time = 0;
    toplevel_begin_titlebar_move(*toplevel, server.frame_press.titlebar_press_x, server.frame_press.titlebar_press_y);
}

void handle_frame_release(Server& server, uint32_t)
{
    if (server.frame_press.toplevel) {
        auto* toplevel = server.frame_press.toplevel;
        int index = server.frame_press.button_index;
        bool activate = toplevel->pressed_button == index;
        toplevel->pressed_button = -1;
        server.frame_press.toplevel = nullptr;
        server.frame_press.button_index = -1;
        toplevel_update_frame(*toplevel);
        if (activate) {
            if (index == 0)
                toplevel_close(*toplevel);
            else if (index == 1)
                toplevel_toggle_maximized(*toplevel);
            else if (index == 2)
                toplevel_toggle_minimized(*toplevel);
        }
        return;
    }

    if (server.frame_press.titlebar_toplevel) {
        auto* toplevel = server.frame_press.titlebar_toplevel;
        bool const dragging = server.frame_press.titlebar_dragging;
        bool const double_click = server.frame_press.double_click_pending;
        server.frame_press.titlebar_toplevel = nullptr;
        server.frame_press.titlebar_dragging = false;
        server.frame_press.double_click_pending = false;
        if (!dragging && double_click)
            toplevel_toggle_maximized(*toplevel);
    }
    // handle_x11_frame_release() runs after this and needs its own pending
    // double-click state; it consumes and clears it there.
    if (!server.frame_press.x11_titlebar_toplevel)
        server.frame_press.double_click_pending = false;
    reset_cursor_mode(server);
}
