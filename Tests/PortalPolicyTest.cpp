/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Unit tests for the pure portal policy module: dialog decisions, chooser
// indexes, persist-mode clamping and restore vendors.

#include <AK/Format.h>
#include <LibMain/Main.h>
#include <LibXDG/PortalPolicy.h>

using namespace XDG::PortalPolicy;

namespace {

int g_failures = 0;

void expect(bool condition, char const* what)
{
    if (condition)
        outln("  ok: {}", what);
    else {
        outln("  FAIL: {}", what);
        ++g_failures;
    }
}

}

ErrorOr<int> serenity_main(Main::Arguments)
{
    outln("=== access dialog decisions ===");
    expect(parse_access_dialog_output("0"sv) == AccessDecision::Allow, "exact 0 allows");
    expect(parse_access_dialog_output(" 1\n"sv) == AccessDecision::Deny, "whitespace around 1 denies");
    expect(parse_access_dialog_output(""sv) == AccessDecision::Invalid, "empty is invalid");
    expect(parse_access_dialog_output("not-a-decision"sv) == AccessDecision::Invalid, "garbage is invalid");
    expect(parse_access_dialog_output("LibWM: diagnostic\n0"sv) == AccessDecision::Invalid, "diagnostics before a decision are invalid");
    expect(parse_access_dialog_output("-1"sv) == AccessDecision::Invalid, "negative is invalid");
    expect(parse_access_dialog_output("00"sv) == AccessDecision::Invalid, "padded zero is invalid");
    expect(parse_access_dialog_output("1\n0"sv) == AccessDecision::Invalid, "two answers are invalid");

    outln("=== chooser index ===");
    auto zero = parse_choice_index("0\n"sv, 3);
    expect(zero.has_value() && *zero == 0, "zero is accepted");
    auto last = parse_choice_index("2"sv, 3);
    expect(last.has_value() && *last == 2, "last index is accepted");
    expect(!parse_choice_index("3"sv, 3).has_value(), "out of range is rejected");
    expect(!parse_choice_index("-1"sv, 3).has_value(), "negative is rejected");
    expect(!parse_choice_index("abc"sv, 3).has_value(), "garbage is rejected");
    expect(!parse_choice_index("0"sv, 0).has_value(), "empty choice list rejects everything");
    expect(!parse_choice_index("99999999999999999999999"sv, 3).has_value(), "overflow is rejected");

    outln("=== persist mode and restore vendor ===");
    expect(clamp_persist_mode(0) == 0, "mode 0 stays 0");
    expect(clamp_persist_mode(1) == 1, "mode 1 stays 1");
    expect(clamp_persist_mode(2) == 2, "mode 2 stays 2");
    expect(clamp_persist_mode(3) == 0, "unknown mode falls back to 0");
    expect(valid_restore_vendor("SDE"sv), "SDE vendor accepted");
    expect(!valid_restore_vendor("sde"sv), "lowercase vendor rejected");
    expect(!valid_restore_vendor("SDE "sv), "padded vendor rejected");

    if (g_failures != 0) {
        outln("{} failure(s)", g_failures);
        return 1;
    }
    return 0;
}
