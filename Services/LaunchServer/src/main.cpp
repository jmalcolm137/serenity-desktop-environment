/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The SDE session LaunchServer.
//
// When SDE is running, an application's launch portal connects *here* instead of
// to the in-process fallback inside libgui-wayland. See
// docs/06-service-layering.md: libgui-wayland stays compositor-agnostic (it keeps
// the in-process fallback), while the session owns the shared service.
//
// It reuses the same handler resolution (Launch::HandlerDatabase) and the same
// protocol implementation (LibWM::LaunchServerConnection) as the fallback, so
// behaviour is identical whether or not SDE is present.
//
// The applications' host directory must be given via LIBWM_APP_BIN_DIR: they are
// not built next to this service.

#include <AK/LexicalPath.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Vector.h>
#include <LibCore/Directory.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/LocalServer.h>
#include <LibCore/SessionManagement.h>
#include <LibCore/System.h>
#include <LibMain/Main.h>

#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "LaunchServerConnection.h"

// Applications spawned by this service inherit its environment. Any X11 client
// among them (xterm, Firefox, ...) must reach the *SDE* Xwayland, not the host X
// server the session may have inherited (the launcher runs this service before
// the compositor, so at start DISPLAY is still the host's). The compositor writes
// the Xwayland DISPLAY to the session state file when it starts Xwayland; adopt
// it, waiting briefly since the compositor starts after this service.
static void adopt_session_display()
{
    ByteString directory;
    if (auto const* dir = getenv("SDE_STATE_DIR"); dir && *dir)
        directory = ByteString(dir);
    else if (auto const* config = getenv("XDG_CONFIG_HOME"); config && *config)
        directory = ByteString::formatted("{}/sde", config);
    else if (auto const* home = getenv("HOME"); home && *home)
        directory = ByteString::formatted("{}/.config/sde", home);
    else
        directory = ByteString { "/tmp/sde" };

    auto const path = ByteString::formatted("{}/xwayland-display", directory);
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (auto file = Core::File::open(path, Core::File::OpenMode::Read); !file.is_error()) {
            if (auto contents = file.value()->read_until_eof(); !contents.is_error()) {
                auto display = StringView { contents.value() }.trim_whitespace();
                if (!display.is_empty()) {
                    setenv("DISPLAY", ByteString(display).characters(), 1);
                    dbgln("SDE LaunchServer: using session Xwayland DISPLAY={}", display);
                    return;
                }
            }
        }
        usleep(100 * 1000);
    }
    dbgln("SDE LaunchServer: no session Xwayland display found; leaving DISPLAY unchanged");
}

static bool path_contains_symlink_or_non_directory(ByteString const& path)
{
    if (path.is_empty() || path[0] != '/')
        return true;
    for (size_t i = 1; i <= path.length(); ++i) {
        if (i != path.length() && path[i] != '/')
            continue;
        if (i == 0)
            continue;
        auto component = path.substring(0, i);
        if (component.is_empty() || component == "/"sv)
            continue;
        struct stat status {};
        if (::lstat(component.characters(), &status) == 0) {
            if (S_ISLNK(status.st_mode) || !S_ISDIR(status.st_mode))
                return true;
        } else if (errno == ENOENT) {
            // The remaining components do not exist yet; Directory::create will
            // make them under the verified directory prefix.
            return false;
        } else {
            return true;
        }
    }
    return false;
}

ErrorOr<int> serenity_main(Main::Arguments)
{
    Core::EventLoop loop;

    auto path = TRY(Core::SessionManagement::parse_path_with_sid("/tmp/session/%sid/portal/launch"sv));

    // The session runtime directory may not exist yet, and a crashed predecessor
    // may have left a socket file behind. Keep the directory private and refuse
    // to use one owned by another user or reached through a symlink.
    auto directory_path = LexicalPath(path).dirname().to_byte_string();
    if (path_contains_symlink_or_non_directory(directory_path)) {
        warnln("SDE LaunchServer: refusing session directory '{}': symlink or non-directory component", directory_path);
        return Error::from_string_literal("SDE LaunchServer: unsafe session directory");
    }
    {
        struct stat status {};
        if (::lstat(directory_path.characters(), &status) == 0) {
            if (!S_ISDIR(status.st_mode) || status.st_uid != getuid()) {
                warnln("SDE LaunchServer: refusing session directory '{}': not a directory owned by uid {}", directory_path, getuid());
                return Error::from_string_literal("SDE LaunchServer: unsafe session directory");
            }
        } else {
            TRY(Core::Directory::create(LexicalPath(path).dirname(), Core::Directory::CreateDirectories::Yes, 0700));
            if (::lstat(directory_path.characters(), &status) != 0 || !S_ISDIR(status.st_mode) || status.st_uid != getuid()) {
                warnln("SDE LaunchServer: could not secure session directory '{}'", directory_path);
                return Error::from_string_literal("SDE LaunchServer: could not secure session directory");
            }
        }
        (void)::chmod(directory_path.characters(), 0700);
    }
    (void)Core::System::unlink(path);

    // Adopt the session Xwayland DISPLAY for the applications we spawn (above).
    adopt_session_display();

    auto server = TRY(Core::LocalServer::try_create());

    // Keep the accepted connections alive for the lifetime of the service.
    static Vector<NonnullRefPtr<LibWM::LaunchServerConnection>> connections;
    server->on_accept = [&](NonnullOwnPtr<Core::LocalSocket> socket) {
        dbgln("SDE LaunchServer: client connected");
        connections.append(LibWM::LaunchServerConnection::create(move(socket)));
    };

    if (!server->listen(path))
        return Error::from_string_literal("SDE LaunchServer: could not listen on the launch portal");
    dbgln("SDE LaunchServer: listening on '{}'", path);

    return loop.exec();
}
