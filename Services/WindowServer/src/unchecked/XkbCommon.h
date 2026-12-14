/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// The unchecked xkbcommon C header. Config/keybinding code that only needs
// keysyms includes this, not the full wlroots boundary.
extern "C" {
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>
}
