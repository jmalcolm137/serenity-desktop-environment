/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// sde-idle — a small, portable idle-action daemon (R4.2,
// docs/11-r4-implementation-plan.md). It is a plain ext-idle-notify-v1 client,
// so it runs under **any** compositor that implements the protocol (SDE, sway,
// KWin, Hyprland, …) — the same shape as `swayidle`. SerenityOS has no separate
// idle daemon, so we provide one rather than depending on another ecosystem.
//
// Usage:
//   sde-idle [timeout <seconds> <command>]...
//
// Each `timeout` runs <command> (parsed as argv: quotes and escapes, never a
// shell) when the seat has been idle for <seconds>; a `resumed` event runs the
// optional `resume` command. Example, lock after 5 minutes:
//
//   sde-idle timeout 300 "swaylock -f"
//
// (`zwp_idle_inhibit_v1` is honoured by the compositor, so e.g. a video player
// can keep the session awake.)

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-idle-notify-v1-client-protocol.h"

struct Command {
    char** argv;
    size_t argc;
    char* display;
};

static struct wl_seat* seat;
static struct ext_idle_notifier_v1* notifier;
static volatile sig_atomic_t s_running = 1;
static struct Command s_resume_command;
static bool s_have_resume_command = false;

static bool append_token(char*** tokens, size_t* count, size_t* capacity, char* token)
{
    if (*count == *capacity) {
        size_t new_capacity = *capacity ? *capacity * 2 : 8;
        char** new_tokens = realloc(*tokens, new_capacity * sizeof(char*));
        if (!new_tokens)
            return false;
        *tokens = new_tokens;
        *capacity = new_capacity;
    }
    (*tokens)[(*count)++] = token;
    return true;
}

/* Split a simple command line into argv (quotes and backslash escapes, no shell
 * expansion). Returns false for malformed input or an empty command. */
static bool split_command_line(char const* input, char*** out_argv, size_t* out_argc)
{
    char** tokens = NULL;
    size_t count = 0;
    size_t capacity = 0;
    size_t index = 0;
    size_t length = strlen(input);
    while (index < length) {
        while (index < length && (input[index] == ' ' || input[index] == '\t' || input[index] == '\n' || input[index] == '\r'))
            ++index;
        if (index >= length)
            break;
        size_t word_capacity = 64;
        size_t word_length = 0;
        char* word = malloc(word_capacity);
        if (!word) {
            for (size_t i = 0; i < count; ++i)
                free(tokens[i]);
            free(tokens);
            return false;
        }
        bool have_word = false;
        char quote = 0;
        while (index < length) {
            char character = input[index];
            if (quote) {
                if (character == quote) {
                    quote = 0;
                    ++index;
                    continue;
                }
                if (quote == '"' && character == '\\' && index + 1 < length) {
                    character = input[++index];
                    ++index;
                } else {
                    ++index;
                }
            } else if (character == '\'' || character == '"') {
                quote = character;
                have_word = true;
                ++index;
                continue;
            } else if (character == '\\') {
                if (index + 1 >= length) {
                    free(word);
                    for (size_t i = 0; i < count; ++i)
                        free(tokens[i]);
                    free(tokens);
                    return false;
                }
                character = input[++index];
                ++index;
                have_word = true;
            } else if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                break;
            } else {
                ++index;
                have_word = true;
            }
            if (word_length + 1 >= word_capacity) {
                word_capacity *= 2;
                char* grown = realloc(word, word_capacity);
                if (!grown) {
                    free(word);
                    for (size_t i = 0; i < count; ++i)
                        free(tokens[i]);
                    free(tokens);
                    return false;
                }
                word = grown;
            }
            word[word_length++] = character;
        }
        if (quote) {
            free(word);
            for (size_t i = 0; i < count; ++i)
                free(tokens[i]);
            free(tokens);
            return false;
        }
        if (have_word) {
            word[word_length] = '\0';
            if (!append_token(&tokens, &count, &capacity, word)) {
                free(word);
                for (size_t i = 0; i < count; ++i)
                    free(tokens[i]);
                free(tokens);
                return false;
            }
        } else {
            free(word);
        }
    }
    if (count == 0) {
        free(tokens);
        return false;
    }
    char** argv = realloc(tokens, (count + 1) * sizeof(char*));
    if (!argv) {
        for (size_t i = 0; i < count; ++i)
            free(tokens[i]);
        free(tokens);
        return false;
    }
    argv[count] = NULL;
    *out_argv = argv;
    *out_argc = count;
    return true;
}

static char* join_argv(char** argv, size_t argc)
{
    size_t total = 1;
    for (size_t i = 0; i < argc; ++i)
        total += strlen(argv[i]) + 1;
    char* text = malloc(total);
    if (!text)
        return NULL;
    text[0] = '\0';
    for (size_t i = 0; i < argc; ++i) {
        if (i)
            strcat(text, " ");
        strcat(text, argv[i]);
    }
    return text;
}

/* Build a Command from one or more command-line words. A single argument is
 * split shell-like; multiple already-separated arguments are used verbatim. */
static bool make_command(char** words, size_t word_count, struct Command* out)
{
    if (word_count == 0)
        return false;
    char** argv = NULL;
    size_t argc = 0;
    if (word_count == 1) {
        if (!split_command_line(words[0], &argv, &argc))
            return false;
    } else {
        argv = calloc(word_count + 1, sizeof(char*));
        if (!argv)
            return false;
        for (size_t i = 0; i < word_count; ++i) {
            argv[i] = strdup(words[i]);
            if (!argv[i]) {
                for (size_t j = 0; j < i; ++j)
                    free(argv[j]);
                free(argv);
                return false;
            }
        }
        argv[word_count] = NULL;
        argc = word_count;
    }
    char* display = join_argv(argv, argc);
    if (!display) {
        for (size_t i = 0; i < argc; ++i)
            free(argv[i]);
        free(argv);
        return false;
    }
    out->argv = argv;
    out->argc = argc;
    out->display = display;
    return true;
}

static void spawn_command(struct Command const* command, char const* event)
{
    fprintf(stderr, "sde-idle: %s; running: %s\n", event, command->display);
    fflush(stderr);

    /* Double-fork: the long-lived command is reaped by init/systemd and never
     * blocks (or becomes a zombie in) the idle daemon. */
    pid_t intermediate = fork();
    if (intermediate < 0) {
        fprintf(stderr, "sde-idle: fork failed: %s\n", strerror(errno));
        fflush(stderr);
        return;
    }
    if (intermediate == 0) {
        pid_t child = fork();
        if (child != 0)
            _exit(child < 0 ? 127 : 0);
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) {
            (void)dup2(devnull, STDOUT_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        execvp(command->argv[0], command->argv);
        fprintf(stderr, "sde-idle: exec '%s' failed: %s\n", command->argv[0], strerror(errno));
        fflush(stderr);
        _exit(127);
    }

    int status = 0;
    while (waitpid(intermediate, &status, 0) < 0) {
        if (errno == EINTR)
            continue;
        break;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "sde-idle: could not launch '%s'\n", command->display);
        fflush(stderr);
    }
}

static void handle_idled(void* data, struct ext_idle_notification_v1* notification)
{
    (void)notification;
    spawn_command((struct Command const*)data, "idle");
}

static void handle_resumed(void* data, struct ext_idle_notification_v1* notification)
{
    (void)data;
    (void)notification;
    if (s_have_resume_command)
        spawn_command(&s_resume_command, "resumed");
}

static struct ext_idle_notification_v1_listener const s_listener = {
    .idled = handle_idled,
    .resumed = handle_resumed,
};

static void registry_global(void* data, struct wl_registry* registry, uint32_t name, char const* interface, uint32_t version)
{
    (void)data;
    if (strcmp(interface, wl_seat_interface.name) == 0)
        seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 7 ? version : 7);
    else if (strcmp(interface, ext_idle_notifier_v1_interface.name) == 0)
        notifier = wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, 1);
}

static void registry_global_remove(void* data, struct wl_registry* registry, uint32_t name)
{
    (void)data;
    (void)registry;
    (void)name;
}

static struct wl_registry_listener const s_registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static void on_signal(int signum)
{
    (void)signum;
    s_running = 0;
}

static bool parse_timeout_seconds(char const* text, uint32_t* out_milliseconds)
{
    if (!text || !*text)
        return false;
    for (char const* cursor = text; *cursor; ++cursor) {
        if (*cursor < '0' || *cursor > '9')
            return false;
    }
    errno = 0;
    char* end = NULL;
    unsigned long value = strtoul(text, &end, 10);
    if (errno == ERANGE || !end || *end != '\0')
        return false;
    /* Wayland's idle timeout is uint32 milliseconds. Require a positive whole
     * second count that cannot overflow when converted. */
    if (value == 0 || value > (uint32_t)(0xFFFFFFFFu / 1000u))
        return false;
    *out_milliseconds = (uint32_t)(value * 1000u);
    return true;
}

int main(int argc, char** argv)
{
    /* Parse `timeout <seconds> <command>...` and `resume <command>...` clauses. */
    uint32_t* timeouts = NULL;
    struct Command* commands = NULL;
    size_t count = 0;

    for (int i = 1; i < argc;) {
        if (strcmp(argv[i], "timeout") == 0) {
            if (i + 2 >= argc) {
                fprintf(stderr, "usage: sde-idle [timeout <seconds> <command>]... [resume <command>]\n");
                return 2;
            }
            uint32_t milliseconds = 0;
            if (!parse_timeout_seconds(argv[i + 1], &milliseconds)) {
                fprintf(stderr, "sde-idle: invalid timeout '%s' (expected whole seconds > 0)\n", argv[i + 1]);
                return 2;
            }
            int next = i + 2;
            int word_start = next;
            ++next;
            while (next < argc && strcmp(argv[next], "timeout") != 0 && strcmp(argv[next], "resume") != 0)
                ++next;
            struct Command command = { };
            if (!make_command(&argv[word_start], (size_t)(next - word_start), &command)) {
                fprintf(stderr, "sde-idle: invalid command at argument %d\n", word_start);
                return 2;
            }
            uint32_t* grown_timeouts = realloc(timeouts, (count + 1) * sizeof(uint32_t));
            struct Command* grown_commands = realloc(commands, (count + 1) * sizeof(struct Command));
            if (!grown_timeouts || !grown_commands) {
                fprintf(stderr, "sde-idle: out of memory\n");
                return 2;
            }
            timeouts = grown_timeouts;
            commands = grown_commands;
            timeouts[count] = milliseconds;
            commands[count] = command;
            ++count;
            i = next;
        } else if (strcmp(argv[i], "resume") == 0 && i + 1 < argc && !s_have_resume_command) {
            int next = i + 1;
            int word_start = next;
            ++next;
            while (next < argc && strcmp(argv[next], "timeout") != 0 && strcmp(argv[next], "resume") != 0)
                ++next;
            if (!make_command(&argv[word_start], (size_t)(next - word_start), &s_resume_command)) {
                fprintf(stderr, "sde-idle: invalid resume command at argument %d\n", word_start);
                return 2;
            }
            s_have_resume_command = true;
            i = next;
        } else {
            fprintf(stderr, "usage: sde-idle [timeout <seconds> <command>]... [resume <command>]\n");
            return 2;
        }
    }
    if (count == 0) {
        fprintf(stderr, "sde-idle: no timeouts given\n");
        return 2;
    }

    struct wl_display* display = wl_display_connect(NULL);
    if (!display) {
        fprintf(stderr, "sde-idle: cannot connect to the compositor\n");
        return 1;
    }

    struct wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &s_registry_listener, NULL);
    wl_display_roundtrip(display);

    if (!seat || !notifier) {
        fprintf(stderr, "sde-idle: compositor lacks wl_seat or ext-idle-notify-v1\n");
        return 1;
    }

    for (size_t i = 0; i < count; ++i) {
        struct ext_idle_notification_v1* notification = ext_idle_notifier_v1_get_idle_notification(notifier, timeouts[i], seat);
        ext_idle_notification_v1_add_listener(notification, &s_listener, &commands[i]);
        fprintf(stderr, "sde-idle: armed timeout %us -> %s\n", timeouts[i] / 1000, commands[i].display);
    }
    wl_display_flush(display);

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    // The loop exits non-zero when the compositor goes away, so a supervisor
    // (systemd, `Restart=on-failure`) reconnects to the new session instead of
    // leaving the safety net dead.
    //
    // This matters more than it looks: libwayland keeps returning an error from
    // wl_display_prepare_read()/wl_display_dispatch_pending() forever once the
    // connection has failed, so the obvious
    //
    //     while (wl_display_prepare_read(display) != 0)
    //         wl_display_dispatch_pending(display);
    //
    // spins in userspace at 100 % CPU (no syscalls, so no sleep) after the
    // compositor restarts. A live session hit exactly that: one day of CPU in a
    // 200 KB daemon. Every wait must therefore be able to end the loop.
    int exit_status = 0;
    while (s_running) {
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0) {
                exit_status = 1;
                goto connection_lost;
            }
        }

        bool flush_pending = false;
        if (wl_display_flush(display) < 0) {
            if (errno != EAGAIN) {
                wl_display_cancel_read(display);
                exit_status = 1;
                goto connection_lost;
            }
            // The socket buffer is full: wait until it can take the rest.
            flush_pending = true;
        }

        // Sleep until the compositor has something for us. There is no periodic
        // wakeup: an idle daemon that wakes five times a second (the old 200 ms
        // timeout) burns power for nothing, and the flags above are re-checked
        // when an event or a signal arrives anyway.
        struct pollfd pfd = { .fd = wl_display_get_fd(display), .events = (short)(POLLIN | (flush_pending ? POLLOUT : 0)) };
        int const ready = poll(&pfd, 1, -1);
        if (ready < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR)
                continue;
            exit_status = 1;
            goto connection_lost;
        }
        if (ready > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(display) < 0) {
                exit_status = 1;
                goto connection_lost;
            }
        } else {
            wl_display_cancel_read(display);
            // A hangup/error without data means the compositor is gone; without
            // this branch poll() returns immediately forever.
            if (ready > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) {
                errno = EPIPE;
                exit_status = 1;
                goto connection_lost;
            }
            // Writable again: loop to finish the flush.
            if (flush_pending)
                continue;
        }
        if (wl_display_dispatch_pending(display) < 0) {
            exit_status = 1;
            goto connection_lost;
        }
    }

    wl_display_disconnect(display);
    return 0;

connection_lost:
    {
        int const error = wl_display_get_error(display);
        int const saved_errno = error != 0 ? error : (errno != 0 ? errno : EPIPE);
        fprintf(stderr, "sde-idle: lost the compositor connection: %s\n", strerror(saved_errno));
        fflush(stderr);
    }
    wl_display_disconnect(display);
    return exit_status;
}
