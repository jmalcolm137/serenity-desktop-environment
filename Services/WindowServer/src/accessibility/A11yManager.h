/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>

struct Server;

// org.freedesktop.a11y.Manager: the compositor half of Linux accessibility.
//
// A Wayland client only sees the keys typed into its own windows, so a screen
// reader cannot receive its own keybindings. at-spi2-core builds its input
// device from this session-bus object: KeyboardMonitor for key watching and
// grabbing, PointerLocator for mouse review. See docs/29-accessibility.md.
namespace A11y {

void initialize(Server&);
void finish();

struct KeyEvent {
    bool pressed { false };
    u32 state { 0 };   // XKB modifier mask (effective)
    u32 keysym { 0 };  // XKB keysym
    u32 unichar { 0 }; // character typed, 0 if none
    u16 keycode { 0 }; // XKB keycode (kernel code + 8)
};

enum class Disposition {
    Pass,  // the monitor is not interested; handle the key normally
    Watch, // reported to watchers, but still handled normally
    Grab,  // reported to the grabbing clients, and not handled otherwise
};

Disposition handle_key(KeyEvent const&, bool session_locked);
void pointer_moved();

}
