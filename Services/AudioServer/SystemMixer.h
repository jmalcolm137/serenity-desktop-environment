/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <LibThreading/Mutex.h>
#include <spa/utils/hook.h>

struct pw_context;
struct pw_core;
struct pw_device;
struct pw_metadata;
struct pw_node;
struct pw_node_info;
struct pw_registry;
struct pw_thread_loop;
struct spa_dict;
struct spa_pod;

namespace AudioServer {

// The system mixer: the default PipeWire audio sink and its volume/mute.
//
// The Serenity AudioManager protocol (the Audio applet) describes the main mix
// of the machine, not just AudioServer's own mixed stream. Every ordinary Linux
// client (Proton games, browsers, native PulseAudio/LibAudio apps) plays through
// the default PipeWire sink directly, so the manager volume/mute must control
// that sink. This class keeps a small PipeWire control connection alive, tracks
// the default sink from the session manager's "default" metadata, and applies
// volume/mute changes to it (on an ACP ALSA card the volume lives on the
// device's active Route param, as WirePlumber's mixer API expects; other sinks
// use the node's SPA_PARAM_Props). It also reports external changes
// (wpctl/pactl) back through state revisions so the applet follows them.
class SystemMixer {
public:
    struct State {
        double volume { 1.0 };
        bool muted { false };
        u64 revision { 0 };
    };

    static SystemMixer& the();

    // Connect the control loop and start tracking the default sink. Idempotent.
    void start();

    State state();
    double volume();
    bool is_muted();

    void set_volume(double volume);
    void set_muted(bool muted);

    // Called from whichever thread noticed a volume/mute change (the PipeWire
    // callback thread or a main-thread setter). AudioServer uses an eventfd to
    // wake the main loop instead of polling for changes.
    void set_change_notifier(Function<void()> callback);

private:
    SystemMixer() = default;

    struct SinkGlobal {
        ByteString name;
        uint32_t id { 0 };
        uint32_t device_id { 0 };
        int card_profile_device { -1 };
    };

    static void on_registry_global(void* data, uint32_t id, uint32_t permissions, char const* type, uint32_t version, spa_dict const* props);
    static void on_registry_global_remove(void* data, uint32_t id);
    static int on_metadata_property(void* data, uint32_t subject, char const* key, char const* type, char const* value);
    static void on_node_info(void* data, pw_node_info const* info);
    static void on_node_param(void* data, int seq, uint32_t id, uint32_t index, uint32_t next, spa_pod const* param);
    static void on_device_param(void* data, int seq, uint32_t id, uint32_t index, uint32_t next, spa_pod const* param);

    void bind_sink(SinkGlobal const&);
    void unbind_sink();
    void bind_device(uint32_t id);
    void unbind_device();
    void select_default_sink(ByteString const& name);
    void update_from_props(spa_pod const* param);
    void apply_sink_locked();
    void apply_route_locked();

    pw_thread_loop* m_loop { nullptr };
    pw_context* m_context { nullptr };
    pw_core* m_core { nullptr };
    pw_registry* m_registry { nullptr };
    pw_metadata* m_metadata { nullptr };
    pw_node* m_sink { nullptr };
    pw_device* m_device { nullptr };

    spa_hook m_registry_listener { };
    spa_hook m_metadata_listener { };
    spa_hook m_node_listener { };
    spa_hook m_device_listener { };

    uint32_t m_metadata_id { 0 };
    uint32_t m_sink_id { 0 };
    uint32_t m_sink_device_id { 0 };
    int m_sink_card_profile_device { -1 };
    uint32_t m_device_id { 0 };
    int m_route_index { -1 };
    int m_route_device { -1 };
    bool m_have_route { false };
    bool m_apply_pending_after_route { false };
    ByteString m_default_sink_name;
    Vector<SinkGlobal> m_sink_globals;
    Vector<uint32_t> m_device_globals;

    Threading::Mutex m_state_mutex;
    double m_volume { 1.0 };
    bool m_muted { false };
    u64 m_revision { 0 };
    // The sink's current channelVolumes (linear amplitudes). The channel count
    // is kept so a volume change preserves a multichannel sink's layout.
    Vector<float> m_channel_amplitudes;
    Function<void()> m_on_state_changed;
};

}
