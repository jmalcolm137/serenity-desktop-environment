/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/StringView.h>
#include <AK/Types.h>

// Pure portal reply/permission policy shared by the portal transport code and
// its unit tests. No D-Bus, no portal values, no event loop: these functions
// turn helper output and restore metadata into allow/deny/cancel decisions.
namespace XDG::PortalPolicy {

enum class AccessDecision {
    Allow,
    Deny,
    Invalid,
};

// Access dialog stdout: only an exact "0" (allow) or "1" (deny) is a decision.
// Diagnostics, empty output and anything else are Invalid, never allow.
AccessDecision parse_access_dialog_output(StringView output);

// A source chooser's selected index: a non-negative decimal index below
// `count`; anything malformed or out of range is rejected.
Optional<size_t> parse_choice_index(StringView output, size_t count);

// Freedesktop persist modes are 0 (none), 1 (transient) and 2 (persistent).
// An unknown value falls back to 0 rather than persisting unexpectedly.
u32 clamp_persist_mode(u32 requested);

// The vendor tag of the SDE's self-contained restore_data envelope. It is a
// format identifier only, not proof of user consent.
bool valid_restore_vendor(StringView vendor);

}
