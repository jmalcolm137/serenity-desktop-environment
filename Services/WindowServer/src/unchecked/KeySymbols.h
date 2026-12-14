/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>
#include <AK/Types.h>

namespace KeySymbols {

// The unchecked xkbcommon keysym lookup. The checked config rules call it
// through this trusted boundary.
#if defined(__SAFE_CXX__)
__unsafe
#endif
u32 from_name(StringView name);

}
