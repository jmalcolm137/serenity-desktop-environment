/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "ConfigRules.h"
#include "unchecked/KeySymbols.h"
#include "unchecked/XkbCommon.h"

#include <AK/Math.h>
#include <AK/StringUtils.h>

namespace ConfigRules {

using Config::ModAlt;
using Config::ModCtrl;
using Config::ModShift;
using Config::ModSuper;

bool parse_key_combo(StringView combo, u32& keysym, u32& modifiers)
{
    keysym = 0;
    modifiers = 0;
    bool saw_key = false;

    // Parse by index: a range-for over split_view() holds an iterator that
    // safe-cxx cannot prove outlives the temporary view.
    size_t start = 0;
    while (start <= combo.length()) {
        auto const plus = combo.find('+', start);
        size_t const end = plus.value_or(combo.length());
        auto token = combo.substring_view(start, end - start).trim_whitespace();
        if (!token.is_empty()) {
            if (token == "Ctrl")
                modifiers |= ModCtrl;
            else if (token == "Alt")
                modifiers |= ModAlt;
            else if (token == "Shift")
                modifiers |= ModShift;
            else if (token == "Super" || token == "Logo" || token == "Meta")
                modifiers |= ModSuper;
            else {
                if (saw_key)
                    return false;
                keysym = KeySymbols::from_name(token);
                if (keysym == XKB_KEY_NoSymbol)
                    return false;
                saw_key = true;
            }
        }
        if (!plus.has_value())
            break;
        start = end + 1;
    }
    return saw_key && modifiers != 0;
}

Optional<double> parse_output_scale(StringView text)
{
    auto trimmed = text.trim_whitespace();
    if (trimmed.is_empty())
        return {};
    auto parsed = AK::StringUtils::convert_to_floating_point<double>(trimmed);
    if (!parsed.has_value())
        return {};
    double const value = *parsed;
    if (value < 0.0 || (value != 0.0 && (value < 0.5 || value > 4.0)))
        return {};
    return value;
}

Optional<bool> parse_bool(StringView text)
{
    auto lower = text.trim_whitespace().to_lowercase_string();
    if (lower.is_empty())
        return {};
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on")
        return true;
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off")
        return false;
    return {};
}

double clamp_acceleration(double value, Config::InputRanges const& ranges)
{
    if (ranges.accel_min > ranges.accel_max)
        return value; // A backwards range is ignored, not enforced.
    if (value < ranges.accel_min)
        return ranges.accel_min;
    if (value > ranges.accel_max)
        return ranges.accel_max;
    return value;
}

int clamp_scroll_step(int value, Config::InputRanges const& ranges)
{
    if (value < 0 || static_cast<u32>(value) < ranges.scroll_step_min)
        return static_cast<int>(ranges.scroll_step_min);
    return value;
}

int clamp_double_click_speed(int value, Config::InputRanges const& ranges)
{
    if (ranges.double_click_min > ranges.double_click_max)
        return value;
    if (value < ranges.double_click_min)
        return ranges.double_click_min;
    if (value > ranges.double_click_max)
        return ranges.double_click_max;
    return value;
}

}
