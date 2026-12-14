/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// The minimal wlroots/wayland types the compositor model needs. Policy headers
// include this instead of the full boundary header; only src/unchecked/ may
// include the raw C headers.
extern "C" {
#include <wayland-server-core.h>
#include <wlr/util/box.h>
#include <wlr/types/wlr_input_device.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>
}
