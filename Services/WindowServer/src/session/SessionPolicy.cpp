/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "SessionPolicy.h"

namespace SessionPolicy {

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

LockLossAction lock_loss_action(bool was_locked, bool explicit_unlock, bool respawn_attempted)
{
    if (!was_locked || explicit_unlock)
        return LockLossAction::Unlock;
    if (!respawn_attempted)
        return LockLossAction::HoldLockAndRespawn;
    return LockLossAction::HoldLock;
}

}
