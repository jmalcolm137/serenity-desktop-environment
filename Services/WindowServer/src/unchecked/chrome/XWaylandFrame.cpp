/*
 * Copyright (c) 2026, the Serenity Desktop Environment developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "XWaylandFrame.h"
#include "Compositor.h"
#include "Frame.h"
#include "Output.h"
#include "Pointer.h"
#include "Resources.h"
#include "WindowMenu.h"
#include "WindowSwitcher.h"
#include "XWayland.h"

#include <LibGfx/Palette.h>
#include <LibGfx/WindowTheme.h>
#include <WindowServer/WindowMode.h>
#include <WindowServer/WindowType.h>

#include <string.h>
#include <unistd.h>

#include "unchecked/Wlroots.h"

// --- X11 server-side decoration frames -------------------------------------

// Render the SerenityOS frame around an X11 window, unless the client draws its
// own decorations (Motif hints) or is an override-redirect window.
void x11_update_frame(X11Toplevel& toplevel)
{
    if (!g_palette || !toplevel.xsurface)
        return;
    auto* xsurface = toplevel.xsurface;
    int content_width = xsurface->width;
    int content_height = xsurface->height;
    if (content_width <= 0 || content_height <= 0)
        return;

    bool decorate = !toplevel.override_redirect && !toplevel.fullscreen
        && xsurface->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
    if (!decorate) {
        toplevel.frame_decorated = false;
        toplevel.frame_left = toplevel.frame_top = toplevel.frame_right = toplevel.frame_bottom = 0;
        toplevel.frame_size = { content_width, content_height };
        toplevel.button_rects.clear_with_capacity();
        frame_buffers_set_visible(toplevel.frame_buffers, false);
        if (toplevel.scene)
            wlr_scene_node_set_position(&toplevel.scene->buffer->node, 0, 0);
        return;
    }

    auto& theme = g_palette->window_theme();
    Gfx::IntRect content_rect { 0, 0, content_width, content_height };
    auto frame_rect = theme.frame_rect_for_window(Gfx::WindowTheme::WindowType::Normal, Gfx::WindowTheme::WindowMode::Other, content_rect, *g_palette, 0);
    auto frame_size = frame_rect.size();
    if (frame_size.is_empty())
        return;
    toplevel.frame_decorated = true;
    toplevel.frame_left = -frame_rect.x();
    toplevel.frame_top = -frame_rect.y();
    toplevel.frame_right = frame_size.width() - content_width - toplevel.frame_left;
    toplevel.frame_bottom = frame_size.height() - content_height - toplevel.frame_top;
    toplevel.frame_size = frame_size;

    // The client's icon, which is the X11 default (a big "X") drawn in the titlebar
    // text colour until/unless the client supplies its own.
    Gfx::Bitmap const* icon = toplevel.icon ? toplevel.icon.ptr() : g_default_window_icon.ptr();
    StringView title { xsurface->title ? xsurface->title : "", xsurface->title ? strlen(xsurface->title) : 0 };
    auto painted = paint_and_update_frame_buffers(toplevel.frame_buffers, toplevel.scene_tree, {
        .content_rect = content_rect,
        .frame_size = frame_size,
        .frame_left = toplevel.frame_left,
        .frame_top = toplevel.frame_top,
        .frame_right = toplevel.frame_right,
        .frame_bottom = toplevel.frame_bottom,
        .title = title,
        .icon = icon,
        .active = toplevel.frame_active,
        .highlighted = &toplevel == WindowSwitcher::highlighted_x11(),
        .maximized = toplevel.maximized,
        .hovered_button = toplevel.hovered_button,
        .pressed_button = toplevel.pressed_button,
    });
    toplevel.titlebar_icon_rect = painted.titlebar_icon_rect;
    toplevel.button_rects = move(painted.button_rects);
    if (toplevel.scene)
        wlr_scene_node_set_position(&toplevel.scene->buffer->node, toplevel.frame_left, toplevel.frame_top);
    dbgln("WindowServer: X11 frame '{}' {}x{} (content {}x{})", title, frame_size.width(), frame_size.height(), content_width, content_height);
}

FrameHit x11_hit_test_frame(Server& server, double x, double y)
{
    FrameHit hit;

    // Same rule as hit_test_frame: stacking order, topmost first (the X11 windows
    // are siblings under windows_tree too, and server.x11_toplevels is creation
    // order).
    wl_list* children = &server.windows_tree->children;
    for (wl_list* link = children->prev; link != children; link = link->prev) {
        struct wlr_scene_node* child_node;
        child_node = wl_container_of(link, child_node, link);
        if (child_node->type != WLR_SCENE_NODE_TREE)
            continue;
        struct wlr_scene_tree* tree;
        tree = wl_container_of(child_node, tree, node);

        X11Toplevel* window = nullptr;
        for (auto& candidate : server.x11_toplevels) {
            if (candidate->scene_tree == tree) {
                window = candidate.ptr();
                break;
            }
        }
        if (!window)
            continue;

        auto& toplevel = *window;
        if (!toplevel.mapped || !toplevel.scene_tree->node.enabled)
            continue;

        auto* node = &toplevel.scene_tree->node;
        Gfx::IntRect frame_rect {
            static_cast<int>(node->x), static_cast<int>(node->y),
            toplevel.frame_size.width(), toplevel.frame_size.height()
        };
        if (frame_rect.is_empty() || !frame_rect.contains({ static_cast<int>(x), static_cast<int>(y) }))
            continue;

        // Topmost window, and the search stops here; an X11 window without a
        // compositor frame owns its own press (see hit_test_frame).
        if (!toplevel.frame_decorated)
            return hit;

        hit.x11_toplevel = &toplevel;
        hit.local = { static_cast<int>(x) - frame_rect.x(), static_cast<int>(y) - frame_rect.y() };
        for (size_t button_index = 0; button_index < toplevel.button_rects.size(); ++button_index) {
            if (toplevel.button_rects[button_index].contains(hit.local)) {
                hit.region = FrameRegion::Button;
                hit.button_index = static_cast<int>(button_index);
                return hit;
            }
        }
        Gfx::IntRect titlebar_rect {
            toplevel.frame_left, 0,
            toplevel.frame_size.width() - toplevel.frame_left - toplevel.frame_right,
            min(toplevel.frame_top + 2, toplevel.frame_size.height())
        };
        if (titlebar_rect.contains(hit.local)) {
            hit.region = FrameRegion::Titlebar;
            return hit;
        }
        constexpr int resize_border = 4;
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

void x11_begin_titlebar_move(X11Toplevel& toplevel, double origin_x, double origin_y)
{
    auto& server = *toplevel.server;
    x11_restore_maximized_for_move(toplevel, origin_x, origin_y, server.cursor->x, server.cursor->y);
    begin_grab(server, nullptr, &toplevel, CursorMode::Move, server.cursor->x - toplevel.scene_tree->node.x, server.cursor->y - toplevel.scene_tree->node.y);
}

void x11_begin_interactive(X11Toplevel& toplevel, CursorMode mode, uint32_t edges)
{
    auto& server = *toplevel.server;
    int width = toplevel.xsurface->width;
    int height = toplevel.xsurface->height;
    if (mode == CursorMode::Move) {
        x11_restore_maximized_for_move(toplevel, server.cursor->x, server.cursor->y, server.cursor->x, server.cursor->y);
        begin_grab(server, nullptr, &toplevel, mode, server.cursor->x - toplevel.scene_tree->node.x, server.cursor->y - toplevel.scene_tree->node.y);
        return;
    }
    // The scene tree is the frame origin; the frame edge is dragged.
    int const frame_w = toplevel.frame_size.width() > 0 ? toplevel.frame_size.width() : width;
    int const frame_h = toplevel.frame_size.height() > 0 ? toplevel.frame_size.height() : height;
    double border_x = toplevel.scene_tree->node.x + ((edges & WLR_EDGE_RIGHT) ? frame_w : 0);
    double border_y = toplevel.scene_tree->node.y + ((edges & WLR_EDGE_BOTTOM) ? frame_h : 0);
    wlr_box box { static_cast<int>(toplevel.scene_tree->node.x), static_cast<int>(toplevel.scene_tree->node.y), frame_w, frame_h };
    begin_grab(server, nullptr, &toplevel, mode, server.cursor->x - border_x, server.cursor->y - border_y, box, edges);
}

void forget_frame_press(Server& server, X11Toplevel& toplevel)
{
    if (server.frame_press.x11 == &toplevel)
        server.frame_press.x11 = nullptr;
    if (server.frame_press.x11_titlebar_toplevel == &toplevel) {
        server.frame_press.x11_titlebar_toplevel = nullptr;
        server.frame_press.titlebar_dragging = false;
        server.frame_press.double_click_pending = false;
    }
    if (server.frame_press.last_x11_titlebar_toplevel == &toplevel)
        server.frame_press.last_x11_titlebar_toplevel = nullptr;
}

static void x11_frame_button_action(X11Toplevel& toplevel, int button_index)
{
    switch (button_index) {
    case 0:
        wlr_xwayland_surface_close(toplevel.xsurface);
        break;
    case 1:
        x11_set_maximized(toplevel, !toplevel.maximized);
        break;
    case 2:
        wlr_xwayland_surface_set_minimized(toplevel.xsurface, true);
        break;
    default:
        break;
    }
}

bool handle_x11_frame_press(Server& server, uint32_t button, uint32_t time)
{
    auto hit = x11_hit_test_frame(server, server.cursor->x, server.cursor->y);
    auto* toplevel = hit.x11_toplevel;
    if (!toplevel)
        return false;
    if (button == BTN_RIGHT && hit.region == FrameRegion::Titlebar) {
        focus_x11_toplevel(server, toplevel);
        server.frame_press.x11_titlebar_toplevel = nullptr;
        server.frame_press.titlebar_dragging = false;
        server.frame_press.double_click_pending = false;
        open_window_menu(server, *toplevel, Gfx::IntPoint { static_cast<int>(server.cursor->x), static_cast<int>(server.cursor->y) });
        return true;
    }
    if (button == BTN_LEFT && hit.region == FrameRegion::Button) {
        server.frame_press.x11 = toplevel;
        server.frame_press.x11_button_index = hit.button_index;
        server.frame_press.x11_titlebar_toplevel = nullptr;
        server.frame_press.titlebar_dragging = false;
        server.frame_press.double_click_pending = false;
        toplevel->hovered_button = hit.button_index;
        toplevel->pressed_button = hit.button_index;
        x11_update_frame(*toplevel);
        return true;
    }
    if (button == BTN_LEFT && hit.region == FrameRegion::Titlebar) {
        focus_x11_toplevel(server, toplevel);
        bool same_window = server.frame_press.last_x11_titlebar_toplevel == toplevel
            && server.frame_press.last_titlebar_toplevel == nullptr;
        double dx = server.cursor->x - server.frame_press.last_titlebar_x;
        double dy = server.cursor->y - server.frame_press.last_titlebar_y;
        server.frame_press.double_click_pending = same_window
            && (time - server.frame_press.last_titlebar_time) < static_cast<uint32_t>(Config::input().mouse.double_click_speed)
            && (dx * dx + dy * dy) <= (6 * 6);
        server.frame_press.last_titlebar_toplevel = nullptr;
        server.frame_press.last_x11_titlebar_toplevel = toplevel;
        server.frame_press.last_titlebar_time = time;
        server.frame_press.last_titlebar_x = server.cursor->x;
        server.frame_press.last_titlebar_y = server.cursor->y;
        server.frame_press.x11_titlebar_toplevel = toplevel;
        server.frame_press.titlebar_press_x = server.cursor->x;
        server.frame_press.titlebar_press_y = server.cursor->y;
        server.frame_press.titlebar_dragging = false;
        return true;
    }
    if (button == BTN_LEFT && hit.region == FrameRegion::Border) {
        focus_x11_toplevel(server, toplevel);
        server.frame_press.x11_titlebar_toplevel = nullptr;
        server.frame_press.titlebar_dragging = false;
        server.frame_press.double_click_pending = false;
        x11_begin_interactive(*toplevel, CursorMode::Resize, hit.edges);
        return true;
    }
    return false;
}

void update_x11_titlebar_drag(Server& server)
{
    auto* toplevel = server.frame_press.x11_titlebar_toplevel;
    if (!toplevel || server.frame_press.titlebar_dragging)
        return;

    double const dx = server.cursor->x - server.frame_press.titlebar_press_x;
    double const dy = server.cursor->y - server.frame_press.titlebar_press_y;
    if ((dx * dx + dy * dy) < (titlebar_drag_threshold * titlebar_drag_threshold))
        return;

    server.frame_press.titlebar_dragging = true;
    server.frame_press.double_click_pending = false;
    server.frame_press.last_titlebar_toplevel = nullptr;
    server.frame_press.last_x11_titlebar_toplevel = nullptr;
    server.frame_press.last_titlebar_time = 0;
    x11_begin_titlebar_move(*toplevel, server.frame_press.titlebar_press_x, server.frame_press.titlebar_press_y);
}

void handle_x11_frame_release(Server& server, uint32_t button)
{
    if (server.frame_press.x11_titlebar_toplevel) {
        auto* toplevel = server.frame_press.x11_titlebar_toplevel;
        bool const dragging = server.frame_press.titlebar_dragging;
        bool const double_click = server.frame_press.double_click_pending;
        server.frame_press.x11_titlebar_toplevel = nullptr;
        server.frame_press.titlebar_dragging = false;
        server.frame_press.double_click_pending = false;
        if (!dragging && double_click) {
            x11_set_maximized(*toplevel, !toplevel->maximized);
            x11_update_frame(*toplevel);
        }
        return;
    }
    auto* toplevel = server.frame_press.x11;
    if (!toplevel)
        return;
    server.frame_press.x11 = nullptr;
    int index = server.frame_press.x11_button_index;
    server.frame_press.x11_button_index = -1;
    toplevel->pressed_button = -1;
    if (button != BTN_LEFT) {
        x11_update_frame(*toplevel);
        return;
    }
    // Act only if the release is still over the same button.
    auto hit = x11_hit_test_frame(server, server.cursor->x, server.cursor->y);
    bool same = hit.x11_toplevel == toplevel && hit.region == FrameRegion::Button && hit.button_index == index;
    if (same)
        x11_frame_button_action(*toplevel, index);
    x11_update_frame(*toplevel);
}

// Update the hovered titlebar button for the X11 window under the cursor.
void update_x11_button_hover(Server& server, double x, double y)
{
    auto hit = x11_hit_test_frame(server, x, y);
    for (auto& toplevel : server.x11_toplevels) {
        int hovered = (toplevel.ptr() == hit.x11_toplevel && hit.region == FrameRegion::Button) ? hit.button_index : -1;
        if (toplevel->hovered_button != hovered) {
            toplevel->hovered_button = hovered;
            if (toplevel->frame_decorated)
                x11_update_frame(*toplevel);
        }
    }
}

// WindowManager host hooks for X11 windows (Taskbar focus/minimize).
void hook_focus_x11(Server& server, X11Toplevel* toplevel)
{
    if (!toplevel)
        return;
    if (toplevel->xsurface->minimized)
        wlr_xwayland_surface_set_minimized(toplevel->xsurface, false);
    focus_x11_toplevel(server, toplevel);
    // SerenityOS: activating a window closes any fragile (popup/menu) window.
    dismiss_fragile_windows(server, "window activated"sv);
}

void hook_set_minimized_x11(Server&, X11Toplevel& toplevel, bool minimized)
{
    // A blocking modal dialog cannot be minimized (SerenityOS Window::is_modal()).
    if (minimized && toplevel.modal)
        return;
    wlr_xwayland_surface_set_minimized(toplevel.xsurface, minimized);
}
