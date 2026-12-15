/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/StringView.h>
#include <AK/Vector.h>

namespace XDG {

// Split a simple command line into argv: whitespace separates words; single
// and double quotes group text; a backslash escapes the next character.
// There is no shell expansion (no variables, globs, pipes or redirection).
// Returns nullopt for an empty or syntactically invalid command line.
Optional<Vector<ByteString>> split_command_line(StringView command);

// Launch an argv detached in its own session with stdio on /dev/null. The
// parent waits only for the short-lived intermediate process, so the launched
// program never leaves a zombie behind.
ErrorOr<void> spawn_detached(Vector<ByteString> const& argv, Optional<ByteString> working_directory = {});

}
