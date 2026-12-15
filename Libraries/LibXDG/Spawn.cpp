/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibXDG/Spawn.h>

#include <AK/StringBuilder.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace XDG {

Optional<Vector<ByteString>> split_command_line(StringView command)
{
    Vector<ByteString> argv;
    size_t index = 0;
    while (index < command.length()) {
        while (index < command.length() && (command[index] == ' ' || command[index] == '\t' || command[index] == '\n' || command[index] == '\r'))
            ++index;
        if (index >= command.length())
            break;

        StringBuilder word;
        bool quote = false;
        char quote_character = 0;
        bool have_word = false;
        while (index < command.length()) {
            char character = command[index];
            if (quote) {
                if (character == quote_character) {
                    quote = false;
                    ++index;
                    continue;
                }
                if (quote_character == '"' && character == '\\' && index + 1 < command.length()) {
                    word.append(command[++index]);
                    ++index;
                    continue;
                }
                word.append(character);
                ++index;
                continue;
            }
            if (character == '\'' || character == '"') {
                quote = true;
                quote_character = character;
                have_word = true;
                ++index;
                continue;
            }
            if (character == '\\') {
                if (index + 1 >= command.length())
                    return {};
                word.append(command[++index]);
                have_word = true;
                ++index;
                continue;
            }
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r')
                break;
            word.append(character);
            have_word = true;
            ++index;
        }
        if (quote)
            return {};
        if (have_word)
            argv.append(word.to_byte_string());
    }
    if (argv.is_empty())
        return {};
    return argv;
}

ErrorOr<void> spawn_detached(Vector<ByteString> const& argv, Optional<ByteString> working_directory)
{
    if (argv.is_empty())
        return Error::from_errno(EINVAL);

    int error_pipe[2];
    if (::pipe2(error_pipe, O_CLOEXEC) < 0)
        return Error::from_errno(errno);
    int read_fd = error_pipe[0];
    int write_fd = error_pipe[1];

    pid_t intermediate = ::fork();
    if (intermediate < 0) {
        int const error = errno;
        ::close(read_fd);
        ::close(write_fd);
        return Error::from_errno(error);
    }
    if (intermediate == 0) {
        ::close(read_fd);
        pid_t child = ::fork();
        if (child != 0) {
            if (child < 0) {
                int const error = errno;
                (void)::write(write_fd, &error, sizeof(error));
                _exit(127);
            }
            _exit(0);
        }

        (void)::setsid();
        int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            (void)::dup2(devnull, STDIN_FILENO);
            (void)::dup2(devnull, STDOUT_FILENO);
            (void)::dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                ::close(devnull);
        }
        if (working_directory.has_value() && !working_directory->is_empty())
            (void)::chdir(working_directory->characters());

        Vector<char*> c_argv;
        c_argv.ensure_capacity(argv.size() + 1);
        for (auto const& arg : argv)
            c_argv.unchecked_append(const_cast<char*>(arg.characters()));
        c_argv.unchecked_append(nullptr);
        ::execvp(c_argv[0], c_argv.data());
        int const error = errno;
        (void)::write(write_fd, &error, sizeof(error));
        _exit(127);
    }

    ::close(write_fd);
    int child_error = 0;
    ssize_t bytes = 0;
    do {
        bytes = ::read(read_fd, &child_error, sizeof(child_error));
    } while (bytes < 0 && errno == EINTR);
    ::close(read_fd);
    if (bytes != static_cast<ssize_t>(sizeof(child_error)))
        child_error = 0;

    int status = 0;
    while (::waitpid(intermediate, &status, 0) < 0) {
        if (errno == EINTR)
            continue;
        return Error::from_errno(errno);
    }
    if (child_error != 0)
        return Error::from_errno(child_error);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return Error::from_string_literal("could not launch detached process");
    return {};
}

}
