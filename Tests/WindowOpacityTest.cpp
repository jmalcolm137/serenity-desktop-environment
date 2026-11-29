/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Regression test for window opacity / alpha-channel support (commit a0bfeaf and
// libgui-wayland commit e7b26ae):
//
// 1. The server-side frame in Frame.cpp used to fill `buffers.background` (the
//    scene rect behind the client content area) with opaque palette window grey.
//    A server-decorated LibGUI window with `has_alpha_channel() == true` (such as
//    Terminal with background opacity < 255) therefore blended against opaque
//    grey instead of the window or desktop behind it.
// 2. When `Terminal.ini` is updated with `[Window] Opacity=<val>` (< 255), a
//    running Terminal must reload the config, enable its alpha channel, and
//    blend its background against what sits behind its server-decorated frame.
//
// Driven by scripts/run-window-opacity-test.sh.

#include "LibWM.h"
#include <AK/ByteString.h>
#include <AK/StringView.h>
#include <LibCore/ElapsedTimer.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibGUI/Application.h>
#include <LibGUI/ConnectionToWindowServer.h>
#include <LibGUI/Painter.h>
#include <LibGUI/Widget.h>
#include <LibGUI/Window.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Color.h>
#include <LibMain/Main.h>
#include <stdio.h>
#include <unistd.h>

namespace {

class SolidColorWidget final : public GUI::Widget {
    C_OBJECT(SolidColorWidget);

public:
    void set_fill_color(Gfx::Color color)
    {
        m_color = color;
        update();
    }

private:
    explicit SolidColorWidget(Gfx::Color color)
        : m_color(color)
    {
    }

    virtual void paint_event(GUI::PaintEvent& event) override
    {
        GUI::Painter painter(*this);
        painter.add_clip_rect(event.rect());
        painter.clear_rect(event.rect(), m_color);
    }

    Gfx::Color m_color;
};

void pump_for_ms(int ms)
{
    Core::ElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        usleep(2000);
    }
}

RefPtr<Gfx::Bitmap> capture_region(Gfx::IntRect const& rect)
{
    auto response = GUI::ConnectionToWindowServer::the().get_screen_bitmap(rect, {});
    if (!response.is_valid())
        return nullptr;
    return response.bitmap();
}

bool is_red(Gfx::Color c)
{
    return c.red() > 215 && c.green() < 30 && c.blue() < 30;
}

bool is_purple_blend(Gfx::Color c)
{
    // 50% blue (0, 0, 255, 128) over pure red (255, 0, 0) yields ~127 red, 0 green, ~128 blue.
    // If blended over opaque grey (192, 192, 192), green would be ~96.
    return c.red() > 85 && c.blue() > 85 && c.green() < 25;
}

bool is_green(Gfx::Color c)
{
    return c.green() > 150 && c.red() < 30 && c.blue() < 30;
}

ErrorOr<int> run_terminal_backdrop_mode(StringView terminal_ini_path)
{
    auto backdrop = GUI::Window::construct();
    backdrop->set_title("Opacity Backdrop");
    backdrop->set_rect(100, 100, 360, 240);
    backdrop->set_frameless(true);
    (void)backdrop->set_main_widget<SolidColorWidget>(Gfx::Color(255, 0, 0));
    backdrop->show();

    // Wait until the red backdrop itself is mapped and visible in the capture.
    bool backdrop_visible = false;
    for (int attempt = 0; attempt < 50; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 360, 240 });
        if (bmp && is_red(bmp->get_pixel(240, 150))) {
            backdrop_visible = true;
            break;
        }
    }
    if (!backdrop_visible) {
        warnln("FAIL: Opacity Backdrop did not become visible");
        return 1;
    }

    outln("BACKDROP_READY");
    fflush(stdout);

    // Wait for Terminal to map on top of the red backdrop at (100, 100, 360, 240)
    // with its initial opaque black background (Opacity=255).
    Gfx::Color opaque_sample {};
    bool saw_opaque_terminal = false;
    for (int attempt = 0; attempt < 60; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 360, 240 });
        if (!bmp)
            continue;
        // Sample inside Terminal's client area, away from the top-left shell prompt text.
        opaque_sample = bmp->get_pixel(240, 150);
        if (opaque_sample.red() < 35 && opaque_sample.green() < 35 && opaque_sample.blue() < 35) {
            saw_opaque_terminal = true;
            break;
        }
    }

    if (!saw_opaque_terminal) {
        warnln("FAIL: Terminal did not cover backdrop with opaque background (last sample={})", opaque_sample.to_byte_string());
        return 1;
    }
    outln("OPACITY-TEST: terminal opaque sample={}", opaque_sample.to_byte_string());
    fflush(stdout);

    // Let Terminal finish its initial configure/resize before rewriting Terminal.ini.
    pump_for_ms(500);

    // Rewrite Terminal.ini to set Opacity=100 (translucent), just as TerminalSettings does.
    {
        auto file = TRY(Core::File::open(terminal_ini_path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
        TRY(file->write_until_depleted("[Window]\nOpacity=100\n"sv.bytes()));
    }

    // Wait for ConfigServerConnection's FileWatcher to notify Terminal and for
    // Terminal to repaint with an alpha channel over the red backdrop.
    Gfx::Color translucent_sample {};
    bool saw_translucent_terminal = false;
    for (int attempt = 0; attempt < 60; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 360, 240 });
        if (!bmp)
            continue;
        translucent_sample = bmp->get_pixel(240, 150);
        // Black at opacity 100/255 over pure red (255, 0, 0) yields R ~ 155, G = 0, B = 0.
        // Over opaque frame grey (192, 192, 192), R == G == B ~ 117.
        if (translucent_sample.red() > 90 && translucent_sample.green() < 30 && translucent_sample.blue() < 30) {
            saw_translucent_terminal = true;
            break;
        }
    }

    if (!saw_translucent_terminal) {
        warnln("FAIL: Terminal background did not blend with red backdrop after Opacity=100 (sample={})", translucent_sample.to_byte_string());
        return 1;
    }

    outln("OPACITY-TEST: terminal translucent sample={}", translucent_sample.to_byte_string());
    fflush(stdout);
    return 0;
}

}

ErrorOr<int> serenity_main(Main::Arguments arguments)
{
    LibWM::initialize();
    auto app = TRY(GUI::Application::create(arguments));
    (void)app;

    if (arguments.strings.size() >= 3 && arguments.strings[1] == "--backdrop-for-terminal"sv)
        return run_terminal_backdrop_mode(arguments.strings[2]);

    // 1. Opaque red backdrop window at (100, 100, 260, 180).
    auto backdrop = GUI::Window::construct();
    backdrop->set_title("Opacity Backdrop");
    backdrop->set_rect(100, 100, 260, 180);
    (void)backdrop->set_main_widget<SolidColorWidget>(Gfx::Color(255, 0, 0));
    backdrop->show();
    pump_for_ms(300);

    // 2. Server-decorated alpha foreground window at the same (100, 100, 260, 180)
    //    painting 50% translucent blue (0, 0, 255, 128).
    auto foreground = GUI::Window::construct();
    foreground->set_title("Opacity Foreground");
    foreground->set_rect(100, 100, 260, 180);
    foreground->set_has_alpha_channel(true);
    auto fg_widget = foreground->set_main_widget<SolidColorWidget>(Gfx::Color(0, 0, 255, 128));
    foreground->show();

    Gfx::Color titlebar_px {};
    Gfx::Color blend_px {};
    bool phase1_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 260, 180 });
        if (!bmp)
            continue;
        titlebar_px = bmp->get_pixel(130, 10);
        blend_px = bmp->get_pixel(130, 100);
        if (!is_red(titlebar_px) && is_purple_blend(blend_px)) {
            phase1_ok = true;
            break;
        }
    }

    outln("OPACITY-TEST: phase1 titlebar={} content_blend={}", titlebar_px.to_byte_string(), blend_px.to_byte_string());
    if (!phase1_ok) {
        warnln("FAIL: 50% blue alpha window did not blend with red backdrop behind server frame");
        return 1;
    }

    // 3. Fully transparent content (alpha = 0): the red backdrop must shine
    //    through completely while the server-drawn titlebar stays opaque.
    fg_widget->set_fill_color(Gfx::Color(0, 0, 0, 0));
    Gfx::Color clear_px {};
    Gfx::Color clear_titlebar_px {};
    bool phase2_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 260, 180 });
        if (!bmp)
            continue;
        clear_titlebar_px = bmp->get_pixel(130, 10);
        clear_px = bmp->get_pixel(130, 100);
        if (!is_red(clear_titlebar_px) && is_red(clear_px)) {
            phase2_ok = true;
            break;
        }
    }

    outln("OPACITY-TEST: phase2 titlebar={} transparent_content={}", clear_titlebar_px.to_byte_string(), clear_px.to_byte_string());
    if (!phase2_ok) {
        warnln("FAIL: transparent alpha content did not reveal red backdrop");
        return 1;
    }

    // 4. Disable alpha channel (opaque green): must completely cover the red backdrop.
    foreground->set_has_alpha_channel(false);
    fg_widget->set_fill_color(Gfx::Color(0, 180, 0, 255));
    Gfx::Color opaque_px {};
    bool phase3_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 260, 180 });
        if (!bmp)
            continue;
        opaque_px = bmp->get_pixel(130, 100);
        if (is_green(opaque_px)) {
            phase3_ok = true;
            break;
        }
    }

    outln("OPACITY-TEST: phase3 opaque_content={}", opaque_px.to_byte_string());
    if (!phase3_ok) {
        warnln("FAIL: disabling alpha channel did not produce opaque content");
        return 1;
    }

    // 5. Re-enable alpha channel at runtime (false -> true) with 50% blue (0, 0, 255, 128).
    foreground->set_has_alpha_channel(true);
    fg_widget->set_fill_color(Gfx::Color(0, 0, 255, 128));
    Gfx::Color reenabled_px {};
    bool phase4_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 260, 180 });
        if (!bmp)
            continue;
        reenabled_px = bmp->get_pixel(130, 100);
        if (is_purple_blend(reenabled_px)) {
            phase4_ok = true;
            break;
        }
    }
    outln("OPACITY-TEST: phase4 reenabled_alpha_content={}", reenabled_px.to_byte_string());
    if (!phase4_ok) {
        warnln("FAIL: re-enabling alpha channel at runtime did not blend with red backdrop");
        return 1;
    }

    outln("OPACITY-TEST: PASSED");
    fflush(stdout);
    return 0;
}
