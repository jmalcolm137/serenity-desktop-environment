/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The SDE backend for the freedesktop USB portal (docs/15). The frontend
// (xdg-desktop-portal) enumerates the connected devices with udev and opens the
// device node on the app's behalf; the *backend* is the broker that decides
// whether the request is allowed — in SerenityOS terms it is the permission
// prompt. This implements org.freedesktop.impl.portal.Usb:
//
//   AcquireDevices(handle o, parent_window s, app_id s,
//                  devices a(sa{sv}a{sv}), options a{sv}) -> (u response, a{sv})
//
// with results.devices = a(sa{sv}) — the subset of the request that was granted,
// each entry being the device id and its access options (writable).
//
// Policy ([Session]-style, environment first):
//   SDE_PORTAL_USB=ask   (default) prompt the user once, then remember the grant
//   SDE_PORTAL_USB=allow grant without asking
//   SDE_PORTAL_USB=deny  refuse (the lockdown behaviour)
// Grants are remembered in the freedesktop permission store (table "usb", id =
// device id, the app's permissions being ["read"] or ["read","write"]), so a
// device is only asked about once and the grant is visible to the standard
// tooling (`flatpak permission-show`). When no permission store is on the bus we
// fall back to the legacy flat file (usb-permissions in the state directory, one
// "<app id>\t<device id>\t<writable>" line each); a legacy grant is migrated into
// the store on first use.

#include "usb.h"

#include "host.h"
#include "introspection.h"
#include "permission-store.h"

#include <AK/StringBuilder.h>
#include <LibCore/File.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using Portal::HelperResult;

constexpr StringView usb_interface = "org.freedesktop.impl.portal.Usb"sv;
Portal::Service* s_service { nullptr };

struct RequestedDevice {
    ByteString id;
    bool writable { false };
};

ByteString usb_policy()
{
    if (auto policy = Portal::environment("SDE_PORTAL_USB"sv); policy.has_value() && !policy->is_empty())
        return policy.value();
    return ByteString { "ask" };
}

ByteString permissions_path()
{
    return Portal::state_file("usb-permissions"sv);
}

// The remembered grants, as "<app id>\t<device id>\t<writable>" lines. Fields
// use percent escapes for tab/newline/CR/percent so an id can never forge or
// split a record.
ByteString escape_field(StringView value)
{
    StringBuilder escaped;
    for (unsigned char character : value) {
        if (character == '%')
            escaped.append("%25"sv);
        else if (character == '\t')
            escaped.append("%09"sv);
        else if (character == '\n')
            escaped.append("%0A"sv);
        else if (character == '\r')
            escaped.append("%0D"sv);
        else
            escaped.append(static_cast<char>(character));
    }
    return escaped.to_byte_string();
}

ByteString unescape_field(StringView value)
{
    StringBuilder result;
    auto hex_value = [](char character) -> int {
        if (character >= '0' && character <= '9')
            return character - '0';
        if (character >= 'a' && character <= 'f')
            return character - 'a' + 10;
        if (character >= 'A' && character <= 'F')
            return character - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < value.length(); ++i) {
        if (value[i] == '%' && i + 2 < value.length()) {
            int high = hex_value(value[i + 1]);
            int low = hex_value(value[i + 2]);
            if (high >= 0 && low >= 0) {
                result.append(static_cast<char>((high << 4) | low));
                i += 2;
                continue;
            }
        }
        result.append(value[i]);
    }
    return result.to_byte_string();
}

Optional<ByteString> read_permissions()
{
    auto path = permissions_path();
    if (path.is_empty())
        return {};
    int fd = ::open(path.characters(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return {};
    struct stat status {};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_uid != getuid()) {
        ::close(fd);
        return {};
    }
    StringBuilder contents;
    char buffer[4096];
    for (;;) {
        ssize_t count = ::read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0) {
            ::close(fd);
            return {};
        }
        if (count == 0)
            break;
        contents.append(StringView { buffer, static_cast<size_t>(count) });
    }
    ::close(fd);
    return contents.to_byte_string();
}

bool write_permissions(ByteString const& contents)
{
    auto path = permissions_path();
    if (path.is_empty())
        return false;
    int fd = ::open(path.characters(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return false;
    struct stat status {};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_uid != getuid() || ::fchmod(fd, 0600) != 0) {
        ::close(fd);
        return false;
    }
    size_t offset = 0;
    while (offset < contents.length()) {
        ssize_t count = ::write(fd, contents.characters() + offset, contents.length() - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            ::close(fd);
            return false;
        }
        offset += static_cast<size_t>(count);
    }
    return ::close(fd) == 0;
}

// --- the legacy flat-file store (the fallback when no permission store exists) ---

bool legacy_remembered_grant(StringView app_id, StringView device_id, bool& writable)
{
    auto permissions = read_permissions();
    if (!permissions.has_value())
        return false;
    for (auto line : StringView { permissions.value() }.split_view('\n')) {
        auto parts = line.split_view('\t');
        if (parts.size() != 3)
            continue;
        if (unescape_field(parts[0]) == app_id && unescape_field(parts[1]) == device_id) {
            writable = parts[2] == "1"sv;
            return true;
        }
    }
    return false;
}

void legacy_remember_grant(StringView app_id, StringView device_id, bool writable)
{
    ByteString existing = read_permissions().value_or(ByteString {});
    auto line = ByteString::formatted("{}\t{}\t{}\n", escape_field(app_id), escape_field(device_id), writable ? 1 : 0);
    if (StringView { existing }.contains(line))
        return;
    existing = ByteString::formatted("{}{}", existing, line);
    (void)write_permissions(existing);
}

// --- the permission store, with the flat file as the fallback ----------------

constexpr StringView usb_table = "usb"sv;

Vector<ByteString> grant_permissions(bool writable)
{
    Vector<ByteString> permissions;
    permissions.append("read"sv);
    if (writable)
        permissions.append("write"sv);
    return permissions;
}

bool remembered_grant(StringView app_id, StringView device_id, bool& writable)
{
    auto stored = Portal::PermissionStore::lookup(usb_table, device_id);
    if (!stored.has_value()) {
        // No permission store on the bus: the legacy flat file is the fallback.
        return legacy_remembered_grant(app_id, device_id, writable);
    }

    if (auto app = stored->get(app_id); app.has_value() && app->contains_slow("read"sv)) {
        writable = app->contains_slow("write"sv);
        return true;
    }

    // The store is authoritative but has no grant here. Migrate a legacy flat-file
    // grant into it once, so an upgrade does not silently forget it.
    bool legacy_writable = false;
    if (legacy_remembered_grant(app_id, device_id, legacy_writable)) {
        Portal::PermissionStore::set_permission(usb_table, device_id, app_id, grant_permissions(legacy_writable));
        writable = legacy_writable;
        return true;
    }
    return false;
}

void remember_grant(StringView app_id, StringView device_id, bool writable)
{
    if (Portal::PermissionStore::set_permission(usb_table, device_id, app_id, grant_permissions(writable)))
        return;
    // No permission store on the bus: remember in the legacy flat file instead.
    legacy_remember_grant(app_id, device_id, writable);
}

// The reply path, shared by the synchronous (policy) and asynchronous (dialog)
// paths. The call was taken up front because the dialog may answer later.
void reply_acquire_devices(NonnullRefPtr<Portal::DeferredReply> reply, Vector<RequestedDevice> const& requested, bool granted, StringView app_id, StringView policy)
{
    dbgln("usb: {} {} device(s) for '{}' (policy {})", granted ? "granted" : "refused", requested.size(), app_id, policy);
    Portal::Dictionary results;
    if (!granted) {
        reply->reply_response(to_underlying(Portal::Response::Cancelled), results);
        return;
    }

    // The granted subset: each device's id and its access options.
    Portal::Value::Container granted_devices;
    for (auto const& device : requested) {
        Portal::Dictionary access;
        access.append(Portal::Value::Entry { "writable", Portal::Value::make_bool(device.writable) });
        granted_devices.append(Portal::Value::make_struct({ Portal::Value::make_string(device.id), Portal::Value::make_dict(move(access)) }));
    }
    results.append(Portal::Value::Entry { "devices", Portal::Value::make_array(move(granted_devices), "(sa{sv})"sv) });
    reply->reply_response(to_underlying(Portal::Response::Success), results);
}

void handle_acquire_devices(Portal::MethodCall& call)
{
    auto app_id = call.string_argument(2);
    if (!Portal::valid_app_id(app_id)) {
        call.reply_error(Portal::ErrorName::InvalidArgs, "invalid app id"sv);
        return;
    }
    auto const* devices_argument = call.argument(3);

    Vector<RequestedDevice> requested;
    if (devices_argument && devices_argument->is(Portal::Value::Type::Array)) {
        for (auto const& entry : devices_argument->container()) {
            if (!entry.is(Portal::Value::Type::Struct))
                continue;
            auto const& fields = entry.container();
            // Each element is (id, information a{sv}, access options a{sv}).
            if (fields.size() < 3 || !fields[0].is(Portal::Value::Type::String))
                continue;
            RequestedDevice device;
            device.id = fields[0].as_string();
            device.writable = fields[2].bool_or("writable"sv);
            if (!device.id.is_empty())
                requested.append(move(device));
        }
    }

    if (requested.is_empty()) {
        // Nothing to grant: an empty request is the frontend's bug, not a denial.
        Portal::Dictionary results;
        call.reply_response(to_underlying(Portal::Response::OtherError), results);
        return;
    }

    auto policy = usb_policy();
    auto pending = call.take();

    if (policy == "allow"sv) {
        reply_acquire_devices(pending, requested, true, app_id, policy);
        return;
    }
    if (policy == "deny"sv) {
        reply_acquire_devices(pending, requested, false, app_id, policy);
        return;
    }

    struct LookupState final : public RefCounted<LookupState> {
        ByteString handle;
        ByteString app_id;
        ByteString policy;
        Vector<RequestedDevice> requested;
        bool all_remembered { true };
    };
    auto handle = call.object_path_argument(0);
    auto state = adopt_ref(*new LookupState);
    state->handle = handle;
    state->app_id = app_id;
    state->policy = policy;
    state->requested = move(requested);

    // "ask": honour a remembered grant, else prompt once for all of them. The
    // permission-store round trip (and legacy migration) runs on a worker so a
    // slow or hung store never stalls the portal event loop.
    Portal::run_blocking_async(
        [state] {
            for (auto const& device : state->requested) {
                bool remembered_writable = false;
                if (!remembered_grant(state->app_id, device.id, remembered_writable) || (device.writable && !remembered_writable))
                    state->all_remembered = false;
            }
        },
        [pending, state] {
            if (state->all_remembered) {
                reply_acquire_devices(pending, state->requested, true, state->app_id, state->policy);
                return;
            }

            auto dialog = Portal::environment("SDE_PORTAL_ACCESS_DIALOG"sv);
            if (!dialog.has_value() || dialog->is_empty()) {
                dbgln("usb: no SDE_PORTAL_ACCESS_DIALOG; refusing {} device(s) for '{}'", state->requested.size(), state->app_id);
                reply_acquire_devices(pending, state->requested, false, state->app_id, state->policy);
                return;
            }

            StringBuilder list;
            for (auto const& device : state->requested) {
                if (list.length())
                    list.append('\n');
                list.append(device.id);
            }

            auto arguments = Vector<ByteString> { dialog.value(), "-t", ByteString { "Allow USB access?" }, "-s", state->app_id, "-b", list.to_byte_string() };
            if (!s_service) {
                reply_acquire_devices(pending, state->requested, false, state->app_id, state->policy);
                return;
            }
            // The permission prompt is user-interactive: ask it without blocking
            // the backend (docs/15 §6.6), then persist the grant before replying.
            s_service->run_helper_for_handle(state->handle, move(arguments),
                [pending, state](HelperResult result) {
                    bool granted = result.succeeded() && result.output.value() == "0"sv;
                    if (!granted) {
                        reply_acquire_devices(pending, state->requested, false, state->app_id, state->policy);
                        return;
                    }
                    Portal::run_blocking_async(
                        [state] {
                            for (auto const& device : state->requested)
                                remember_grant(state->app_id, device.id, device.writable);
                        },
                        [pending, state] {
                            reply_acquire_devices(pending, state->requested, true, state->app_id, state->policy);
                        });
                });
        });
}

}

void Usb::register_interface(Portal::Service& service)
{
    s_service = &service;
    service.register_interface(
        usb_interface.to_byte_string(),
        [](Portal::MethodCall& call) {
            if (call.member() == "AcquireDevices"sv) {
                handle_acquire_devices(call);
                return;
            }
            call.reply_error(Portal::ErrorName::UnknownMethod, "unknown method"sv);
        },
        [](StringView property) -> Optional<Portal::Value> {
            if (property == "version"sv)
                return Portal::Value::make_uint32(1);
            return {};
        },
        Vector<ByteString> { "version"sv },
        Portal::interface_introspection_xml(usb_interface).value_or(StringView {}));
}
