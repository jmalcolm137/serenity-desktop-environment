/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "AudioManagerConnection.h"
#include "PipeWireBackend.h"
#include "SystemMixer.h"

namespace AudioServer {

Vector<NonnullRefPtr<AudioManagerConnection>>& AudioManagerConnection::connections()
{
    static auto* connections = new Vector<NonnullRefPtr<AudioManagerConnection>>;
    return *connections;
}

AudioManagerConnection::~AudioManagerConnection()
{
    connections().remove_first_matching([&](auto const& connection) { return connection.ptr() == this; });
}

void AudioManagerConnection::die()
{
    connections().remove_first_matching([&](auto const& connection) { return connection.ptr() == this; });
}

void AudioManagerConnection::for_each(Function<void(AudioManagerConnection&)> callback)
{
    // Copy first: a callback may tear a connection down (e.g. a dying client).
    Vector<NonnullRefPtr<AudioManagerConnection>> snapshot = connections();
    for (auto& connection : snapshot)
        callback(*connection);
}

void AudioManagerConnection::sync_main_mix_from_system()
{
    static u64 last_revision = ~0ull;
    auto state = SystemMixer::the().state();
    if (state.revision == last_revision)
        return;
    last_revision = state.revision;
    for_each([&](auto& connection) {
        connection.async_main_mix_volume_changed(state.volume);
        connection.async_main_mix_muted_state_changed(state.muted);
    });
}

void AudioManagerConnection::set_main_mix_muted(bool muted)
{
    SystemMixer::the().set_muted(muted);
    sync_main_mix_from_system();
}

Messages::AudioManagerServer::IsMainMixMutedResponse AudioManagerConnection::is_main_mix_muted()
{
    return Messages::AudioManagerServer::IsMainMixMutedResponse { SystemMixer::the().is_muted() };
}

Messages::AudioManagerServer::GetMainMixVolumeResponse AudioManagerConnection::get_main_mix_volume()
{
    return Messages::AudioManagerServer::GetMainMixVolumeResponse { SystemMixer::the().volume() };
}

void AudioManagerConnection::set_main_mix_volume(double volume)
{
    SystemMixer::the().set_volume(volume);
    sync_main_mix_from_system();
}

void AudioManagerConnection::set_device_sample_rate(u32 sample_rate)
{
    // The output is started at the first client's rate; changing it restarts the
    // PipeWire stream at the new rate.
    PipeWireBackend::the().start(sample_rate);
    for_each([&](auto& connection) { connection.async_device_sample_rate_changed(sample_rate); });
}

Messages::AudioManagerServer::GetDeviceSampleRateResponse AudioManagerConnection::get_device_sample_rate()
{
    return Messages::AudioManagerServer::GetDeviceSampleRateResponse { PipeWireBackend::the().sample_rate() };
}

}
