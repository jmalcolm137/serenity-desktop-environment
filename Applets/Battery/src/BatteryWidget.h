/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Vector.h>
#include <LibCore/Timer.h>
#include <LibGUI/Frame.h>
#include <LibGUI/HorizontalSlider.h>
#include <LibGUI/Widget.h>
#include <LibHardware/Brightness.h>

#include "Battery.h"

// The applet's detail popup: one row per battery with the charge level, state
// and time remaining, plus the screen brightness slider when a backlight is
// present. It is custom-painted so the row layout can follow the number of
// batteries without rebuilding a widget tree on every refresh.
class BatteryDetailsWidget final : public GUI::Frame {
    C_OBJECT(BatteryDetailsWidget);

public:
    virtual ~BatteryDetailsWidget() override = default;

    void set_batteries(Vector<Battery::Status> batteries);
    void set_brightness(bool available, int percentage);
    Gfx::IntSize preferred_size() const;

    Function<void(int)> on_brightness_change;

private:
    BatteryDetailsWidget();

    virtual void paint_event(GUI::PaintEvent&) override;
    virtual void resize_event(GUI::ResizeEvent&) override;

    Gfx::IntRect brightness_slider_rect() const;

    Vector<Battery::Status> m_batteries;
    RefPtr<GUI::HorizontalSlider> m_brightness_slider;
    bool m_brightness_available { false };
    int m_brightness_percentage { 100 };
};

// The compact (tray) representation, modeled on KDE's battery applet: a battery
// icon whose fill tracks the charge level, a charging bolt while plugged in, a
// plug when there is no battery (a desktop), an optional percentage label, a
// tooltip, and a click-to-open detail popup.
class BatteryWidget final : public GUI::Widget {
    C_OBJECT(BatteryWidget);

public:
    virtual ~BatteryWidget() override;

    bool show_percentage() const { return m_show_percentage; }
    void set_show_percentage(bool);

private:
    explicit BatteryWidget(StringView power_supply_root = "/sys/class/power_supply"sv, StringView backlight_root = "/sys/class/backlight"sv);

    virtual void paint_event(GUI::PaintEvent&) override;
    virtual void mousedown_event(GUI::MouseEvent&) override;
    virtual void context_menu_event(GUI::ContextMenuEvent&) override;
    virtual void timer_event(Core::TimerEvent&) override;
    virtual void applet_area_rect_change_event(GUI::AppletAreaRectChangeEvent&) override;

    void refresh();
    void refresh_brightness();
    void update_tooltip();
    void set_popup_visible(bool);
    void reposition_popup();
    void apply_brightness(int percentage);
    void log_brightness_if_changed();

    ByteString m_power_supply_root;
    Vector<Battery::Status> m_batteries;
    Battery::Summary m_summary;
    Hardware::BrightnessController m_brightness;
    Optional<ByteString> m_logged_brightness_device;
    Optional<int> m_logged_brightness_percentage;
    bool m_show_percentage { true };
    RefPtr<Core::Timer> m_brightness_timer;
    RefPtr<GUI::Window> m_popup;
    RefPtr<BatteryDetailsWidget> m_details;
    RefPtr<GUI::Menu> m_context_menu;
    RefPtr<GUI::Action> m_show_percentage_action;
};
