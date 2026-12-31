/*
 * Copyright (c) 2026, the Serenity Desktop Environment developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "Compositor.h"

void toplevel_report_position(Toplevel& toplevel);
void layer_report_position(LayerSurface& layer);
void toplevel_begin_interactive(Toplevel& toplevel, CursorMode mode, uint32_t edges);
// Start a titlebar move whose press point was (origin_x, origin_y). When the
// window is maximized, restore it around the pointer without losing that offset.
void toplevel_begin_titlebar_move(Toplevel& toplevel, double origin_x, double origin_y);
void toplevel_close(Toplevel& toplevel);
void set_toplevel_minimized(Server& server, Toplevel& toplevel, bool minimized);
void toplevel_maximize_on_primary(Toplevel& toplevel);
void toplevel_toggle_maximized(Toplevel& toplevel);
void toplevel_toggle_minimized(Toplevel& toplevel);

void initialize_xdg_shell(Server&);

// Unhook the listeners initialize wired, before the objects they listen on go.
void finish_xdg_shell(Server&);
