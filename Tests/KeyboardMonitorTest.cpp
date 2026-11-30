/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// A focused LibGUI window that reports the key events it receives. The
// KeyboardMonitor test uses it to prove that a watched key still reaches the
// app while a grabbed key does not.

#include "LibWM.h"
#include <LibGUI/Application.h>
#include <LibGUI/Widget.h>
#include <LibGUI/Window.h>
#include <LibMain/Main.h>
#include <stdio.h>

namespace {

class KeyLogWidget final : public GUI::Widget {
    C_OBJECT(KeyLogWidget);

private:
    virtual void keydown_event(GUI::KeyEvent& event) override
    {
        outln("APP KEY down key={} modifiers={}", static_cast<int>(event.key()), static_cast<unsigned>(event.modifiers()));
        fflush(stdout);
    }

    virtual void keyup_event(GUI::KeyEvent& event) override
    {
        outln("APP KEY up key={} modifiers={}", static_cast<int>(event.key()), static_cast<unsigned>(event.modifiers()));
        fflush(stdout);
    }
};

}

ErrorOr<int> serenity_main(Main::Arguments arguments)
{
    LibWM::initialize();
    auto app = TRY(GUI::Application::create(arguments));

    auto window = GUI::Window::construct();
    window->set_title("Keyboard Monitor Test");
    window->set_rect(200, 100, 320, 200);
    auto widget = window->set_main_widget<KeyLogWidget>();
    window->show();
    widget->set_focus(true);

    return app->exec();
}
