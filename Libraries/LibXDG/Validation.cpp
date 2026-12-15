/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibXDG/Validation.h>

namespace XDG {

bool valid_app_id(StringView app_id)
{
    if (app_id.is_empty() || app_id.length() > 255)
        return false;
    if (app_id[0] == '.' || app_id[app_id.length() - 1] == '.')
        return false;
    for (size_t i = 0; i < app_id.length(); ++i) {
        char character = app_id[i];
        if (character == '.' && i + 1 < app_id.length() && app_id[i + 1] == '.')
            return false;
        bool const alpha_numeric = (character >= 'a' && character <= 'z')
            || (character >= 'A' && character <= 'Z')
            || (character >= '0' && character <= '9');
        if (!alpha_numeric && character != '.' && character != '_' && character != '-' && character != '+')
            return false;
    }
    return true;
}

bool valid_filename_component(StringView name)
{
    size_t const length = name.length();
    if (length == 0 || length > 255)
        return false;
    if (length == 1 && name[0] == '.')
        return false;
    if (length == 2 && name[0] == '.' && name[1] == '.')
        return false;
    for (size_t i = 0; i < length; ++i) {
        char character = name[i];
        if (character == '/' || character == '\\' || character == '\0' || character < 0x20 || character == 0x7f)
            return false;
    }
    return true;
}

}
