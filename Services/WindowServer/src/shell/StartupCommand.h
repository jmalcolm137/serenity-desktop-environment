/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/StringView.h>
#include <AK/Vector.h>

// Split the compositor's `-s` startup command into its ` & `-separated command
// pieces, trimmed. The caller spawns each piece as argv (no shell).
namespace StartupCommand {

Vector<ByteString> split(StringView command);

}
