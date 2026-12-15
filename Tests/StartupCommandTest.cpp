/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Unit tests for splitting the compositor's `-s` startup command on ` & `.

#include <AK/Format.h>
#include <LibMain/Main.h>

#include "StartupCommand.h"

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
    auto const one = StartupCommand::split("Taskbar --foo"sv);
    expect(one.size() == 1 && one[0] == "Taskbar --foo", "a single command is kept whole");

    auto const many = StartupCommand::split("  A one  &  B two & C  "sv);
    expect(many.size() == 3, "ampersand-separated commands split into three");
    expect(many.size() == 3 && many[0] == "A one" && many[1] == "B two" && many[2] == "C", "pieces are trimmed");
    expect(StartupCommand::split("   &  "sv).is_empty(), "empty pieces are ignored");
    expect(StartupCommand::split(""sv).is_empty(), "empty command has no pieces");

    if (g_failures != 0) {
        outln("{} failure(s)", g_failures);
        return 1;
    }
    return 0;
}
