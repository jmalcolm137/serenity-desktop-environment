/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Regression test for Window::set_frameless / serenity_toplevel.set_frameless
// (commit 9d176d7 and libgui-wayland commit 6e2465b):
//
// 1. A window created with `set_frameless(true)` before `show()` (like `Eyes -h`)
//    must map without server-side decorations: its content starts at (0, 0) of
//    the window rect.
// 2. Calling `window->set_frameless(true)` at runtime (like Eyes' "Show Window
//    Frame" action) must hide the compositor's frame buffers, zero the frame
//    insets, and allow pointer presses in the former titlebar band to reach the
//    client widget rather than being intercepted by `hit_test_frame()`.
// 3. Calling `window->set_frameless(false)` at runtime must restore the
//    compositor's server-drawn titlebar and border strips.
//
// Driven by scripts/run-window-frameless-test.sh.

#include "LibWM.h"
#include <AK/ByteString.h>
#include <AK/StringView.h>
#include <LibCore/ElapsedTimer.h>
#include <LibCore/EventLoop.h>
#include <LibGUI/Action.h>
#include <LibGUI/Application.h>
#include <LibGUI/ConnectionToWindowServer.h>
#include <LibGUI/Event.h>
#include <LibGUI/Menu.h>
#include <LibGUI/Painter.h>
#include <LibGUI/Widget.h>
#include <LibGUI/Window.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Color.h>
#include <LibMain/Main.h>
#include <stdio.h>
#include <unistd.h>

namespace {

class TestCanvasWidget final : public GUI::Widget {
    C_OBJECT(TestCanvasWidget);

public:
    bool clicked_in_titlebar_band() const { return m_clicked_in_titlebar_band; }
    Gfx::IntPoint last_click() const { return m_last_click; }

private:
    explicit TestCanvasWidget(Gfx::Color color)
        : m_color(color)
    {
    }

    virtual void paint_event(GUI::PaintEvent& event) override
    {
        GUI::Painter painter(*this);
        painter.add_clip_rect(event.rect());
        painter.clear_rect(event.rect(), m_color);
    }

    virtual void mousedown_event(GUI::MouseEvent& event) override
    {
        m_last_click = event.position();
        if (event.position().y() < 20)
            m_clicked_in_titlebar_band = true;
        outln("FRAMELESS-TEST: client mousedown at {},{}", event.position().x(), event.position().y());
        fflush(stdout);
    }

    Gfx::Color m_color;
    bool m_clicked_in_titlebar_band { false };
    Gfx::IntPoint m_last_click {};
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

bool is_green(Gfx::Color c)
{
    return c.green() > 170 && c.red() < 30 && c.blue() < 30;
}

bool is_blue(Gfx::Color c)
{
    return c.blue() > 215 && c.red() < 30 && c.green() < 110;
}

bool is_red(Gfx::Color c)
{
    return c.red() > 215 && c.green() < 30 && c.blue() < 30;
}

ErrorOr<int> run_eyes_backdrop_mode()
{
    auto backdrop = GUI::Window::construct();
    backdrop->set_title("Frameless Backdrop");
    backdrop->set_rect(100, 100, 240, 180);
    backdrop->set_frameless(true);
    (void)backdrop->set_main_widget<TestCanvasWidget>(Gfx::Color(255, 0, 0));
    backdrop->show();

    bool backdrop_visible = false;
    for (int attempt = 0; attempt < 50; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 150, 100 });
        if (bmp && is_red(bmp->get_pixel(2, 30))) {
            backdrop_visible = true;
            break;
        }
    }
    if (!backdrop_visible) {
        warnln("FAIL: Frameless Backdrop did not become visible");
        return 1;
    }

    outln("EYES_BACKDROP_READY");
    fflush(stdout);

    // Wait for `Eyes -h` to map on top of the red backdrop at (100, 100, 150, 100).
    // With `Eyes -h` frameless + alpha channel:
    //   - (2, 6) is inside the top 22px band (where a server-drawn titlebar would
    //     otherwise sit) and outside the curved eye ellipses -> must show the pure
    //     red backdrop underneath.
    //   - (2, 26) is inside the left 4px border band (where a framed window's left
    //     border would sit) -> must also show the pure red backdrop underneath.
    //   - (37, 55) (center of the left eye) must be painted by Eyes (not red).
    Gfx::Color top_corner_px {};
    Gfx::Color left_edge_px {};
    Gfx::Color eye_px {};
    bool eyes_frameless_ok = false;
    for (int attempt = 0; attempt < 60; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 100, 100, 150, 100 });
        if (!bmp)
            continue;
        top_corner_px = bmp->get_pixel(2, 6);
        left_edge_px = bmp->get_pixel(2, 26);
        eye_px = bmp->get_pixel(37, 55);
        if (is_red(top_corner_px) && is_red(left_edge_px) && !is_red(eye_px)) {
            eyes_frameless_ok = true;
            break;
        }
    }

    outln("FRAMELESS-TEST: eyes_h top_corner={} left_edge={} eye_center={}",
        top_corner_px.to_byte_string(), left_edge_px.to_byte_string(), eye_px.to_byte_string());
    fflush(stdout);
    if (!eyes_frameless_ok) {
        warnln("FAIL: Eyes -h did not render frameless over the red backdrop");
        return 1;
    }
    return 0;
}

}

ErrorOr<int> serenity_main(Main::Arguments arguments)
{
    LibWM::initialize();
    auto app = TRY(GUI::Application::create(arguments));
    (void)app;

    if (arguments.strings.size() >= 2 && arguments.strings[1] == "--backdrop-for-eyes"sv)
        return run_eyes_backdrop_mode();

    // 0. A frameless window that places itself before show() must keep that
    //    origin. CatDog's speech bubble calls move_to() before show(), so the
    //    position request arrives before the first commit; the compositor used
    //    to cascade the window instead, which put the advice next to CatDog
    //    rather than above it.
    auto preplaced = GUI::Window::construct();
    preplaced->set_title("Frameless Preplaced");
    preplaced->set_rect(0, 0, 120, 60);
    preplaced->set_frameless(true);
    (void)preplaced->set_main_widget<TestCanvasWidget>(Gfx::Color(255, 220, 0));
    preplaced->move_to(700, 450);
    preplaced->show();

    Gfx::Color preplaced_px {};
    bool preplaced_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp = capture_region({ 700, 450, 40, 40 });
        if (!bmp)
            continue;
        preplaced_px = bmp->get_pixel(10, 10);
        if (preplaced_px.red() > 215 && preplaced_px.green() > 180 && preplaced_px.blue() < 60) {
            preplaced_ok = true;
            break;
        }
    }
    outln("FRAMELESS-TEST: preplaced pixel={} at {},{}", preplaced_px.to_byte_string(),
        preplaced->position().x(), preplaced->position().y());
    if (!preplaced_ok) {
        warnln("FAIL: a frameless window positioned before show() was not placed at that origin");
        return 1;
    }

    // 1. Window created initially frameless before show() at (400, 100, 200, 150).
    auto initial_frameless = GUI::Window::construct();
    initial_frameless->set_title("Frameless Initial");
    initial_frameless->set_rect(400, 100, 200, 150);
    initial_frameless->set_frameless(true);
    (void)initial_frameless->set_main_widget<TestCanvasWidget>(Gfx::Color(0, 80, 255));
    // A menu bar must not be drawn on a frameless window: the top band checked
    // below stays client-blue instead of becoming the menubar strip.
    auto initial_menu = initial_frameless->add_menu("&File"_string);
    initial_menu->add_action(GUI::Action::create("&Open", [](auto&) { }));
    initial_frameless->show();

    // 2. Window created with a normal server-side frame at (100, 100, 240, 180).
    auto target = GUI::Window::construct();
    target->set_title("Frameless Target");
    target->set_rect(100, 100, 240, 180);
    auto target_widget = target->set_main_widget<TestCanvasWidget>(Gfx::Color(0, 200, 0));
    // Runtime set_frameless(true) must hide this menu bar too; the former
    // titlebar-band pixel checked in step 2 must become client green.
    auto target_menu = target->add_menu("&File"_string);
    target_menu->add_action(GUI::Action::create("&Open", [](auto&) { }));
    target->show();

    // Verify initial states:
    // - "Frameless Initial" has blue client pixels at (60, 8) (top band) and (1, 60) (left edge).
    // - "Frameless Target" has server-drawn frame pixels (not green) at (80, 10) and (1, 90),
    //   and green content at (80, 80).
    Gfx::Color init_top {}, init_left {};
    Gfx::Color framed_titlebar {}, framed_border {}, framed_content {};
    bool step1_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp_init = capture_region({ 400, 100, 200, 150 });
        auto bmp_target = capture_region({ 100, 100, 240, 180 });
        if (!bmp_init || !bmp_target)
            continue;
        init_top = bmp_init->get_pixel(60, 8);
        init_left = bmp_init->get_pixel(1, 60);
        framed_titlebar = bmp_target->get_pixel(80, 10);
        framed_border = bmp_target->get_pixel(1, 90);
        framed_content = bmp_target->get_pixel(80, 80);

        if (is_blue(init_top) && is_blue(init_left)
            && !is_green(framed_titlebar) && !is_green(framed_border) && is_green(framed_content)) {
            step1_ok = true;
            break;
        }
    }

    outln("FRAMELESS-TEST: step1 initial_frameless_top={} initial_frameless_left={} framed_titlebar={} framed_border={} framed_content={}",
        init_top.to_byte_string(), init_left.to_byte_string(),
        framed_titlebar.to_byte_string(), framed_border.to_byte_string(), framed_content.to_byte_string());
    if (!step1_ok) {
        warnln("FAIL: initial framed/frameless pixel state did not match expectations");
        return 1;
    }

    // 3. A frameless window may place itself (SerenityOS Window::move_to()).
    //    xdg-shell has no absolute positioning request, so this exercises
    //    serenity_toplevel.set_position(). CatDog and its advice bubble use it
    //    to roam across the desktop; normal toplevels stay compositor-placed.
    initial_frameless->move_to(600, 300);
    Gfx::IntPoint moved_position {};
    bool move_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(50);
        moved_position = initial_frameless->position();
        if (moved_position == Gfx::IntPoint { 600, 300 }) {
            move_ok = true;
            break;
        }
    }
    outln("FRAMELESS-TEST: move position={},{}", moved_position.x(), moved_position.y());
    if (!move_ok) {
        warnln("FAIL: a frameless window could not move itself with Window::move_to()");
        return 1;
    }

    // 4. Hide the frame at runtime (`target->set_frameless(true)`).
    target->set_frameless(true);
    target_widget->update();

    Gfx::Color frameless_top {}, frameless_left {};
    bool step2_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp_target = capture_region({ 100, 100, 240, 180 });
        if (!bmp_target)
            continue;
        frameless_top = bmp_target->get_pixel(80, 10);
        frameless_left = bmp_target->get_pixel(1, 90);
        if (is_green(frameless_top) && is_green(frameless_left)) {
            step2_ok = true;
            break;
        }
    }

    outln("FRAMELESS-TEST: step2 runtime_frameless_top={} runtime_frameless_left={}",
        frameless_top.to_byte_string(), frameless_left.to_byte_string());
    if (!step2_ok) {
        warnln("FAIL: set_frameless(true) at runtime did not hide the server-side frame");
        return 1;
    }

    // 5. Ask the driver to click at screen (180, 110) — i.e. offset (80, 10) inside
    //    the former titlebar band. Because the window is now frameless, hit_test_frame()
    //    must not intercept the press as a titlebar drag.
    outln("FRAMELESS_READY_FOR_CLICK");
    fflush(stdout);

    for (int attempt = 0; attempt < 50; ++attempt) {
        pump_for_ms(100);
        if (target_widget->clicked_in_titlebar_band())
            break;
    }

    if (!target_widget->clicked_in_titlebar_band()) {
        warnln("FAIL: click in the former titlebar band did not reach the frameless client widget");
        return 1;
    }

    // 6. Restore the frame at runtime (`target->set_frameless(false)`).
    target->set_frameless(false);
    target_widget->update();

    Gfx::Color restored_titlebar {}, restored_border {}, restored_content {};
    bool step3_ok = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
        pump_for_ms(100);
        auto bmp_target = capture_region({ 100, 100, 240, 180 });
        if (!bmp_target)
            continue;
        restored_titlebar = bmp_target->get_pixel(80, 10);
        restored_border = bmp_target->get_pixel(1, 90);
        restored_content = bmp_target->get_pixel(80, 80);
        if (!is_green(restored_titlebar) && !is_green(restored_border) && is_green(restored_content)) {
            step3_ok = true;
            break;
        }
    }

    outln("FRAMELESS-TEST: step3 restored_titlebar={} restored_border={} restored_content={}",
        restored_titlebar.to_byte_string(), restored_border.to_byte_string(), restored_content.to_byte_string());
    if (!step3_ok) {
        warnln("FAIL: set_frameless(false) at runtime did not restore the server-side frame");
        return 1;
    }

    outln("FRAMELESS-TEST: PASSED");
    fflush(stdout);
    return 0;
}
