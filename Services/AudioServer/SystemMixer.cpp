/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "SystemMixer.h"

#include <AK/Math.h>
#include <AK/StdLibExtras.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <pipewire/context.h>
#include <pipewire/core.h>
#include <pipewire/device.h>
#include <pipewire/extensions/metadata.h>
#include <pipewire/keys.h>
#include <pipewire/node.h>
#include <pipewire/pipewire.h>
#include <pipewire/properties.h>
#include <pipewire/proxy.h>
#include <pipewire/thread-loop.h>
#include <spa/param/param.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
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

void SystemMixer::set_change_notifier(Function<void()> callback)
{
    m_on_state_changed = move(callback);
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

    bool changed = false;
    if (m_loop)
        pw_thread_loop_lock(m_loop);
    {
        Threading::MutexLocker locker(m_state_mutex);
        int const old_percent = static_cast<int>(round(m_volume * 100));
        int const new_percent = static_cast<int>(round(volume * 100));
        m_volume = volume;
        if (new_percent != old_percent) {
            ++m_revision;
            changed = true;
        }
        apply_sink_locked();
    }
    if (m_loop)
        pw_thread_loop_unlock(m_loop);
    if (changed && m_on_state_changed)
        m_on_state_changed();
}

void SystemMixer::set_muted(bool muted)
{
    bool changed = false;
    if (m_loop)
        pw_thread_loop_lock(m_loop);
    {
        Threading::MutexLocker locker(m_state_mutex);
        if (m_muted != muted) {
            m_muted = muted;
            ++m_revision;
            changed = true;
        }
        apply_sink_locked();
    }
    if (m_loop)
        pw_thread_loop_unlock(m_loop);
    if (changed && m_on_state_changed)
        m_on_state_changed();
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

    // WirePlumber's mixer API (wpctl/pactl) stores the volume of an ALSA card
    // node on its Audio/Device route rather than on the node's Props, and the
    // ACP node ignores direct Props writes. Use the same Route path as
    // WirePlumber when the sink belongs to an ACP device.
    if (m_have_route && m_device) {
        apply_route_locked();
        return;
    }
    if (m_sink_device_id != 0 && m_sink_card_profile_device >= 0)
        m_apply_pending_after_route = true;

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

void SystemMixer::apply_route_locked()
{
    if (!m_device || m_route_index < 0 || m_route_device < 0)
        return;

    uint8_t buffer[2048];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    spa_pod_frame route_frame { };
    spa_pod_frame props_frame { };
    spa_pod_frame array_frame { };
    spa_pod_builder_push_object(&builder, &route_frame, SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route);
    spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_index, 0);
    spa_pod_builder_int(&builder, m_route_index);
    spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_device, 0);
    spa_pod_builder_int(&builder, m_route_device);
    spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_props, 0);
    spa_pod_builder_push_object(&builder, &props_frame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&builder, SPA_PROP_mute, 0);
    spa_pod_builder_bool(&builder, m_muted);
    spa_pod_builder_prop(&builder, SPA_PROP_channelVolumes, 0);
    spa_pod_builder_push_array(&builder, &array_frame);
    for (auto amplitude : m_channel_amplitudes)
        spa_pod_builder_float(&builder, amplitude);
    spa_pod_builder_pop(&builder, &array_frame);
    spa_pod_builder_pop(&builder, &props_frame);
    spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_save, 0);
    spa_pod_builder_bool(&builder, true);
    auto const* pod = static_cast<spa_pod const*>(spa_pod_builder_pop(&builder, &route_frame));
    if (!pod)
        return;
    if (auto result = pw_device_set_param(m_device, SPA_PARAM_Route, 0, pod); result < 0)
        dbgln("AudioServer: failed to set default sink route props: {}", result);
}

void SystemMixer::bind_sink(SinkGlobal const& global)
{
    if (!m_registry || global.id == 0)
        return;
    if (m_sink && m_sink_id == global.id)
        return;
    unbind_sink();

    auto* node = static_cast<pw_node*>(pw_registry_bind(m_registry, global.id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
    if (!node) {
        dbgln("AudioServer: failed to bind the default sink (id {})", global.id);
        return;
    }
    m_sink = node;
    m_sink_id = global.id;
    m_sink_device_id = global.device_id;
    m_sink_card_profile_device = global.card_profile_device;

    static pw_node_events const node_events = {
        .version = PW_VERSION_NODE_EVENTS,
        .info = on_node_info,
        .param = on_node_param,
    };
    spa_zero(m_node_listener);
    pw_node_add_listener(m_sink, &m_node_listener, &node_events, this);

    uint32_t ids[] = { SPA_PARAM_Props };
    pw_node_subscribe_params(m_sink, ids, 1);
    pw_node_enum_params(m_sink, 1, SPA_PARAM_Props, 0, 1, nullptr);
    dbgln("AudioServer: tracking default sink '{}' (id {})", m_default_sink_name, global.id);

    if (m_sink_device_id != 0 && m_sink_card_profile_device >= 0) {
        bool device_known = false;
        for (auto id : m_device_globals) {
            if (id == m_sink_device_id) {
                device_known = true;
                break;
            }
        }
        if (device_known)
            bind_device(m_sink_device_id);
    }
}

void SystemMixer::unbind_sink()
{
    if (m_sink) {
        spa_hook_remove(&m_node_listener);
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(m_sink));
        m_sink = nullptr;
    }
    m_sink_id = 0;
    m_sink_device_id = 0;
    m_sink_card_profile_device = -1;
    unbind_device();
    Threading::MutexLocker locker(m_state_mutex);
    m_channel_amplitudes.clear();
}

void SystemMixer::bind_device(uint32_t id)
{
    if (!m_registry || id == 0)
        return;
    if (m_device && m_device_id == id)
        return;
    unbind_device();

    auto* device = static_cast<pw_device*>(pw_registry_bind(m_registry, id, PW_TYPE_INTERFACE_Device, PW_VERSION_DEVICE, 0));
    if (!device) {
        dbgln("AudioServer: failed to bind the default sink's audio device (id {})", id);
        return;
    }
    m_device = device;
    m_device_id = id;

    static pw_device_events const device_events = {
        .version = PW_VERSION_DEVICE_EVENTS,
        .info = nullptr,
        .param = on_device_param,
    };
    spa_zero(m_device_listener);
    pw_device_add_listener(m_device, &m_device_listener, &device_events, this);

    uint32_t ids[] = { SPA_PARAM_Route };
    pw_device_subscribe_params(m_device, ids, 1);
    pw_device_enum_params(m_device, 1, SPA_PARAM_Route, 0, UINT32_MAX, nullptr);
}

void SystemMixer::unbind_device()
{
    if (m_device) {
        spa_hook_remove(&m_device_listener);
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(m_device));
        m_device = nullptr;
    }
    m_device_id = 0;
    m_route_index = -1;
    m_route_device = -1;
    m_have_route = false;
    m_apply_pending_after_route = false;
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
            bind_sink(global);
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

    if (!strcmp(type, PW_TYPE_INTERFACE_Device)) {
        self.m_device_globals.remove_first_matching([&](auto existing) { return existing == id; });
        self.m_device_globals.append(id);
        if (self.m_sink && self.m_sink_device_id == id)
            self.bind_device(id);
        return;
    }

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
        uint32_t device_id = 0;
        if (auto const* value = spa_dict_lookup(props, PW_KEY_DEVICE_ID); value && *value) {
            char* end = nullptr;
            auto parsed = strtoul(value, &end, 10);
            if (end && end != value && *end == '\0')
                device_id = static_cast<uint32_t>(parsed);
        }
        int card_profile_device = -1;
        if (auto const* value = spa_dict_lookup(props, "card.profile.device"); value && *value) {
            char* end = nullptr;
            auto parsed = strtol(value, &end, 10);
            if (end && end != value && *end == '\0' && parsed >= 0)
                card_profile_device = static_cast<int>(parsed);
        }
        self.m_sink_globals.remove_first_matching([&](auto const& global) { return global.id == id || global.name == name; });
        self.m_sink_globals.append({ ByteString { name }, id, device_id, card_profile_device });
        if (self.m_default_sink_name == name)
            self.bind_sink(self.m_sink_globals.last());
    }
}

void SystemMixer::on_registry_global_remove(void* data, uint32_t id)
{
    auto& self = *static_cast<SystemMixer*>(data);
    if (id == self.m_device_id)
        self.unbind_device();
    self.m_device_globals.remove_first_matching([&](auto existing) { return existing == id; });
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

    bool changed = false;
    {
        Threading::MutexLocker locker(m_state_mutex);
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
    if (changed && m_on_state_changed)
        m_on_state_changed();
}

void SystemMixer::on_node_info(void* data, pw_node_info const* info)
{
    if (!info || !info->props)
        return;
    auto& self = *static_cast<SystemMixer*>(data);

    if (auto const* value = spa_dict_lookup(info->props, PW_KEY_DEVICE_ID); value && *value) {
        char* end = nullptr;
        auto parsed = strtoul(value, &end, 10);
        if (end && end != value && *end == '\0')
            self.m_sink_device_id = static_cast<uint32_t>(parsed);
    }
    if (auto const* value = spa_dict_lookup(info->props, "card.profile.device"); value && *value) {
        char* end = nullptr;
        auto parsed = strtol(value, &end, 10);
        if (end && end != value && *end == '\0' && parsed >= 0)
            self.m_sink_card_profile_device = static_cast<int>(parsed);
    }

    // Keep the registry entry up to date so re-selecting this sink later still
    // knows it belongs to an ACP device.
    for (auto& global : self.m_sink_globals) {
        if (global.id == self.m_sink_id) {
            global.device_id = self.m_sink_device_id;
            global.card_profile_device = self.m_sink_card_profile_device;
            break;
        }
    }

    if (self.m_sink_device_id == 0 || self.m_sink_card_profile_device < 0)
        return;
    for (auto id : self.m_device_globals) {
        if (id == self.m_sink_device_id) {
            self.bind_device(self.m_sink_device_id);
            break;
        }
    }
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

void SystemMixer::on_device_param(void* data, int seq, uint32_t id, uint32_t index, uint32_t next, spa_pod const* param)
{
    (void)seq;
    (void)index;
    (void)next;
    if (id != SPA_PARAM_Route || !param)
        return;
    if (SPA_POD_TYPE(param) != SPA_TYPE_Object || SPA_POD_OBJECT_TYPE(param) != SPA_TYPE_OBJECT_ParamRoute || SPA_POD_OBJECT_ID(param) != SPA_PARAM_Route)
        return;

    auto& self = *static_cast<SystemMixer*>(data);
    if (!self.m_sink)
        return;

    int route_index = -1;
    int route_device = -1;
    spa_pod const* props = nullptr;
    auto const* object = reinterpret_cast<spa_pod_object const*>(param);
    spa_pod_prop* prop = nullptr;
    SPA_POD_OBJECT_FOREACH(object, prop) {
        if (prop->key == SPA_PARAM_ROUTE_index) {
            (void)spa_pod_get_int(&prop->value, &route_index);
        } else if (prop->key == SPA_PARAM_ROUTE_device) {
            (void)spa_pod_get_int(&prop->value, &route_device);
        } else if (prop->key == SPA_PARAM_ROUTE_props && SPA_POD_TYPE(&prop->value) == SPA_TYPE_Object) {
            props = &prop->value;
        }
    }
    if (route_device < 0 || route_device != self.m_sink_card_profile_device || route_index < 0 || !props)
        return;

    bool const had_pending = self.m_apply_pending_after_route;
    self.m_have_route = true;
    self.m_route_index = route_index;
    self.m_route_device = route_device;
    if (had_pending) {
        self.m_apply_pending_after_route = false;
        self.apply_sink_locked();
        return;
    }
    self.update_from_props(props);
}

}
