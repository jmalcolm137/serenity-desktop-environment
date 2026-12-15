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
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Notifier.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibCore/Timer.h>
#include <LibThreading/Thread.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static bool ensure_private_directory(ByteString const& path)
{
    if (path.is_empty() || !path.starts_with('/'))
        return false;
    struct stat status {};
    if (::lstat(path.characters(), &status) == 0) {
        if (S_ISLNK(status.st_mode) || !S_ISDIR(status.st_mode) || status.st_uid != getuid())
            return false;
        return ::chmod(path.characters(), 0700) == 0;
    }
    if (errno != ENOENT)
        return false;
    if (auto result = Core::Directory::create(path, Core::Directory::CreateDirectories::Yes, 0700); result.is_error())
        return false;
    if (::lstat(path.characters(), &status) != 0)
        return false;
    return !S_ISLNK(status.st_mode) && S_ISDIR(status.st_mode) && status.st_uid == getuid();
}

static ByteString temporary_private_directory(StringView prefix)
{
    ByteString base;
    if (auto tmp = environment("TMPDIR"sv); tmp.has_value() && tmp->starts_with('/'))
        base = tmp.value();
    else
        base = ByteString { "/tmp" };
    auto pattern = ByteString::formatted("{}/{}-XXXXXX", base, prefix);
    Vector<char> buffer;
    buffer.resize(pattern.length() + 1);
    memcpy(buffer.data(), pattern.characters(), pattern.length() + 1);
    char* created = ::mkdtemp(buffer.data());
    if (!created)
        return {};
    ::chmod(created, 0700);
    return ByteString { created };
}

ByteString runtime_dir()
{
    if (auto value = environment("XDG_RUNTIME_DIR"sv); value.has_value() && !value->is_empty()) {
        if (ensure_private_directory(value.value()))
            return value.value();
        return {};
    }
    static ByteString fallback;
    if (fallback.is_empty())
        fallback = temporary_private_directory("sde-portal-runtime"sv);
    return fallback;
}

static ByteString state_base_dir()
{
    ByteString base;
    if (auto state = environment("SDE_STATE_DIR"sv); state.has_value() && !state->is_empty())
        base = state.value();
    else if (auto config = environment("XDG_CONFIG_HOME"sv); config.has_value() && !config->is_empty())
        base = ByteString::formatted("{}/sde", config.value());
    else if (auto home = environment("HOME"sv); home.has_value() && !home->is_empty())
        base = ByteString::formatted("{}/.config/sde", home.value());
    else {
        static ByteString fallback;
        if (fallback.is_empty())
            fallback = temporary_private_directory("sde-portal-state"sv);
        base = fallback;
    }
    if (!ensure_private_directory(base))
        return {};
    return base;
}

static bool safe_component(StringView name)
{
    if (name.is_empty() || name.length() > 255 || name == "."sv || name == ".."sv)
        return false;
    if (name.contains(".."sv))
        return false;
    for (unsigned char character : name) {
        if (character == '/' || character == '\\' || character < 0x20 || character == 0x7f)
            return false;
    }
    return true;
}

ByteString state_directory(StringView name)
{
    auto base = state_base_dir();
    if (base.is_empty() || !safe_component(name))
        return {};
    auto path = ByteString::formatted("{}/{}", base, name);
    if (!ensure_private_directory(path))
        return {};
    return path;
}

ByteString state_file(StringView name)
{
    auto base = state_base_dir();
    if (base.is_empty() || !safe_component(name))
        return {};
    return ByteString::formatted("{}/{}", base, name);
}

bool valid_app_id(StringView app_id)
{
    if (app_id.is_empty() || app_id.length() > 255)
        return false;
    if (app_id[0] == '.' || app_id[app_id.length() - 1] == '.')
        return false;
    if (app_id.contains(".."sv))
        return false;
    for (unsigned char character : app_id) {
        bool const alpha_numeric = (character >= 'a' && character <= 'z')
            || (character >= 'A' && character <= 'Z')
            || (character >= '0' && character <= '9');
        if (!alpha_numeric && character != '.' && character != '_' && character != '-' && character != '+')
            return false;
    }
    return true;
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
    Function<void(HelperResult)> on_done;
    RefPtr<Core::Notifier> notifier;
    RefPtr<Core::Notifier> reap_notifier;
    RefPtr<Core::Timer> reap_timer;
    StringBuilder buffer;
    int read_fd { -1 };
    int pid_fd { -1 };
    bool terminated { false };
    bool completed { false };
    bool pipe_eof { false };
    bool reap_watcher_armed { false };

    // Send the helper SIGTERM and let its pipe hit EOF: the normal completion
    // path then delivers a cancelled result and reaps it. Don't close the read
    // end here, so a helper that is mid-write cannot turn the kill into a signal.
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

enum class ReapState {
    Running,
    Exited,
    Unknown,
};

// waitpid(WNOHANG): still running, exited with status, or already gone/unknown.
ReapState try_reap(pid_t pid, int& status)
{
    for (;;) {
        pid_t reaped = ::waitpid(pid, &status, WNOHANG);
        if (reaped == pid)
            return ReapState::Exited;
        if (reaped == 0)
            return ReapState::Running;
        if (errno == EINTR)
            continue;
        return ReapState::Unknown;
    }
}

void try_complete_command(AsyncCommand& command);

void arm_reap_watcher(AsyncCommand& command)
{
    if (command.reap_watcher_armed)
        return;
    command.reap_watcher_armed = true;
    auto* command_pointer = &command;
    auto pid = command.process.pid();

#ifdef SYS_pidfd_open
    // Event-driven child exit notification (zero polling wakeups).
    int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
    if (pidfd >= 0) {
        command.pid_fd = pidfd;
        command.reap_notifier = Core::Notifier::construct(pidfd, Core::Notifier::Type::Read);
        command.reap_notifier->on_activation = [command_pointer] {
            command_pointer->reap_notifier->close();
            try_complete_command(*command_pointer);
        };
        return;
    }
#endif

    command.reap_timer = Core::Timer::create_repeating(20, [command_pointer] {
        try_complete_command(*command_pointer);
    });
    command.reap_timer->start();
}

void complete_command(AsyncCommand& command, bool exited_successfully, Optional<ByteString> output)
{
    if (command.completed)
        return;
    command.completed = true;
    if (command.reap_notifier)
        command.reap_notifier->close();
    if (command.reap_timer)
        command.reap_timer->stop();
    if (command.pid_fd >= 0) {
        ::close(command.pid_fd);
        command.pid_fd = -1;
    }

    HelperResult result;
    result.spawn_failed = false;
    result.cancelled = command.terminated;
    result.exited_with_success = exited_successfully;
    result.output = move(output);

    auto on_done = move(command.on_done);
    // Defer the drop: a callback can destroy things this command owns or be
    // running from inside its own notifier dispatch.
    Core::deferred_invoke([command_pointer = &command] { drop_command(command_pointer); });
    if (on_done)
        on_done(move(result));
}

void try_complete_command(AsyncCommand& command)
{
    if (command.completed || !command.pipe_eof)
        return;

    int status = 0;
    auto state = try_reap(command.process.pid(), status);
    if (state == ReapState::Running) {
        arm_reap_watcher(command);
        return;
    }

    bool exited_successfully = state == ReapState::Exited && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    auto output = Optional<ByteString> { command.buffer.string_view().trim_whitespace().to_byte_string() };
    complete_command(command, exited_successfully, move(output));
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

    // The output is complete at EOF. Keep the command alive until the child has
    // exited so the caller sees the real exit status, not just stdout.
    if (command.notifier)
        command.notifier->close();
    if (command.read_fd >= 0) {
        ::close(command.read_fd);
        command.read_fd = -1;
    }
    command.pipe_eof = true;
    try_complete_command(command);
}

}

NonnullRefPtr<AsyncCommandHandle> run_command_async(Vector<ByteString> arguments, Function<void(HelperResult)> on_done)
{
    if (arguments.is_empty()) {
        HelperResult result;
        result.spawn_failed = true;
        on_done(move(result));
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
        HelperResult result;
        result.spawn_failed = true;
        on_done(move(result));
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
        HelperResult result;
        result.spawn_failed = true;
        on_done(move(result));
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

namespace {

struct DetachedCommand {
    explicit DetachedCommand(Core::Process&& process)
        : process(move(process))
    {
    }

    ~DetachedCommand()
    {
        if (reap_notifier)
            reap_notifier->close();
        if (pid_fd >= 0)
            ::close(pid_fd);
    }

    Core::Process process;
    RefPtr<Core::Notifier> reap_notifier;
    RefPtr<Core::Timer> reap_timer;
    int pid_fd { -1 };
    bool reap_watcher_armed { false };
};

Vector<NonnullOwnPtr<DetachedCommand>>& detached_commands()
{
    static Vector<NonnullOwnPtr<DetachedCommand>> commands;
    return commands;
}

void drop_detached_command(DetachedCommand* command_pointer)
{
    auto& commands = detached_commands();
    for (size_t i = 0; i < commands.size(); ++i) {
        if (commands[i].ptr() == command_pointer) {
            commands.remove(i);
            return;
        }
    }
}

void arm_detached_reaper(DetachedCommand& command)
{
    if (command.reap_watcher_armed)
        return;
    command.reap_watcher_armed = true;
    auto* command_pointer = &command;
    auto pid = command.process.pid();

    auto finish = [command_pointer] {
        Core::deferred_invoke([command_pointer] { drop_detached_command(command_pointer); });
    };

    int status = 0;
    auto state = try_reap(pid, status);
    if (state != ReapState::Running) {
        finish();
        return;
    }

#ifdef SYS_pidfd_open
    int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
    if (pidfd >= 0) {
        command.pid_fd = pidfd;
        command.reap_notifier = Core::Notifier::construct(pidfd, Core::Notifier::Type::Read);
        command.reap_notifier->on_activation = [command_pointer, pid, finish] {
            int status = 0;
            if (try_reap(pid, status) == ReapState::Running)
                return;
            command_pointer->reap_notifier->close();
            finish();
        };
        return;
    }
#endif

    command.reap_timer = Core::Timer::create_repeating(50, [command_pointer, pid, finish] {
        int status = 0;
        if (try_reap(pid, status) == ReapState::Running)
            return;
        command_pointer->reap_timer->stop();
        finish();
    });
    command.reap_timer->start();
}

}

namespace {

struct BlockingTask final : public RefCounted<BlockingTask> {
    Function<void()> work;
    Function<void()> on_done;
    RefPtr<Core::Notifier> notifier;
    int read_fd { -1 };
    bool completed { false };
};

Vector<NonnullRefPtr<BlockingTask>>& blocking_tasks()
{
    static Vector<NonnullRefPtr<BlockingTask>> tasks;
    return tasks;
}

void drop_blocking_task(BlockingTask* task_pointer)
{
    auto& tasks = blocking_tasks();
    for (size_t i = 0; i < tasks.size(); ++i) {
        if (tasks[i].ptr() == task_pointer) {
            tasks.remove(i);
            return;
        }
    }
}

void complete_blocking_task(BlockingTask& task)
{
    if (task.completed)
        return;
    task.completed = true;
    if (task.notifier)
        task.notifier->close();
    task.notifier = nullptr;
    if (task.read_fd >= 0) {
        ::close(task.read_fd);
        task.read_fd = -1;
    }

    auto on_done = move(task.on_done);
    Core::deferred_invoke([task_pointer = &task] { drop_blocking_task(task_pointer); });
    if (on_done)
        on_done();
}

void blocking_task_readable(BlockingTask& task)
{
    char buffer[16];
    for (;;) {
        ssize_t count = ::read(task.read_fd, buffer, sizeof(buffer));
        if (count > 0)
            continue;
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        break;
    }
    complete_blocking_task(task);
}

}

void run_blocking_async(Function<void()> work, Function<void()> on_done)
{
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC | O_NONBLOCK) < 0) {
        // No descriptors to signal completion with: run inline rather than lose
        // the operation (only possible under descriptor exhaustion).
        if (work)
            work();
        if (on_done)
            on_done();
        return;
    }

    auto task = adopt_ref(*new BlockingTask);
    task->work = move(work);
    task->on_done = move(on_done);
    task->read_fd = fds[0];
    auto* task_pointer = task.ptr();

    task->notifier = Core::Notifier::construct(task->read_fd, Core::Notifier::Type::Read);
    task->notifier->on_activation = [task_pointer] { blocking_task_readable(*task_pointer); };

    auto thread = Threading::Thread::construct([task_pointer, write_fd = fds[1]]() -> intptr_t {
        if (task_pointer->work)
            task_pointer->work();
        char done = 1;
        while (::write(write_fd, &done, 1) < 0 && errno == EINTR) {
        }
        ::close(write_fd);
        return 0;
    }, "portal-worker"sv);
    blocking_tasks().append(move(task));
    thread->start();
    thread->detach();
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
    auto command = make<DetachedCommand>(move(process));
    arm_detached_reaper(*command);
    detached_commands().append(move(command));
    return {};
}

}
