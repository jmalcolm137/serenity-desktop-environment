/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Unit tests for the compositor's pure session policy: application-id
// validation for the restore record and the fail-closed lock-loss decision.

#include <AK/Format.h>
#include <LibMain/Main.h>

#include "SessionPolicy.h"

using namespace SessionPolicy;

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
    outln("=== session app-id validation ===");
    expect(valid_app_id("TextEditor"sv), "simple component accepted");
    expect(valid_app_id("org.sde.Test-1_+"sv), "dotted app id accepted");
    expect(!valid_app_id(""sv), "empty id rejected");
    expect(!valid_app_id("."sv), "dot rejected");
    expect(!valid_app_id(".."sv), "dot-dot rejected");
    expect(!valid_app_id(".hidden"sv), "leading dot rejected");
    expect(!valid_app_id("trailing."sv), "trailing dot rejected");
    expect(!valid_app_id("a..b"sv), "dot-dot sequence rejected");
    expect(!valid_app_id("../escape"sv), "path traversal rejected");
    expect(!valid_app_id("foo/bar"sv), "slash rejected");
    expect(!valid_app_id("foo\\bar"sv), "backslash rejected");
    expect(!valid_app_id("foo bar"sv), "space rejected");
    expect(!valid_app_id("foo\nbar"sv), "newline rejected");

    outln("=== lock-loss decision ===");
    expect(lock_loss_action(false, false, false) == LockLossAction::Unlock, "unlocked session unlocks");
    expect(lock_loss_action(true, true, false) == LockLossAction::Unlock, "explicit unlock unlocks");
    expect(lock_loss_action(true, false, false) == LockLossAction::HoldLockAndRespawn, "crashed locker stays locked and respawns once");
    expect(lock_loss_action(true, false, true) == LockLossAction::HoldLock, "second loss stays locked without respawning");

    if (g_failures != 0) {
        outln("{} failure(s)", g_failures);
        return 1;
    }
    return 0;
}
