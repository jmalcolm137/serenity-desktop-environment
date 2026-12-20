/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "Brightness.h"

#include <AK/IterationDecision.h>
#include <AK/Optional.h>
#include <AK/QuickSort.h>
#include <AK/StdLibExtras.h>
#include <AK/Vector.h>
#include <LibCore/DirIterator.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>

#include <dbus/dbus.h>

namespace Hardware {

static Optional<int> read_number(ByteString const& path)
{
    auto file = Core::File::open(path, Core::File::OpenMode::Read);
    if (file.is_error())
        return {};
    auto contents = file.value()->read_until_eof();
    if (contents.is_error())
        return {};
    auto value = StringView { contents.value() }.trim_whitespace();
    if (value.is_empty())
        return {};
    return value.to_number<int>();
}

BrightnessController::BrightnessController(StringView backlight_root)
    : m_root(backlight_root)
{
    refresh();
}

BrightnessController::~BrightnessController()
{
    close_bus();
}

int BrightnessController::percentage() const
{
    if (!has_backlight())
        return minimum_percentage;
    int percentage = (m_brightness * 100 + m_max_brightness / 2) / m_max_brightness;
    return clamp(percentage, minimum_percentage, 100);
}

bool BrightnessController::refresh()
{
    ByteString selected_name;
    ByteString selected_path;
    int selected_brightness = 0;
    int selected_max = 0;

    Vector<ByteString> candidates;
    if (Core::Directory::for_each_entry(m_root, Core::DirIterator::SkipDots, [&](Core::DirectoryEntry const& entry, Core::Directory const&) -> ErrorOr<IterationDecision> {
            candidates.append(entry.name);
            return IterationDecision::Continue;
        }).is_error()) {
        bool const changed = has_backlight() || !m_device_name.is_empty();
        m_device_name = {};
        m_brightness_path = {};
        m_brightness = 0;
        m_max_brightness = 0;
        m_write_path = WritePath::Unknown;
        return changed;
    }

    quick_sort(candidates, [](ByteString const& a, ByteString const& b) { return a < b; });
    for (auto const& name : candidates) {
        auto directory = ByteString::formatted("{}/{}", m_root, name);
        auto max_brightness = read_number(ByteString::formatted("{}/max_brightness", directory));
        if (!max_brightness.has_value() || max_brightness.value() <= 0)
            continue;
        auto brightness = read_number(ByteString::formatted("{}/brightness", directory));
        if (!brightness.has_value())
            brightness = read_number(ByteString::formatted("{}/actual_brightness", directory));
        if (!brightness.has_value())
            continue;
        selected_name = name;
        selected_path = ByteString::formatted("{}/brightness", directory);
        selected_max = max_brightness.value();
        selected_brightness = clamp(brightness.value(), 0, selected_max);
        break;
    }

    bool const device_changed = selected_name != m_device_name || selected_path != m_brightness_path || selected_max != m_max_brightness;
    bool const changed = device_changed || selected_brightness != m_brightness;
    m_device_name = move(selected_name);
    m_brightness_path = move(selected_path);
    m_max_brightness = selected_max;
    m_brightness = selected_brightness;
    if (device_changed)
        m_write_path = WritePath::Unknown;
    return changed;
}

bool BrightnessController::adjust_percentage(int delta_percentage)
{
    refresh();
    if (!has_backlight())
        return false;
    return set_percentage(percentage() + delta_percentage);
}

bool BrightnessController::set_percentage(int percentage)
{
    if (!has_backlight())
        return false;
    percentage = clamp(percentage, minimum_percentage, 100);
    int raw = (percentage * m_max_brightness + 50) / 100;
    raw = clamp(raw, 1, m_max_brightness);
    if (raw == m_brightness)
        return true;
    return apply_raw(raw);
}

bool BrightnessController::apply_raw(int raw)
{
    bool ok = false;
    if (m_write_path != WritePath::Logind) {
        if (write_direct(raw)) {
            m_write_path = WritePath::Direct;
            ok = true;
        } else {
            m_write_path = WritePath::Logind;
        }
    }
    if (!ok)
        ok = write_logind(raw);
    if (ok) {
        m_brightness = raw;
        m_logged_failure = false;
    }
    return ok;
}

bool BrightnessController::write_direct(int raw)
{
    if (m_brightness_path.is_empty())
        return false;
    auto file = Core::File::open(m_brightness_path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate);
    if (file.is_error())
        return false;
    auto text = ByteString::formatted("{}\n", raw);
    return !file.value()->write_until_depleted(text.bytes()).is_error();
}

bool BrightnessController::ensure_bus()
{
    if (m_bus && dbus_connection_get_is_connected(m_bus))
        return true;
    close_bus();

    DBusError error;
    dbus_error_init(&error);
    m_bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, &error);
    if (!m_bus) {
        if (!m_logged_failure) {
            m_logged_failure = true;
            warnln("Brightness: cannot connect to the system bus: {}", error.message ? error.message : "unknown error");
        }
        dbus_error_free(&error);
        return false;
    }
    dbus_connection_set_exit_on_disconnect(m_bus, FALSE);
    dbus_error_free(&error);
    return true;
}

void BrightnessController::close_bus()
{
    if (!m_bus)
        return;
    dbus_connection_close(m_bus);
    dbus_connection_unref(m_bus);
    m_bus = nullptr;
}

bool BrightnessController::write_logind(int raw)
{
    if (!ensure_bus())
        return false;

    DBusMessage* message = dbus_message_new_method_call(
        "org.freedesktop.login1",
        "/org/freedesktop/login1/session/auto",
        "org.freedesktop.login1.Session",
        "SetBrightness");
    if (!message) {
        if (!m_logged_failure) {
            m_logged_failure = true;
            warnln("Brightness: could not allocate the logind SetBrightness call");
        }
        return false;
    }

    char const* subsystem = "backlight";
    char const* device = m_device_name.characters();
    dbus_uint32_t value = static_cast<dbus_uint32_t>(raw);
    if (!dbus_message_append_args(message,
            DBUS_TYPE_STRING, &subsystem,
            DBUS_TYPE_STRING, &device,
            DBUS_TYPE_UINT32, &value,
            DBUS_TYPE_INVALID)) {
        dbus_message_unref(message);
        return false;
    }

    DBusError error;
    dbus_error_init(&error);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(m_bus, message, 1000, &error);
    dbus_message_unref(message);

    bool ok = false;
    if (reply) {
        if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
            if (!m_logged_failure) {
                m_logged_failure = true;
                auto const* name = dbus_message_get_error_name(reply);
                char const* text = nullptr;
                dbus_message_get_args(reply, nullptr, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
                warnln("Brightness: logind SetBrightness failed: {} ({})", name ? name : "error", text ? text : "");
            }
        } else {
            ok = true;
        }
        dbus_message_unref(reply);
    } else {
        if (!m_logged_failure) {
            m_logged_failure = true;
            warnln("Brightness: logind SetBrightness failed: {}", error.message ? error.message : "no reply");
        }
        close_bus();
    }
    dbus_error_free(&error);
    return ok;
}

}
