/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibXDG/PortalPolicy.h>

namespace XDG::PortalPolicy {

AccessDecision parse_access_dialog_output(StringView output)
{
    StringView text = output.trim_whitespace();
    if (text.length() == 1 && text[0] == '0')
        return AccessDecision::Allow;
    if (text.length() == 1 && text[0] == '1')
        return AccessDecision::Deny;
    return AccessDecision::Invalid;
}

Optional<size_t> parse_choice_index(StringView output, size_t count)
{
    StringView text = output.trim_whitespace();
    if (text.is_empty() || count == 0)
        return {};
    size_t value = 0;
    for (size_t i = 0; i < text.length(); ++i) {
        char character = text[i];
        if (character < '0' || character > '9')
            return {};
        size_t const digit = static_cast<size_t>(character - '0');
        if (value > (static_cast<size_t>(~static_cast<size_t>(0)) - digit) / 10)
            return {};
        value = value * 10 + digit;
    }
    if (value >= count)
        return {};
    return value;
}

u32 clamp_persist_mode(u32 requested)
{
    return requested <= 2 ? requested : 0;
}

bool valid_restore_vendor(StringView vendor)
{
    return vendor.length() == 3 && vendor[0] == 'S' && vendor[1] == 'D' && vendor[2] == 'E';
}

}
