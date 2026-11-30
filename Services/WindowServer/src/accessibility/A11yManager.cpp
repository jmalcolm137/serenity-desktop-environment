/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The compositor side of at-spi2-core's a11y manager.
//
// On Wayland a client only receives keys typed into its own windows. A screen
// reader needs the keys typed anywhere (to echo them) and needs to take its own
// commands before the focused app sees them. at-spi2-core therefore asks the
// compositor for an input device over the session bus:
//
//   bus name   org.freedesktop.a11y.Manager
//   object     /org/freedesktop/a11y/Manager
//   interfaces org.freedesktop.a11y.KeyboardMonitor
//              org.freedesktop.a11y.PointerLocator
//
// Only the owner of org.gnome.Orca.KeyboardMonitor may call the methods, which
// is the rule GNOME uses. Both interfaces are implemented: at-spi2-core builds
// one device out of the two, and Orca asks PointerLocator for its mouse review.
//
// The transport is the reference dbus-1 library (through the small AK wrapper
// in Tools/portal/dbus.h), not sd-bus, so this also works on a non-systemd host.

#include "A11yManager.h"

#include "Compositor.h"
#include "Pointer.h"
#include "Wlroots.h"

#include <AK/ByteString.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Vector.h>
#include <portal/dbus.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <cstdlib>
#include <cstring>
#include <dbus/dbus.h>

namespace {

constexpr char const* manager_path = "/org/freedesktop/a11y/Manager";
constexpr char const* keyboard_interface = "org.freedesktop.a11y.KeyboardMonitor";
constexpr char const* pointer_interface = "org.freedesktop.a11y.PointerLocator";
constexpr char const* orca_name = "org.gnome.Orca.KeyboardMonitor";

// XKB modifier masks that AT-SPI leaves out when matching a keystroke: Lock
// (Caps Lock) and Mod2 (Num Lock) must not change which command matches.
constexpr u32 lock_mask = 1u << 1;
constexpr u32 numlock_mask = 1u << 4;

bool is_vt_switch(xkb_keysym_t keysym)
{
    return keysym >= XKB_KEY_XF86Switch_VT_1 && keysym <= XKB_KEY_XF86Switch_VT_12;
}

struct Stroke {
    u32 keysym { 0 };
    u32 mask { 0 };
};

struct Client {
    ByteString name;
    bool watch { false };
    bool grab_keyboard { false };
    bool pointer_watched { false };
    Vector<u32> modifiers;
    Vector<Stroke> strokes;
    // Modifier keysyms this client grabbed and that are currently held, so
    // "Orca key + another key" can be grabbed too.
    Vector<u32> held_modifiers;
};

ByteString unique_name_owner(DBusConnection* connection, char const* name)
{
    DBusMessage* message = dbus_message_new_method_call(
        "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner");
    if (!message)
        return {};
    dbus_message_append_args(message, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);

    DBusError error;
    dbus_error_init(&error);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(connection, message, 1000, &error);
    dbus_message_unref(message);

    ByteString owner;
    if (reply) {
        char* value = nullptr;
        if (dbus_message_get_args(reply, &error, DBUS_TYPE_STRING, &value, DBUS_TYPE_INVALID)) {
            if (value)
                owner = value;
        }
        dbus_message_unref(reply);
    }
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);
    return owner;
}

void emit_signal_to(DBusConnection* connection, ByteString const& destination, char const* interface, char const* name, Vector<Portal::Value> const& arguments)
{
    DBusMessage* message = dbus_message_new_signal(manager_path, interface, name);
    if (!message)
        return;
    dbus_message_set_destination(message, destination.characters());
    DBusMessageIter iterator;
    dbus_message_iter_init_append(message, &iterator);
    for (auto const& argument : arguments)
        argument.append_to(&iterator);
    dbus_connection_send(connection, message, nullptr);
    dbus_connection_flush(connection);
    dbus_message_unref(message);
}

struct Manager {
    Server* server { nullptr };
    RefPtr<Portal::Service> service;
    Vector<NonnullOwnPtr<Client>> clients;

    Client* client_for(StringView name);
    bool authorize(Portal::MethodCall const&);
    void handle_keyboard(Portal::MethodCall&);
    void handle_pointer(Portal::MethodCall&);
    void emit_key(Client&, A11y::KeyEvent const&);
    void emit_pointer(Client&);
};

Manager* s_manager { nullptr };

DBusHandlerResult on_name_owner_changed(DBusConnection*, DBusMessage* message, void* data)
{
    if (!dbus_message_is_signal(message, "org.freedesktop.DBus", "NameOwnerChanged"))
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    auto& self = *static_cast<Manager*>(data);
    char* name = nullptr;
    char* old_owner = nullptr;
    char* new_owner = nullptr;
    if (dbus_message_get_args(message, nullptr,
            DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &old_owner, DBUS_TYPE_STRING, &new_owner,
            DBUS_TYPE_INVALID)) {
        if (new_owner && !*new_owner)
            self.clients.remove_first_matching([&](auto& client) { return client->name == name; });
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

Client* Manager::client_for(StringView name)
{
    for (auto& client : clients) {
        if (client->name == name)
            return client.ptr();
    }
    auto client = make<Client>();
    client->name = name;
    clients.append(move(client));
    return clients.last().ptr();
}

bool Manager::authorize(Portal::MethodCall const& call)
{
    auto const owner = unique_name_owner(service->connection(), orca_name);
    return !owner.is_empty() && owner == call.sender();
}

void Manager::handle_keyboard(Portal::MethodCall& call)
{
    if (!authorize(call)) {
        call.reply_error("org.freedesktop.DBus.Error.AccessDenied"sv,
            "only the owner of org.gnome.Orca.KeyboardMonitor may use the accessibility manager"sv);
        return;
    }
    auto* client = client_for(call.sender());
    auto const& member = call.member();
    if (member == "GrabKeyboard") {
        client->grab_keyboard = true;
    } else if (member == "UngrabKeyboard") {
        client->grab_keyboard = false;
    } else if (member == "WatchKeyboard") {
        client->watch = true;
    } else if (member == "UnwatchKeyboard") {
        client->watch = false;
    } else if (member == "SetKeyGrabs") {
        auto const* modifiers = call.argument(0);
        auto const* keystrokes = call.argument(1);
        if (!modifiers || !modifiers->is(Portal::Value::Type::Array)
            || !keystrokes || !keystrokes->is(Portal::Value::Type::Array)) {
            call.reply_error("org.freedesktop.DBus.Error.InvalidArgs"sv, "SetKeyGrabs needs au and a(uu)"sv);
            return;
        }
        Vector<u32> modifier_list;
        for (auto const& value : modifiers->container()) {
            if (value.is(Portal::Value::Type::UInt32))
                modifier_list.append(value.as_uint32());
        }
        Vector<Stroke> stroke_list;
        for (auto const& value : keystrokes->container()) {
            if (!value.is(Portal::Value::Type::Struct))
                continue;
            auto const& fields = value.container();
            if (fields.size() >= 2 && fields[0].is(Portal::Value::Type::UInt32) && fields[1].is(Portal::Value::Type::UInt32))
                stroke_list.append({ fields[0].as_uint32(), fields[1].as_uint32() });
        }
        client->modifiers = move(modifier_list);
        client->strokes = move(stroke_list);
        client->held_modifiers.clear();
    } else {
        call.reply_error("org.freedesktop.DBus.Error.UnknownMethod"sv, "unknown KeyboardMonitor method"sv);
        return;
    }
    call.reply();
}

void Manager::handle_pointer(Portal::MethodCall& call)
{
    if (!authorize(call)) {
        call.reply_error("org.freedesktop.DBus.Error.AccessDenied"sv,
            "only the owner of org.gnome.Orca.KeyboardMonitor may use the accessibility manager"sv);
        return;
    }
    if (call.member() != "QueryPointer") {
        call.reply_error("org.freedesktop.DBus.Error.UnknownMethod"sv, "unknown PointerLocator method"sv);
        return;
    }
    auto* client = client_for(call.sender());
    client->pointer_watched = true;

    double const lx = server->cursor->x;
    double const ly = server->cursor->y;
    double x = lx;
    double y = ly;
    pid_t pid = -1;

    wlr_surface* surface = nullptr;
    if (auto* toplevel = toplevel_at(*server, lx, ly, &surface, &x, &y)) {
        if (toplevel->xdg_toplevel && toplevel->xdg_toplevel->base && toplevel->xdg_toplevel->base->surface) {
            if (auto* wayland_client = wl_resource_get_client(toplevel->xdg_toplevel->base->surface->resource)) {
                uid_t uid = 0;
                gid_t gid = 0;
                wl_client_get_credentials(wayland_client, &pid, &uid, &gid);
            }
        }
    }

    Portal::Dictionary data;
    if (pid > 0)
        data.append({ "pid"sv, Portal::Value::make_variant(Portal::Value::make_int32(pid)) });
    call.reply({ Portal::Value::make_dict(move(data), "sv"sv),
        Portal::Value::make_double(x),
        Portal::Value::make_double(y) });
}

void Manager::emit_key(Client& client, A11y::KeyEvent const& key)
{
    Vector<Portal::Value> arguments {
        Portal::Value::make_bool(!key.pressed),
        Portal::Value::make_uint32(key.state),
        Portal::Value::make_uint32(key.keysym),
        Portal::Value::make_uint32(key.unichar),
        Portal::Value::make_uint16(key.keycode),
    };
    emit_signal_to(service->connection(), client.name, keyboard_interface, "KeyEvent", arguments);
}

void Manager::emit_pointer(Client& client)
{
    emit_signal_to(service->connection(), client.name, pointer_interface, "PointerPositionChanged", {});
}

char const* keyboard_xml =
    "<interface name=\"org.freedesktop.a11y.KeyboardMonitor\">"
    " <method name=\"GrabKeyboard\"/>"
    " <method name=\"UngrabKeyboard\"/>"
    " <method name=\"WatchKeyboard\"/>"
    " <method name=\"UnwatchKeyboard\"/>"
    " <method name=\"SetKeyGrabs\">"
    "  <arg name=\"modifiers\" type=\"au\" direction=\"in\"/>"
    "  <arg name=\"keystrokes\" type=\"a(uu)\" direction=\"in\"/>"
    " </method>"
    " <signal name=\"KeyEvent\">"
    "  <arg name=\"released\" type=\"b\"/>"
    "  <arg name=\"state\" type=\"u\"/>"
    "  <arg name=\"keysym\" type=\"u\"/>"
    "  <arg name=\"unichar\" type=\"u\"/>"
    "  <arg name=\"keycode\" type=\"q\"/>"
    " </signal>"
    "</interface>";

char const* pointer_xml =
    "<interface name=\"org.freedesktop.a11y.PointerLocator\">"
    " <method name=\"QueryPointer\">"
    "  <arg name=\"app_data\" type=\"a{sv}\" direction=\"out\"/>"
    "  <arg name=\"rel_x\" type=\"d\" direction=\"out\"/>"
    "  <arg name=\"rel_y\" type=\"d\" direction=\"out\"/>"
    " </method>"
    " <signal name=\"PointerPositionChanged\"/>"
    "</interface>";

}

namespace A11y {

void initialize(Server& server)
{
    if (s_manager)
        return;

    auto service = Portal::Service::create("org.freedesktop.a11y.Manager"sv, manager_path);
    if (service.is_error()) {
        dbgln("WindowServer: accessibility manager: could not own org.freedesktop.a11y.Manager");
        return;
    }

    auto manager = make<Manager>();
    manager->server = &server;
    manager->service = service.release_value();
    auto* manager_ptr = manager.ptr();

    manager->service->register_interface("org.freedesktop.a11y.KeyboardMonitor"sv,
        [manager_ptr](Portal::MethodCall& call) { manager_ptr->handle_keyboard(call); },
        {}, {}, StringView { keyboard_xml, strlen(keyboard_xml) });
    manager->service->register_interface("org.freedesktop.a11y.PointerLocator"sv,
        [manager_ptr](Portal::MethodCall& call) { manager_ptr->handle_pointer(call); },
        {}, {}, StringView { pointer_xml, strlen(pointer_xml) });

    // Drop a client's state when it leaves the bus.
    DBusError error;
    dbus_error_init(&error);
    dbus_bus_add_match(manager->service->connection(),
        "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged'", &error);
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);
    dbus_connection_add_filter(manager->service->connection(), on_name_owner_changed, manager_ptr, nullptr);

    s_manager = manager.leak_ptr();
    dbgln("WindowServer: accessibility manager on the session bus (org.freedesktop.a11y.Manager)");
}

void finish()
{
    delete s_manager;
    s_manager = nullptr;
}

Disposition handle_key(KeyEvent const& key, bool session_locked)
{
    if (!s_manager || session_locked)
        return Disposition::Pass;

    bool const vt_switch = is_vt_switch(key.keysym);
    Vector<Client*> grabbed;
    Vector<Client*> watched;

    for (auto& client : s_manager->clients) {
        bool should_grab = false;
        if (!vt_switch) {
            if (client->grab_keyboard)
                should_grab = true;
            if (!should_grab && !client->held_modifiers.is_empty())
                should_grab = true;
            if (!should_grab && client->modifiers.contains_slow(key.keysym))
                should_grab = true;
            if (!should_grab) {
                u32 const mask = key.state & ~(lock_mask | numlock_mask);
                for (auto const& stroke : client->strokes) {
                    if (stroke.keysym == key.keysym && (stroke.mask & ~(lock_mask | numlock_mask)) == mask) {
                        should_grab = true;
                        break;
                    }
                }
            }
        }
        if (should_grab)
            grabbed.append(client.ptr());
        if (client->watch)
            watched.append(client.ptr());

        if (client->modifiers.contains_slow(key.keysym)) {
            if (key.pressed) {
                if (!client->held_modifiers.contains_slow(key.keysym))
                    client->held_modifiers.append(key.keysym);
            } else {
                client->held_modifiers.remove_first_matching([&](u32 keysym) { return keysym == key.keysym; });
            }
        }
    }

    for (auto* client : grabbed)
        s_manager->emit_key(*client, key);
    // Every key reported to a client is also reported to the watchers. A client
    // that both grabs and watches still gets one event.
    for (auto* client : watched) {
        if (!grabbed.contains_slow(client))
            s_manager->emit_key(*client, key);
    }

    if (!grabbed.is_empty())
        return Disposition::Grab;
    if (!watched.is_empty())
        return Disposition::Watch;
    return Disposition::Pass;
}

void pointer_moved()
{
    if (!s_manager)
        return;
    for (auto& client : s_manager->clients) {
        if (client->pointer_watched)
            s_manager->emit_pointer(*client);
    }
}

}
