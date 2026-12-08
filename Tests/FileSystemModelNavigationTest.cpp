/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Regression: FileManager keeps a model index from its tree view between
// selection changes. Before the fix, navigating the model left that index
// pointing at a Node owned by the old tree, and the next selection wrote
// `selected` through the freed Node (a use-after-free that could tear down the
// whole FileManager process while drilling through folders).
//
// The fix clears the remembered index when the model invalidates. This driver
// creates a small tree, selects a subdirectory, navigates into it, and checks
// that both the remembered index is gone and selecting an item in the new tree
// still works.
#include <AK/ByteString.h>
#include <LibCore/Directory.h>
#include <LibGUI/Application.h>
#include <LibGUI/FileSystemModel.h>
#include <LibMain/Main.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

namespace {

int g_failures = 0;

void fail(char const* what)
{
    warnln("FAIL: {}", what);
    ++g_failures;
}

}

ErrorOr<int> serenity_main(Main::Arguments arguments)
{
    auto app = TRY(GUI::Application::create(arguments));
    (void)app;

    char directory_template[] = "/tmp/sde-filemodel-navigation-XXXXXX";
    auto* directory = mkdtemp(directory_template);
    if (!directory) {
        warnln("FAIL: could not create a temporary directory");
        return 1;
    }

    auto root = ByteString { directory };
    auto subdirectory = ByteString::formatted("{}/sub", root);
    auto child = ByteString::formatted("{}/child", subdirectory);
    TRY(Core::Directory::create(subdirectory, Core::Directory::CreateDirectories::Yes));
    TRY(Core::Directory::create(child, Core::Directory::CreateDirectories::Yes));

    {
        auto model = GUI::FileSystemModel::create(root, GUI::FileSystemModel::Mode::DirectoriesOnly);

        auto subdirectory_index = model->index(subdirectory, (int)GUI::FileSystemModel::Column::Name);
        if (!subdirectory_index.is_valid()) {
            fail("no model index for the subdirectory");
        } else {
            model->update_node_on_selection(subdirectory_index, true);
            model->m_previously_selected_index = subdirectory_index;
            model->set_root_path(subdirectory);

            if (model->m_previously_selected_index.is_valid())
                fail("navigation kept the previous tree's selected index");

            auto child_index = model->index(child, (int)GUI::FileSystemModel::Column::Name);
            if (!child_index.is_valid()) {
                fail("no model index for the child directory after navigation");
            } else {
                model->update_node_on_selection(child_index, true);
                model->update_node_on_selection(child_index, false);
            }
        }
    }

    ::rmdir(child.characters());
    ::rmdir(subdirectory.characters());
    ::rmdir(root.characters());

    if (g_failures != 0) {
        warnln("{} check(s) failed", g_failures);
        return 1;
    }

    outln("ok: navigation drops the previous selection");
    return 0;
}
