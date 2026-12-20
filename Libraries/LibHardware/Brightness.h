/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Noncopyable.h>
#include <AK/StringView.h>

struct DBusConnection;

namespace Hardware {

// Controls the machine's screen backlight through the Linux backlight class.
//
// Reads come straight from /sys/class/backlight/<device>/{brightness,max_brightness}.
// Writes are attempted directly first (useful for a test fixture and for a
// session that happens to have write permission), and otherwise go through
// systemd-logind's Session.SetBrightness("backlight", <device>, <value>), which
// is how an unprivileged desktop adjusts laptop brightness.
class BrightnessController {
    AK_MAKE_NONCOPYABLE(BrightnessController);
    AK_MAKE_NONMOVABLE(BrightnessController);

public:
    static constexpr int minimum_percentage = 1;

    explicit BrightnessController(StringView backlight_root = "/sys/class/backlight"sv);
    ~BrightnessController();

    bool has_backlight() const { return m_max_brightness > 0; }
    ByteString const& device_name() const { return m_device_name; }
    int raw_brightness() const { return m_brightness; }
    int max_brightness() const { return m_max_brightness; }
    int percentage() const;

    // Re-scan the backlight class. Returns true if the device or brightness
    // changed since the previous call (so a UI can update its slider).
    bool refresh();

    // Set the backlight to 1..100% (clamped). Returns false if no backlight is
    // present or the write failed.
    bool set_percentage(int percentage);

    // Adjust relative to the current hardware value (keyboard brightness keys).
    // Refreshes first so a change made by another tool is not clobbered.
    bool adjust_percentage(int delta_percentage);

private:
    enum class WritePath {
        Unknown,
        Direct,
        Logind,
    };

    bool apply_raw(int raw);
    bool write_direct(int raw);
    bool write_logind(int raw);
    bool ensure_bus();
    void close_bus();

    ByteString m_root;
    ByteString m_device_name;
    ByteString m_brightness_path;
    int m_brightness { 0 };
    int m_max_brightness { 0 };
    WritePath m_write_path { WritePath::Unknown };
    DBusConnection* m_bus { nullptr };
    bool m_logged_failure { false };
};

}
