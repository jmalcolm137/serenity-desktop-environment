/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Host helpers shared by the portal modules (see host.h).

#include "host.h"

#include <AK/Array.h>
#include <AK/Debug.h>
#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/StringBuilder.h>
#include <AK/Vector.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Notifier.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Portal {

Optional<ByteString> environment(StringView name)
{
    if (auto value = Core::Environment::get(name); value.has_value())
        return value->to_byte_string();
    return {};
}

void ensure_session_environment()
{
    auto wayland_display = environment("WAYLAND_DISPLAY"sv);
    if (wayland_display.has_value() && !wayland_display->is_empty())
        return;
    auto session_display = environment("SDE_SESSION_DISPLAY"sv);
    if (session_display.has_value() && !session_display->is_empty())
        (void)setenv("WAYLAND_DISPLAY", session_display->characters(), 1);
}

ByteString runtime_dir()
{
    if (auto value = environment("XDG_RUNTIME_DIR"sv); value.has_value() && !value->is_empty())
        return value.value();
    return ByteString { "/tmp" };
}

ByteString state_file(StringView name)
{
    ByteString base;
    if (auto state = environment("SDE_STATE_DIR"sv); state.has_value() && !state->is_empty())
        base = state.value();
    else if (auto config = environment("XDG_CONFIG_HOME"sv); config.has_value() && !config->is_empty())
        base = ByteString::formatted("{}/sde", config.value());
    else if (auto home = environment("HOME"sv); home.has_value() && !home->is_empty())
        base = ByteString::formatted("{}/.config/sde", home.value());
    else
        base = ByteString { "/tmp/sde" };

    (void)Core::System::mkdir(base, 0700);
    return ByteString::formatted("{}/{}", base, name);
}

ErrorOr<Optional<ByteString>> run_command(Vector<ByteString> const& arguments, bool capture_stdout)
{
    if (arguments.is_empty())
        return Error::from_errno(EINVAL);

    // Core::Process::spawn puts the executable in argv[0] itself, so the
    // arguments it is given are the ones *after* argv[0].
    Vector<ByteString> child_arguments;
    for (size_t i = 1; i < arguments.size(); ++i)
        child_arguments.append(arguments[i]);

    Core::ProcessSpawnOptions options {
        .name = arguments.first(),
        .executable = arguments.first(),
        .search_for_executable_in_path = true,
        .arguments = child_arguments,
    };

    int read_fd = -1;
    int write_fd = -1;
    if (capture_stdout) {
        auto pipe = TRY(Core::System::pipe2(O_CLOEXEC));
        read_fd = pipe[0];
        write_fd = pipe[1];
        options.file_actions.append(Core::FileAction::DuplicateFile { write_fd, STDOUT_FILENO });
        options.file_actions.append(Core::FileAction::CloseFile { read_fd });
    }

    auto process = TRY(Core::Process::spawn(options));
    if (write_fd >= 0)
        ::close(write_fd);

    Optional<ByteString> output;
    if (read_fd >= 0) {
        auto file = TRY(Core::File::adopt_fd(read_fd, Core::File::OpenMode::Read));
        auto contents = TRY(file->read_until_eof());
        StringView text { reinterpret_cast<char const*>(contents.data()), contents.size() };
        output = text.trim_whitespace().to_byte_string();
    }

    (void)process.wait_for_termination();
    return output;
}

namespace {

// One in-flight asynchronous command. Held in running_commands() for its whole
// life, so the notifier callback always has a valid object, and released a turn
// after the callback (destroying a notifier from inside its own dispatch is not
// safe).
struct AsyncCommand final : public AsyncCommandHandle {
    explicit AsyncCommand(Core::Process&& process)
        : process(move(process))
    {
    }

    Core::Process process;
    Function<void(Optional<ByteString>)> on_done;
    RefPtr<Core::Notifier> notifier;
    RefPtr<Core::Notifier> reap_notifier;
    RefPtr<Core::Timer> reap_timer;
    StringBuilder buffer;
    int read_fd { -1 };
    int pid_fd { -1 };
    bool terminated { false };
    bool completed { false };

    // Send the helper SIGTERM and let its pipe hit EOF: the normal completion
    // path then delivers a null result and reaps it. Don't close the read end
    // here, so a helper that is mid-write cannot turn the kill into a signal.
    void terminate() override
    {
        // The pid may already have been reaped (and possibly reused) after the
        // helper finished, so only signal a command that is still waiting.
        if (terminated || completed)
            return;
        terminated = true;
        auto pid = process.pid();
        if (pid > 0)
            ::kill(pid, SIGTERM);
    }

    ~AsyncCommand()
    {
        if (reap_notifier)
            reap_notifier->close();
        if (pid_fd >= 0)
            ::close(pid_fd);
    }
};

// The handle returned when there is nothing to terminate (the helper never
// started, or it already finished).
struct FinishedCommand final : public AsyncCommandHandle {
    void terminate() override { }
};

NonnullRefPtr<AsyncCommandHandle> finished_command()
{
    return adopt_ref(*new FinishedCommand);
}

Vector<NonnullRefPtr<AsyncCommand>>& running_commands()
{
    static Vector<NonnullRefPtr<AsyncCommand>> commands;
    return commands;
}

void drop_command(AsyncCommand* command_pointer)
{
    auto& commands = running_commands();
    for (size_t i = 0; i < commands.size(); ++i) {
        if (commands[i].ptr() == command_pointer) {
            commands.remove(i);
            return;
        }
    }
}

// waitpid(WNOHANG): reaped (pid), still running (0), or already gone (ECHILD).
bool try_reap(pid_t pid)
{
    int status = 0;
    pid_t reaped = ::waitpid(pid, &status, WNOHANG);
    return reaped == pid || (reaped < 0 && errno == ECHILD);
}

// Reap the finished helper without ever blocking the backend (docs/15 §6.6). Its
// output has already been delivered and the exit status is unused, so this exists
// only to avoid a zombie: WNOHANG now, and — in the rare case the pipe hit EOF
// while the child is still alive — poll it off a short timer until it exits. The
// command stays pinned in running_commands() until then.
void reap_then_drop(AsyncCommand& command)
{
    auto* command_pointer = &command;
    auto pid = command.process.pid();

    if (try_reap(pid)) {
        // Drop on the next loop turn: our notifier is being dispatched right now,
        // so destroying it (and the command that owns it) here would be unsafe.
        Core::deferred_invoke([command_pointer] { drop_command(command_pointer); });
        return;
    }

#ifdef SYS_pidfd_open
    // Event-driven child exit notification (zero polling wakeups).
    int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
    if (pidfd >= 0) {
        if (try_reap(pid)) {
            ::close(pidfd);
            Core::deferred_invoke([command_pointer] { drop_command(command_pointer); });
            return;
        }
        command.pid_fd = pidfd;
        command.reap_notifier = Core::Notifier::construct(pidfd, Core::Notifier::Type::Read);
        command.reap_notifier->on_activation = [command_pointer, pid] {
            if (!try_reap(pid))
                return;
            command_pointer->reap_notifier->close();
            Core::deferred_invoke([command_pointer] { drop_command(command_pointer); });
        };
        return;
    }
#endif

    command.reap_timer = Core::Timer::create_repeating(50, [command_pointer, pid] {
        if (!try_reap(pid))
            return;
        // Stop the timer before dropping the command that owns it (it is firing
        // right now), and defer the drop to the next loop turn.
        command_pointer->reap_timer->stop();
        Core::deferred_invoke([command_pointer] { drop_command(command_pointer); });
    });
    command.reap_timer->start();
}

void async_command_readable(AsyncCommand& command)
{
    char chunk[4096];
    for (;;) {
        ssize_t read_count = ::read(command.read_fd, chunk, sizeof(chunk));
        if (read_count > 0) {
            command.buffer.append(StringView { chunk, static_cast<size_t>(read_count) });
            continue;
        }
        if (read_count < 0 && errno == EINTR)
            continue;
        if (read_count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        break; // EOF (or a read error): the helper is finishing
    }

    // The output is complete at EOF, so close the pipe/notifier and deliver it now.
    if (command.notifier)
        command.notifier->close();
    if (command.read_fd >= 0) {
        ::close(command.read_fd);
        command.read_fd = -1;
    }

    auto output = Optional<ByteString> { command.buffer.string_view().trim_whitespace().to_byte_string() };
    command.completed = true;
    auto on_done = move(command.on_done);
    on_done(output);

    reap_then_drop(command);
}

}

NonnullRefPtr<AsyncCommandHandle> run_command_async(Vector<ByteString> arguments, Function<void(Optional<ByteString>)> on_done)
{
    if (arguments.is_empty()) {
        on_done(Optional<ByteString> {});
        return finished_command();
    }

    Vector<ByteString> child_arguments;
    for (size_t i = 1; i < arguments.size(); ++i)
        child_arguments.append(arguments[i]);

    Core::ProcessSpawnOptions options {
        .name = arguments.first(),
        .executable = arguments.first(),
        .search_for_executable_in_path = true,
        .arguments = child_arguments,
    };

    auto pipe = Core::System::pipe2(O_CLOEXEC | O_NONBLOCK);
    if (pipe.is_error()) {
        on_done(Optional<ByteString> {});
        return finished_command();
    }
    int read_fd = pipe.value()[0];
    int write_fd = pipe.value()[1];
    options.file_actions.append(Core::FileAction::DuplicateFile { write_fd, STDOUT_FILENO });
    options.file_actions.append(Core::FileAction::CloseFile { read_fd });

    auto process = Core::Process::spawn(options);
    ::close(write_fd);
    if (process.is_error()) {
        ::close(read_fd);
        dbgln("Portal: failed to spawn '{}': {}", arguments.first(), process.error());
        on_done(Optional<ByteString> {});
        return finished_command();
    }

    auto command = adopt_ref(*new AsyncCommand(process.release_value()));
    command->on_done = move(on_done);
    command->read_fd = read_fd;
    auto* command_pointer = command.ptr();
    command->notifier = Core::Notifier::construct(read_fd, Core::Notifier::Type::Read);
    command->notifier->on_activation = [command_pointer] { async_command_readable(*command_pointer); };
    running_commands().append(command);
    return command;
}

ErrorOr<void> spawn_async(Vector<ByteString> const& arguments)
{
    if (arguments.is_empty())
        return Error::from_errno(EINVAL);

    // Core::Process::spawn puts the executable in argv[0] itself, so the arguments
    // it is given are the ones *after* argv[0].
    Vector<ByteString> child_arguments;
    for (size_t i = 1; i < arguments.size(); ++i)
        child_arguments.append(arguments[i]);

    Core::ProcessSpawnOptions options {
        .name = arguments.first(),
        .executable = arguments.first(),
        .search_for_executable_in_path = true,
        .arguments = child_arguments,
    };
    auto process = TRY(Core::Process::spawn(options));
    // We do not wait for it: it is a helper (an opener, a launcher) whose exit
    // status says nothing about the request.
    (void)process.disown();
    return {};
}

}
