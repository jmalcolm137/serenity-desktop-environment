/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>

// Pure session policy decisions shared by the unchecked compositor session
// code: which application ids may enter the restore record, and what the lock
// layer must do when a locker disconnects.
namespace SessionPolicy {

// An application id recorded for restore must be one safe file-name component
// (no separators, dot components, control characters or oversized ids).
bool valid_app_id(StringView app_id);

enum class LockLossAction {
    Unlock, // explicit unlock, or the session was not locked
    HoldLock, // remain covered/locked but do not respawn again
    HoldLockAndRespawn, // remain locked and try the locker once more
};

LockLossAction lock_loss_action(bool was_locked, bool explicit_unlock, bool respawn_attempted);

}
