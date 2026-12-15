/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Unit tests for the shared app-id and filename-component validation rules.

#include <AK/Format.h>
#include <LibMain/Main.h>
#include <LibXDG/Validation.h>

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
    outln("=== app ids ===");
    expect(XDG::valid_app_id("org.sde.App"sv), "dotted app id accepted");
    expect(!XDG::valid_app_id(".."sv), "dot-dot rejected");
    expect(!XDG::valid_app_id("a/b"sv), "slash rejected");
    expect(!XDG::valid_app_id("a\tb"sv), "tab rejected");
    expect(!XDG::valid_app_id("bad space"sv), "space rejected");

    outln("=== file name components ===");
    expect(XDG::valid_filename_component("report.txt"sv), "regular name accepted");
    expect(!XDG::valid_filename_component(""sv), "empty name rejected");
    expect(!XDG::valid_filename_component("."sv), "dot rejected");
    expect(!XDG::valid_filename_component(".."sv), "dot-dot rejected");
    expect(!XDG::valid_filename_component("../escape"sv), "path traversal rejected");
    expect(!XDG::valid_filename_component("dir/file"sv), "slash rejected");
    expect(!XDG::valid_filename_component("dir\\file"sv), "backslash rejected");
    expect(!XDG::valid_filename_component("bad\nname"sv), "newline rejected");

    if (g_failures != 0) {
        outln("{} failure(s)", g_failures);
        return 1;
    }
    return 0;
}
