/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/StringView.h>
#include <AK/Vector.h>

// Host helpers shared by the portal modules: the session environment, the state
// directory the portals own, and running the configured helper programs (the
// LibGUI dialogs, the session opener/notifier).
namespace Portal {

// A session environment variable, if set.
Optional<ByteString> environment(StringView name);

// Give a service that was not started by the compositor the session's Wayland
// socket name. The portal backend launches LibGUI dialogs; without it a dialog
// cannot open a Wayland connection and silently never appears.
void ensure_session_environment();

// $XDG_RUNTIME_DIR (or /tmp when the session has none).
ByteString runtime_dir();

// A private subdirectory in the portal's state directory (validated: one safe
// filename component, created 0700, never through a symlink). Empty on failure.
ByteString state_directory(StringView name);

// A file in the portal's state directory: SDE_STATE_DIR, else
// $XDG_CONFIG_HOME/sde, else $HOME/.config/sde. The directory is created.
ByteString state_file(StringView name);

// Application ids are data-plane keys and file names (secrets, USB grants,
// session restore). Accept only a non-empty, bounded, single path component:
// ASCII alphanumerics plus '.', '_', '-', '+' with no leading/trailing dot, no
// ".." component, no separators and no control characters.
bool valid_app_id(StringView app_id);

// Run a command, optionally capturing its (trimmed) stdout.
ErrorOr<Optional<ByteString>> run_command(Vector<ByteString> const& arguments, bool capture_stdout);

// The outcome of an asynchronous helper (a dialog or chooser). Callers must
// require succeeded() before treating stdout as a user decision: a crash, a
// nonzero exit, a signal or a cancelled request is never an approval.
struct HelperResult {
    bool spawn_failed { false };
    bool cancelled { false };
    bool exited_with_success { false };
    Optional<ByteString> output;

    bool succeeded() const { return !spawn_failed && !cancelled && exited_with_success && output.has_value(); }
};

// Decode an AccessDialog result: true = allow (exactly "0"), false = deny
// (exactly "1"), nullopt = spawn failure, cancellation or malformed output.
// Callers must treat nullopt as a refusal.
inline Optional<bool> helper_result_to_access_decision(HelperResult const& result)
{
    if (!result.succeeded())
        return {};
    auto const& output = result.output.value();
    if (output == "0"sv)
        return true;
    if (output == "1"sv)
        return false;
    return {};
}

// A running helper started by run_command_async(). terminate() asks it to exit
// (SIGTERM); its completion callback still runs once, marked cancelled, so the
// request it was answering can be replied to.
class AsyncCommandHandle : public RefCounted<AsyncCommandHandle> {
public:
    virtual ~AsyncCommandHandle() = default;
    virtual void terminate() = 0;
};

// Run a helper without blocking the event loop, delivering its (trimmed) stdout
// and exit status once it exits. A modal dialog must not stall the backend: while
// it is open the other portal calls keep being served (docs/15 §6.6). `on_done`
// runs on the event loop exactly once.
NonnullRefPtr<AsyncCommandHandle> run_command_async(Vector<ByteString> arguments, Function<void(HelperResult)> on_done);

// Start a command without waiting for it (fire and forget). Returns an error only
// when the process could not be started.
ErrorOr<void> spawn_async(Vector<ByteString> const& arguments);

// Run a short blocking operation (e.g. a D-Bus round trip to an optional
// service) on a worker thread while the portal event loop keeps serving calls.
// `work` runs on the worker; `on_done` runs on the event loop after `work`
// returns. The task owns both callbacks until the completion callback finishes.
void run_blocking_async(Function<void()> work, Function<void()> on_done);

}
