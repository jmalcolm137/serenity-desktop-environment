/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "SystemMixer.h"

#include <AK/Math.h>
#include <AK/StdLibExtras.h>
#include <math.h>
#include <string.h>

#include <pipewire/context.h>
#include <pipewire/core.h>
#include <pipewire/extensions/metadata.h>
#include <pipewire/keys.h>
#include <pipewire/node.h>
#include <pipewire/pipewire.h>
#include <pipewire/properties.h>
#include <pipewire/proxy.h>
#include <pipewire/thread-loop.h>
#include <spa/param/param.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>
#include <spa/utils/dict.h>
#include <spa/utils/json-core.h>

namespace AudioServer {

SystemMixer& SystemMixer::the()
{
    static auto* mixer = new SystemMixer;
    return *mixer;
}

void SystemMixer::start()
{
    if (m_loop)
        return;

    m_loop = pw_thread_loop_new("audio-server-system", nullptr);
    if (!m_loop) {
        dbgln("AudioServer: failed to create the system mixer PipeWire thread loop");
        return;
    }

    pw_thread_loop_lock(m_loop);

    m_context = pw_context_new(pw_thread_loop_get_loop(m_loop), nullptr, 0);
    if (!m_context) {
        dbgln("AudioServer: failed to create the system mixer PipeWire context");
        pw_thread_loop_unlock(m_loop);
        pw_thread_loop_destroy(m_loop);
        m_loop = nullptr;
        return;
    }

    m_core = pw_context_connect(m_context, pw_properties_new(PW_KEY_APP_NAME, "AudioServer System Mixer", nullptr), 0);
    if (!m_core) {
        dbgln("AudioServer: failed to connect the system mixer to PipeWire");
        pw_context_destroy(m_context);
        m_context = nullptr;
        pw_thread_loop_unlock(m_loop);
        pw_thread_loop_destroy(m_loop);
        m_loop = nullptr;
        return;
    }

    m_registry = pw_core_get_registry(m_core, PW_VERSION_REGISTRY, 0);
    if (!m_registry) {
        dbgln("AudioServer: failed to get the PipeWire registry for the system mixer");
        pw_core_disconnect(m_core);
        m_core = nullptr;
        pw_context_destroy(m_context);
        m_context = nullptr;
        pw_thread_loop_unlock(m_loop);
        pw_thread_loop_destroy(m_loop);
        m_loop = nullptr;
        return;
    }

    static pw_registry_events const registry_events = {
        .version = PW_VERSION_REGISTRY_EVENTS,
        .global = on_registry_global,
        .global_remove = on_registry_global_remove,
    };
    spa_zero(m_registry_listener);
    pw_registry_add_listener(m_registry, &m_registry_listener, &registry_events, this);

    pw_thread_loop_unlock(m_loop);
    pw_thread_loop_start(m_loop);
    dbgln("AudioServer: system mixer connected to PipeWire");
}

SystemMixer::State SystemMixer::state()
{
    Threading::MutexLocker locker(m_state_mutex);
    return { m_volume, m_muted, m_revision };
}

double SystemMixer::volume()
{
    Threading::MutexLocker locker(m_state_mutex);
    return m_volume;
}

bool SystemMixer::is_muted()
{
    Threading::MutexLocker locker(m_state_mutex);
    return m_muted;
}

void SystemMixer::set_volume(double volume)
{
    volume = clamp(volume, 0.0, 1.0);

    if (m_loop)
        pw_thread_loop_lock(m_loop);
    {
        Threading::MutexLocker locker(m_state_mutex);
        int const old_percent = static_cast<int>(round(m_volume * 100));
        int const new_percent = static_cast<int>(round(volume * 100));
        m_volume = volume;
        if (new_percent != old_percent)
            ++m_revision;
        apply_sink_locked();
    }
    if (m_loop)
        pw_thread_loop_unlock(m_loop);
}

void SystemMixer::set_muted(bool muted)
{
    if (m_loop)
        pw_thread_loop_lock(m_loop);
    {
        Threading::MutexLocker locker(m_state_mutex);
        if (m_muted != muted) {
            m_muted = muted;
            ++m_revision;
        }
        apply_sink_locked();
    }
    if (m_loop)
        pw_thread_loop_unlock(m_loop);
}

void SystemMixer::apply_sink_locked()
{
    if (!m_sink)
        return;

    // PipeWire's channelVolumes are linear amplitudes while the Audio applet
    // works in the PulseAudio-style linear slider percentage: percent^3 is the
    // amplitude (0.7 -> 0.343, which is what wpctl/pactl report as 70%).
    float const amplitude = static_cast<float>(m_volume * m_volume * m_volume);
    size_t const channels = max<size_t>(1, m_channel_amplitudes.size() > 0 ? m_channel_amplitudes.size() : 2);
    m_channel_amplitudes.clear_with_capacity();
    for (size_t i = 0; i < channels; ++i)
        m_channel_amplitudes.append(amplitude);

    uint8_t buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    spa_pod_frame object_frame { };
    spa_pod_frame array_frame { };
    spa_pod_builder_push_object(&builder, &object_frame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&builder, SPA_PROP_mute, 0);
    spa_pod_builder_bool(&builder, m_muted);
    spa_pod_builder_prop(&builder, SPA_PROP_channelVolumes, 0);
    spa_pod_builder_push_array(&builder, &array_frame);
    for (size_t i = 0; i < channels; ++i)
        spa_pod_builder_float(&builder, amplitude);
    spa_pod_builder_pop(&builder, &array_frame);
    auto const* pod = static_cast<spa_pod const*>(spa_pod_builder_pop(&builder, &object_frame));
    if (!pod)
        return;
    if (auto result = pw_node_set_param(m_sink, SPA_PARAM_Props, 0, pod); result < 0)
        dbgln("AudioServer: failed to set default sink props: {}", result);
}

void SystemMixer::bind_sink(uint32_t id)
{
    if (!m_registry || id == 0)
        return;
    if (m_sink && m_sink_id == id)
        return;
    unbind_sink();

    auto* node = static_cast<pw_node*>(pw_registry_bind(m_registry, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
    if (!node) {
        dbgln("AudioServer: failed to bind the default sink (id {})", id);
        return;
    }
    m_sink = node;
    m_sink_id = id;

    static pw_node_events const node_events = {
        .version = PW_VERSION_NODE_EVENTS,
        .info = nullptr,
        .param = on_node_param,
    };
    spa_zero(m_node_listener);
    pw_node_add_listener(m_sink, &m_node_listener, &node_events, this);

    uint32_t ids[] = { SPA_PARAM_Props };
    pw_node_subscribe_params(m_sink, ids, 1);
    pw_node_enum_params(m_sink, 1, SPA_PARAM_Props, 0, 1, nullptr);
    dbgln("AudioServer: tracking default sink '{}' (id {})", m_default_sink_name, id);
}

void SystemMixer::unbind_sink()
{
    if (m_sink) {
        spa_hook_remove(&m_node_listener);
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(m_sink));
        m_sink = nullptr;
    }
    m_sink_id = 0;
    Threading::MutexLocker locker(m_state_mutex);
    m_channel_amplitudes.clear();
}

void SystemMixer::select_default_sink(ByteString const& name)
{
    if (name == m_default_sink_name && m_sink)
        return;
    m_default_sink_name = name;
    if (name.is_empty()) {
        unbind_sink();
        return;
    }
    for (auto const& global : m_sink_globals) {
        if (global.name == name) {
            bind_sink(global.id);
            return;
        }
    }
    unbind_sink();
}

void SystemMixer::on_registry_global(void* data, uint32_t id, uint32_t permissions, char const* type, uint32_t version, spa_dict const* props)
{
    (void)permissions;
    (void)version;
    auto& self = *static_cast<SystemMixer*>(data);
    if (!type || !props)
        return;

    if (!strcmp(type, PW_TYPE_INTERFACE_Metadata)) {
        auto* name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
        if (!name || strcmp(name, "default") != 0 || self.m_metadata)
            return;
        auto* metadata = static_cast<pw_metadata*>(pw_registry_bind(self.m_registry, id, PW_TYPE_INTERFACE_Metadata, PW_VERSION_METADATA, 0));
        if (!metadata)
            return;
        self.m_metadata = metadata;
        self.m_metadata_id = id;
        static pw_metadata_events const metadata_events = {
            .version = PW_VERSION_METADATA_EVENTS,
            .property = on_metadata_property,
        };
        spa_zero(self.m_metadata_listener);
        pw_metadata_add_listener(self.m_metadata, &self.m_metadata_listener, &metadata_events, &self);
        return;
    }

    if (!strcmp(type, PW_TYPE_INTERFACE_Node)) {
        auto* media_class = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        if (!media_class || strcmp(media_class, "Audio/Sink") != 0)
            return;
        auto* name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        if (!name || !*name)
            return;
        self.m_sink_globals.remove_first_matching([&](auto const& global) { return global.id == id || global.name == name; });
        self.m_sink_globals.append({ ByteString { name }, id });
        if (self.m_default_sink_name == name)
            self.bind_sink(id);
    }
}

void SystemMixer::on_registry_global_remove(void* data, uint32_t id)
{
    auto& self = *static_cast<SystemMixer*>(data);
    if (id == self.m_metadata_id && self.m_metadata) {
        spa_hook_remove(&self.m_metadata_listener);
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(self.m_metadata));
        self.m_metadata = nullptr;
        self.m_metadata_id = 0;
    }
    if (id == self.m_sink_id) {
        self.unbind_sink();
    }
    self.m_sink_globals.remove_first_matching([&](auto const& global) { return global.id == id; });
}

int SystemMixer::on_metadata_property(void* data, uint32_t subject, char const* key, char const* type, char const* value)
{
    (void)type;
    if (subject != 0 || !key || strcmp(key, "default.audio.sink") != 0)
        return 0;
    auto& self = *static_cast<SystemMixer*>(data);
    char name[256] { };
    if (!value || !*value) {
        self.select_default_sink({ });
        return 0;
    }
    // WirePlumber publishes the default sink as {"name":"<node.name>"};
    // accept a bare quoted node name too.
    char const* quoted = nullptr;
    if (auto const* key = strstr(value, "\"name\""); key) {
        if (auto const* colon = strchr(key + 6, ':'); colon) {
            quoted = colon + 1;
            while (*quoted == ' ' || *quoted == '\t')
                ++quoted;
            if (*quoted != '"')
                quoted = nullptr;
        }
    } else if (*value == '"') {
        quoted = value;
    }
    if (!quoted || spa_json_parse_stringn(quoted, static_cast<int>(strlen(quoted)), name, sizeof(name)) <= 0)
        return 0;
    self.select_default_sink(ByteString { name });
    return 0;
}

void SystemMixer::update_from_props(spa_pod const* param)
{
    if (!param || SPA_POD_TYPE(param) != SPA_TYPE_Object || SPA_POD_OBJECT_TYPE(param) != SPA_TYPE_OBJECT_Props || SPA_POD_OBJECT_ID(param) != SPA_PARAM_Props)
        return;

    bool have_mute = false;
    bool mute = false;
    Vector<float> amplitudes;

    auto const* object = reinterpret_cast<spa_pod_object const*>(param);
    spa_pod_prop* prop = nullptr;
    SPA_POD_OBJECT_FOREACH(object, prop) {
        if (prop->key == SPA_PROP_mute) {
            if (spa_pod_get_bool(&prop->value, &mute) == 0)
                have_mute = true;
        } else if (prop->key == SPA_PROP_channelVolumes) {
            uint32_t count = 0;
            auto const* values = static_cast<float const*>(spa_pod_get_array(&prop->value, &count));
            if (values && count > 0) {
                amplitudes.clear_with_capacity();
                for (uint32_t i = 0; i < count; ++i)
                    amplitudes.append(values[i]);
            }
        }
    }

    if (!have_mute && amplitudes.is_empty())
        return;

    double const new_volume = [&] {
        double sum = 0;
        for (auto amplitude : amplitudes)
            sum += max(0.0, static_cast<double>(amplitude));
        if (amplitudes.is_empty())
            return 1.0;
        double const average = sum / amplitudes.size();
        // The session stores the cubic amplitude; the applet's slider is linear.
        return clamp(cbrt(average), 0.0, 1.0);
    }();

    Threading::MutexLocker locker(m_state_mutex);
    bool changed = false;
    if (have_mute && m_muted != mute) {
        m_muted = mute;
        changed = true;
    }
    if (!amplitudes.is_empty()) {
        int const old_percent = static_cast<int>(round(m_volume * 100));
        int const new_percent = static_cast<int>(round(new_volume * 100));
        m_volume = new_volume;
        m_channel_amplitudes = move(amplitudes);
        if (new_percent != old_percent)
            changed = true;
    }
    if (changed)
        ++m_revision;
}

void SystemMixer::on_node_param(void* data, int seq, uint32_t id, uint32_t index, uint32_t next, spa_pod const* param)
{
    (void)seq;
    (void)index;
    (void)next;
    if (id != SPA_PARAM_Props)
        return;
    static_cast<SystemMixer*>(data)->update_from_props(param);
}

}
