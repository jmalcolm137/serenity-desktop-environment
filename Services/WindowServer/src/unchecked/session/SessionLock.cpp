/*
 * Copyright (c) 2026, the Serenity Desktop Environment developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "Compositor.h"
#include "InputMethod.h"
#include "Keyboard.h"
#include "Output.h"
#include "SessionLock.h"
#include "SessionPolicy.h"
#include "Idle.h"

#include <LibXDG/Spawn.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "unchecked/Wlroots.h"

// --- ext-session-lock-v1 ---------------------------------------------------
// The compositor must cover every output with a configured lock surface before
// telling the client the session is locked, and must not deliver input to normal
// clients while locked.

bool spawn_lock_client()
{
    // A standard ext-session-lock-v1 client, so any conformant locker works.
    // swaylock is the default; override with SDE_LOCK_CMD (gtklock, hyprlock, a
    // future SDE-native client, ...).
    char const* command = getenv("SDE_LOCK_CMD");
    if (!command || !*command)
        command = "swaylock";
    dbgln("WindowServer: locking via '{}'", command);

    auto parsed = XDG::split_command_line(StringView { command, strlen(command) });
    if (!parsed.has_value()) {
        warnln("WindowServer: could not parse lock command '{}'", command);
        return false;
    }
    auto arguments = parsed.release_value();
    Vector<char*> c_argv;
    c_argv.ensure_capacity(arguments.size() + 1);
    for (auto& argument : arguments)
        c_argv.unchecked_append(const_cast<char*>(argument.characters()));
    c_argv.unchecked_append(nullptr);

    // Double-fork so the long-lived locker is reaped by init/systemd rather
    // than leaving a zombie in the compositor. The intermediate child stays in
    // our process group/session so the session supervisor's sweep can stop the
    // locker on logout; only the intermediate is waited for here.
    pid_t pid = fork();
    if (pid < 0) {
        warnln("WindowServer: could not fork lock client '{}': {}", command, strerror(errno));
        return false;
    }
    if (pid == 0) {
        pid_t grandchild = fork();
        if (grandchild != 0)
            _exit(grandchild < 0 ? 127 : 0);
        ::execvp(c_argv[0], c_argv.data());
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR)
            continue;
        warnln("WindowServer: could not reap lock launcher: {}", strerror(errno));
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        warnln("WindowServer: lock launcher failed (status {})", status);
        return false;
    }
    return true;
}

static void update_lock_backdrop(Server& server)
{
    if (!server.overlay_tree)
        return;
    wlr_box box { };
    wlr_output_layout_get_box(server.output_layout, nullptr, &box);
    int width = max(1, box.width);
    int height = max(1, box.height);
    if (!server.lock.backdrop) {
        float const black[4] = { 0, 0, 0, 1 };
        server.lock.backdrop = wlr_scene_rect_create(server.overlay_tree, width, height, black);
        if (!server.lock.backdrop)
            return;
    }
    wlr_scene_rect_set_size(server.lock.backdrop, width, height);
    wlr_scene_node_set_position(&server.lock.backdrop->node, box.x, box.y);
    wlr_scene_node_set_enabled(&server.lock.backdrop->node, true);
}

static void destroy_lock_backdrop(LockState& lock)
{
    if (!lock.backdrop)
        return;
    wlr_scene_node_destroy(&lock.backdrop->node);
    lock.backdrop = nullptr;
}

static LockSurface* lock_surface_for_output(Server& server, wlr_output* output)
{
    for (auto& lock : server.lock.surfaces) {
        if (lock->lock_surface && lock->lock_surface->output == output && lock->lock_surface->surface)
            return lock.ptr();
    }
    return nullptr;
}

LockSurface* lock_surface_at_cursor(Server& server)
{
    // Prefer the lock surface on the output under the cursor; fall back to any
    // (e.g. a headless/cursorless client).
    auto* output = wlr_output_layout_output_at(server.output_layout, server.cursor->x, server.cursor->y);
    if (auto* lock = lock_surface_for_output(server, output))
        return lock;
    for (auto& lock : server.lock.surfaces) {
        if (lock->lock_surface && lock->lock_surface->surface)
            return lock.ptr();
    }
    return nullptr;
}

void reconfigure_lock_surface(Server& server, wlr_output* output)
{
    if (!server.lock.locked || !output)
        return;
    auto* lock = lock_surface_for_output(server, output);
    if (!lock)
        return;
    // output.commit fires every frame; only reconfigure on a real size change.
    Gfx::IntSize const wanted = output_logical_size(output);
    if (lock->configured_size == wanted)
        return;
    lock->configured_size = wanted;
    wlr_box box { };
    wlr_output_layout_get_box(server.output_layout, output, &box);
    update_lock_backdrop(server);
    dbgln("WindowServer: lock surface re-configured for '{}' {}x{}", output->name ? output->name : "?", wanted.width(), wanted.height());
    if (lock->scene)
        wlr_scene_node_set_position(&lock->scene->buffer->node, box.x, box.y);
    wlr_session_lock_surface_v1_configure(lock->lock_surface, static_cast<uint32_t>(wanted.width()), static_cast<uint32_t>(wanted.height()));
}

static void lock_surface_commit(wl_listener* listener, void*)
{
    LockSurface* lock = wl_container_of(listener, lock, commit);
    Server& server = *lock->server;
    if (lock->configured)
        return;
    if (!lock->lock_surface || !lock->lock_surface->surface || !lock->lock_surface->surface->buffer)
        return;

    lock->configured = true;
    dbgln("WindowServer: session lock surface covered an output");

    int covered = 0;
    for (auto& candidate : server.lock.surfaces)
        covered += candidate->configured ? 1 : 0;
    if (server.lock.lock && !server.lock.locked_event_sent && covered >= static_cast<int>(server.outputs.size())) {
        wlr_session_lock_v1_send_locked(server.lock.lock);
        server.lock.locked = true;
        server.lock.locked_event_sent = true;
        // No idle action (DPMS off, a second lock, ...) while locked.
        refresh_idle_inhibit(server);
        // R5 IME: no text input on the lock screen.
        InputMethod::set_focus(server, nullptr);
        // Give the keyboard to a lock surface (the primary output's, else any).
        auto* lock = lock_surface_for_output(server, server.primary_output);
        if (!lock)
            lock = lock_surface_at_cursor(server);
        if (lock) {
            if (auto* keyboard = wlr_seat_get_keyboard(server.seat))
                wlr_seat_keyboard_notify_enter(server.seat, lock->lock_surface->surface, keyboard->keycodes, keyboard->num_keycodes, &keyboard->modifiers);
        }
        dbgln("WindowServer: session locked");
    }
}

static void lock_surface_destroy(wl_listener* listener, void*)
{
    LockSurface* lock = wl_container_of(listener, lock, destroy);
    Server& server = *lock->server;
    wl_list_remove(&lock->commit.link);
    wl_list_remove(&lock->destroy.link);
    if (lock->scene)
        wlr_scene_node_destroy(&lock->scene->buffer->node);
    server.lock.surfaces.remove_first_matching([&](auto const& candidate) { return candidate.ptr() == lock; });
}

static void session_lock_new_surface(wl_listener* listener, void* data)
{
    Server* server = nullptr;
    server = wl_container_of(listener, server, lock.new_surface);
    auto* lock_surface = static_cast<wlr_session_lock_surface_v1*>(data);
    auto* output = lock_surface->output;
    dbgln("WindowServer: session lock surface for output '{}'", output && output->name ? output->name : "?");

    auto entry = make<LockSurface>();
    entry->server = server;
    entry->lock_surface = lock_surface;
    entry->scene = wlr_scene_surface_create(server->overlay_tree, lock_surface->surface);
    use_nearest_filter(&entry->scene->buffer->node);
    wlr_box box { };
    if (output)
        wlr_output_layout_get_box(server->output_layout, output, &box);
    wlr_scene_node_set_position(&entry->scene->buffer->node, box.x, box.y);
    wlr_scene_node_set_enabled(&entry->scene->buffer->node, true);

    entry->commit.notify = lock_surface_commit;
    wl_signal_add(&lock_surface->surface->events.commit, &entry->commit);
    entry->destroy.notify = lock_surface_destroy;
    wl_signal_add(&lock_surface->events.destroy, &entry->destroy);

    if (output) {
        auto const wanted = output_logical_size(output);
        entry->configured_size = wanted;
        wlr_session_lock_surface_v1_configure(lock_surface, static_cast<uint32_t>(wanted.width()), static_cast<uint32_t>(wanted.height()));
    }

    server->lock.surfaces.append(move(entry));
}

static void session_lock_unlock(wl_listener* listener, void*)
{
    Server* server = nullptr;
    server = wl_container_of(listener, server, lock.unlock);
    dbgln("WindowServer: session unlocked");
    clear_pending_lock_keys();
    server->lock.unlock_requested = true;
    // wlroots destroys the lock surfaces (and our per-surface handlers clean them
    // up) as the client destroys the lock right after this signal.
    server->lock.locked = false;
    server->lock.locked_event_sent = false;
    destroy_lock_backdrop(server->lock);
    refresh_idle_inhibit(*server);
}

static void session_lock_destroy(wl_listener* listener, void*)
{
    Server* server = nullptr;
    server = wl_container_of(listener, server, lock.destroy);
    bool const was_locked = server->lock.locked;
    bool const explicit_unlock = server->lock.unlock_requested;
    // By now wlroots has destroyed every lock surface (their handlers removed
    // them). Unlink our lock listeners so wlroots' final assertions pass.
    wl_list_remove(&server->lock.new_surface.link);
    wl_list_remove(&server->lock.unlock.link);
    wl_list_remove(&server->lock.destroy.link);
    server->lock.lock = nullptr;
    server->lock.unlock_requested = false;

    auto const loss_action = SessionPolicy::lock_loss_action(was_locked, explicit_unlock, server->lock.respawn_attempted);
    if (loss_action != SessionPolicy::LockLossAction::Unlock) {
        // The locker crashed or lost its connection while the session was
        // locked. Never fail open: keep the session locked and covered, and try
        // the configured locker once more.
        dbgln("WindowServer: locker disconnected while locked; keeping the session locked");
        server->lock.locked = true;
        server->lock.locked_event_sent = false;
        update_lock_backdrop(*server);
        clear_pending_lock_keys();
        if (loss_action == SessionPolicy::LockLossAction::HoldLockAndRespawn) {
            server->lock.respawn_attempted = true;
            if (!spawn_lock_client())
                warnln("WindowServer: could not respawn the lock client; session remains locked");
        }
        return;
    }

    server->lock.locked = false;
    server->lock.locked_event_sent = false;
    destroy_lock_backdrop(server->lock);
    refresh_idle_inhibit(*server);
}

static void session_lock_new_lock(wl_listener* listener, void* data)
{
    Server* server = nullptr;
    server = wl_container_of(listener, server, lock.new_lock);
    auto* lock = static_cast<wlr_session_lock_v1*>(data);
    if (server->lock.lock) {
        wlr_session_lock_v1_destroy(lock);
        return;
    }
    dbgln("WindowServer: session lock requested");
    server->lock.lock = lock;
    server->lock.unlock_requested = false;
    server->lock.locked_event_sent = false;
    server->lock.respawn_attempted = false;
    update_lock_backdrop(*server);
    server->lock.new_surface.notify = session_lock_new_surface;
    wl_signal_add(&lock->events.new_surface, &server->lock.new_surface);
    server->lock.unlock.notify = session_lock_unlock;
    wl_signal_add(&lock->events.unlock, &server->lock.unlock);
    server->lock.destroy.notify = session_lock_destroy;
    wl_signal_add(&lock->events.destroy, &server->lock.destroy);
}

bool session_locked(Server const& server)
{
    return server.lock.locked;
}

void initialize_session_lock(Server& server)
{
    server.lock.manager = wlr_session_lock_manager_v1_create(server.display);
    server.lock.new_lock.notify = session_lock_new_lock;
    wl_signal_add(&server.lock.manager->events.new_lock, &server.lock.new_lock);
}

void finish_session_lock(Server& server)
{
    remove_listener(server.lock.new_lock);
    remove_listener(server.lock.new_surface);
    remove_listener(server.lock.unlock);
    remove_listener(server.lock.destroy);
    destroy_lock_backdrop(server.lock);
}
