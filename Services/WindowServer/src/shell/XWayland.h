/*
 * Copyright (c) 2026, the Serenity Desktop Environment developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "Compositor.h"

X11Toplevel* x11_toplevel_for_wlr_surface(Server& server, wlr_surface* surface);
bool x11_surface_at(Server& server, double lx, double ly, wlr_surface** surface, double* sx, double* sy);
void focus_x11_toplevel(Server& server, X11Toplevel* toplevel);
// Apply a client's initial or requested _NET_WM_STATE geometry.
void x11_set_maximized(X11Toplevel& toplevel, bool maximized);
// Restore a maximized X11 window under the cursor for a titlebar drag.
void x11_restore_maximized_for_move(X11Toplevel& toplevel, double origin_x, double origin_y, double cursor_x, double cursor_y);
void x11_set_fullscreen(X11Toplevel& toplevel, bool fullscreen);
wlr_surface* window_surface_at(Server& server, double lx, double ly, double* sx, double* sy);
void focus_window_at(Server& server, double lx, double ly);

// Tell the X server the usable area(s) (_NET_WORKAREA), after the layer
// surfaces have reserved theirs.
void update_xwayland_workareas(Server& server);
void initialize_xwayland(Server&);
// Unhook the listeners initialize wired, before the objects they listen on go.
void finish_xwayland(Server&);
