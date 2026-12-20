/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The SDE AudioServer service: the SerenityOS AudioServer / AudioManager
// protocols, backed by PipeWire.
//
// LibWM spawns it on demand the first time an application connects to
// /tmp/session/<sid>/portal/audio (or audiomanager) and hands over the listening
// sockets (see libgui-wayland's LibWM). Applications that speak the AudioServer
// protocol directly (Piano, SoundPlayer, aplay, the Audio applet) reach it there;
// LibAudio stays a compositor/desktop-agnostic client library that does its own
// output over PulseAudio for clients that use Audio::PlaybackStream.
//
// See docs/06-service-layering.md.

#include "AudioManagerConnection.h"
#include "AudioServerConnection.h"
#include "PipeWireBackend.h"
#include "SystemMixer.h"
#include <LibCore/EventLoop.h>
#include <LibCore/LocalServer.h>
#include <LibCore/Notifier.h>
#include <LibMain/Main.h>
#include <pipewire/pipewire.h>
#include <stdint.h>
#include <sys/eventfd.h>
#include <unistd.h>

ErrorOr<int> serenity_main(Main::Arguments)
{
    Core::EventLoop event_loop;

    // PipeWire must be initialised once before any pw_* call; the output stream
    // itself starts lazily when a client first plays.
    pw_init(nullptr, nullptr);

    // The Audio applet's manager protocol controls the system's default output
    // sink (all applications), so track that sink independently of playback.
    // Changes are event-driven: the PipeWire callback wakes the main loop through
    // an eventfd, so no timer polls volume in the background.
    int const change_fd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    RefPtr<Core::Notifier> change_notifier;
    if (change_fd >= 0) {
        change_notifier = Core::Notifier::construct(change_fd, Core::Notifier::Type::Read);
        change_notifier->on_activation = [change_fd] {
            uint64_t counter = 0;
            (void)::read(change_fd, &counter, sizeof(counter));
            AudioServer::AudioManagerConnection::sync_main_mix_from_system();
        };
        AudioServer::SystemMixer::the().set_change_notifier([change_fd] {
            uint64_t one = 1;
            (void)::write(change_fd, &one, sizeof(one));
        });
    } else {
        dbgln("AudioServer: could not create the volume change eventfd");
    }
    AudioServer::SystemMixer::the().start();

    auto server = TRY(Core::LocalServer::try_create());
    TRY(server->take_over_from_system_server("/tmp/session/%sid/portal/audio"sv));
    server->on_accept = [](NonnullOwnPtr<Core::LocalSocket> client_socket) {
        dbgln("AudioServer: audio client connected");
        (void)AudioServer::AudioServerConnection::create(move(client_socket));
    };

    auto manager_server = TRY(Core::LocalServer::try_create());
    TRY(manager_server->take_over_from_system_server("/tmp/session/%sid/portal/audiomanager"sv));
    manager_server->on_accept = [](NonnullOwnPtr<Core::LocalSocket> client_socket) {
        dbgln("AudioServer: manager client connected");
        (void)AudioServer::AudioManagerConnection::create(move(client_socket));
    };

    dbgln("AudioServer: serving the audio and audiomanager portals");
    return event_loop.exec();
}
