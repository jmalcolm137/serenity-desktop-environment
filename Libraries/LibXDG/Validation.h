/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>

// Pure validation of identifiers that cross process boundaries and become file
// names or permission-store keys. Shared by the portal backend and the
// compositor so both enforce exactly the same rules.
namespace XDG {

// A non-empty, bounded, single path component: ASCII alphanumerics plus '.',
// '_', '-', '+' with no leading/trailing dot, no ".." sequence, no separators
// and no control characters.
bool valid_app_id(StringView app_id);

// One safe file name component (no path separators, dot components or control
// characters) for a portal-supplied file name.
bool valid_filename_component(StringView name);

}
