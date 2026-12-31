/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "Model.h"

// Pointer interaction with window chrome (titlebar buttons, titlebar drags and
// resize borders), mirroring SerenityOS's WindowFrame/Button state (Frame.cpp,
// XWaylandFrame.cpp).
// A titlebar click becomes a move only after the pointer has moved this far
// from the press point. This keeps a click a focus-only action and lets a
// double-click toggle maximize/restore on release.
constexpr double titlebar_drag_threshold = 4.0;

struct FramePressState {
    Toplevel* toplevel { nullptr };
    int button_index { -1 };
    // The X11 window whose frame button is held, and which one.
    X11Toplevel* x11 { nullptr };
    int x11_button_index { -1 };
    // A left press on a titlebar, waiting for motion to start a move or for
    // release to decide whether it was a double-click.
    Toplevel* titlebar_toplevel { nullptr };
    X11Toplevel* x11_titlebar_toplevel { nullptr };
    double titlebar_press_x { 0 };
    double titlebar_press_y { 0 };
    bool titlebar_dragging { false };
    Toplevel* last_titlebar_toplevel { nullptr };
    X11Toplevel* last_x11_titlebar_toplevel { nullptr };
    uint32_t last_titlebar_time { 0 };
    double last_titlebar_x { 0 };
    double last_titlebar_y { 0 };
    bool double_click_pending { false };
};
