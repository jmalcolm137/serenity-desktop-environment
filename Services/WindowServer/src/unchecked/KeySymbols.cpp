/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "KeySymbols.h"

#include <AK/ByteString.h>

#include "XkbCommon.h"

namespace KeySymbols {

u32 from_name(StringView name)
{
    auto bytes = name.to_byte_string();
    return xkb_keysym_from_name(bytes.characters(), XKB_KEYSYM_CASE_INSENSITIVE);
}

}
