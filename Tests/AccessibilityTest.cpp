/*
 * Copyright (c) 2026, libgui-wayland contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "LibWM.h"
#include <LibGUI/Application.h>
#include <LibGUI/Button.h>
#include <LibGUI/ItemListModel.h>
#include <LibGUI/ListView.h>
#include <LibGUI/Label.h>
#include <LibGUI/Slider.h>
#include <LibGUI/TabWidget.h>
#include <LibGUI/TableView.h>
#include <LibGUI/TextBox.h>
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
    window->set_rect(100, 50, 500, 620);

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

    auto& name_label = main_widget->add<GUI::Label>("Name"_string);
    name_label.set_relative_rect(20, 320, 120, 20);
    auto& name_box = main_widget->add<GUI::TextBox>();
    name_box.set_relative_rect(150, 318, 210, 24);

    auto& table = main_widget->add<GUI::TableView>();
    table.set_relative_rect(20, 356, 440, 120);
    table.set_selection_mode(GUI::AbstractView::SelectionMode::MultiSelection);
    Vector<Vector<ByteString>> rows;
    rows.append(Vector<ByteString> { "one", "two" });
    rows.append(Vector<ByteString> { "three", "four" });
    rows.append(Vector<ByteString> { "five", "six" });
    Vector<String> columns { "A"_string, "B"_string };
    table.set_model(GUI::ItemListModel<ByteString, Vector<Vector<ByteString>>, Vector<String>>::create(rows, columns));

    auto& list = main_widget->add<GUI::ListView>();
    list.set_relative_rect(20, 488, 200, 90);
    list.set_selection_mode(GUI::AbstractView::SelectionMode::MultiSelection);
    Vector<ByteString> items { "red", "green", "blue" };
    list.set_model(GUI::ItemListModel<ByteString>::create(items));

    auto& tabs = main_widget->add<GUI::TabWidget>();
    tabs.set_relative_rect(240, 488, 200, 110);
    tabs.add_tab<GUI::Label>("One"_string);
    tabs.add_tab<GUI::Label>("Two"_string);

    window->show();
    return app->exec();
}
