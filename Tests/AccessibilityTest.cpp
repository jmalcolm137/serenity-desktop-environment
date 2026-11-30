/*
 * Copyright (c) 2026, libgui-wayland contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "LibWM.h"
#include <LibGUI/Application.h>
#include <LibGUI/Button.h>
#include <LibGUI/Label.h>
#include <LibGUI/Slider.h>
#include <LibGUI/TabWidget.h>
#include <LibGUI/TextEditor.h>
#include <LibGUI/Widget.h>
#include <LibGUI/Window.h>
#include <LibMain/Main.h>

// Payload for the AT-SPI test. It has one of each interface the accessibility
// server exposes: a frame, a label/Text node, a Button/Action node, and an
// editable TextEditor (Text + EditableText).
ErrorOr<int> serenity_main(Main::Arguments arguments)
{
    LibWM::initialize();
    auto app = TRY(GUI::Application::create(arguments));

    auto window = GUI::Window::construct();
    window->set_title("Accessibility Test");
    window->set_rect(200, 100, 400, 460);

    auto main_widget = window->set_main_widget<GUI::Widget>();

    auto& label = main_widget->add<GUI::Label>("Hello accessibility"_string);
    label.set_relative_rect(20, 20, 240, 24);

    auto& button = main_widget->add<GUI::Button>("Press me"_string);
    button.set_relative_rect(20, 60, 120, 28);
    button.on_click = [&](auto) {
        label.set_text("Button activated"_string);
        label.set_focus(true);
    };

    auto& editor = main_widget->add<GUI::TextEditor>();
    editor.set_relative_rect(20, 110, 340, 150);
    editor.set_text("editable text"sv);

    auto& slider = main_widget->add<GUI::Slider>();
    slider.set_relative_rect(20, 280, 340, 24);
    slider.set_range(0, 100);
    slider.set_value(42);

    auto& tabs = main_widget->add<GUI::TabWidget>();
    tabs.set_relative_rect(20, 320, 340, 120);
    tabs.add_tab<GUI::Label>("One"_string);
    tabs.add_tab<GUI::Label>("Two"_string);

    window->show();
    return app->exec();
}
