/*
 * Copyright (c) 2026, the Serenity Desktop Environment developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "Compositor.h"
#include "CursorHighlight.h"
#include "Idle.h"
#include "InputCapture.h"
#include "InputDevices.h"
#include "InputMethod.h"
#include "Keyboard.h"
#include "Pointer.h"
#include "Resources.h"
#include "SessionLock.h"
#include "WindowManager.h"
#include "WindowMenu.h"
#include "WindowSwitcher.h"
#include "accessibility/A11yManager.h"

#include <AK/StdLibExtras.h>
#include <LibAudio/ConnectionToManagerServer.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibHardware/Brightness.h>
#include <LibXDG/BaseDirs.h>

#include <ctime>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "unchecked/Wlroots.h"

// --- keyboard -------------------------------------------------------------

void keyboard_modifiers(wl_listener* listener, void*)
{
    Keyboard* keyboard = nullptr;
    keyboard = wl_container_of(listener, keyboard, modifiers);
    // R5 IME: while an input method holds the keyboard grab, modifiers go to it
    // instead of the focused client.
    if (InputMethod::handle_modifiers(*keyboard->server, keyboard->keyboard))
        return;
    wlr_seat_set_keyboard(keyboard->server->seat, keyboard->keyboard);
    wlr_seat_keyboard_notify_modifiers(keyboard->server->seat, &keyboard->keyboard->modifiers);
}

// Map wlroots modifier bits to Config's neutral modifier mask.
static u32 config_modifiers(uint32_t wlr_modifiers)
{
    u32 modifiers = 0;
    if (wlr_modifiers & WLR_MODIFIER_CTRL)
        modifiers |= Config::ModCtrl;
    if (wlr_modifiers & WLR_MODIFIER_ALT)
        modifiers |= Config::ModAlt;
    if (wlr_modifiers & WLR_MODIFIER_SHIFT)
        modifiers |= Config::ModShift;
    if (wlr_modifiers & WLR_MODIFIER_LOGO)
        modifiers |= Config::ModSuper;
    return modifiers;
}

// Run a configured keybinding action (R4.4).
static bool perform_key_action(Server& server, Config::Action action)
{
    if (action == Config::Action::Lock) {
        spawn_lock_client();
        return true;
    }
    return WindowManager::perform_action(server, action);
}

// Report a GlobalShortcuts activation to the portal backend over the session FIFO
// it watches (R5).
static void report_global_shortcut(StringView session, StringView id)
{
    auto path = ByteString::formatted("{}/sde-global-shortcuts.fifo", XDG::runtime_dir());
    int fd = ::open(path.characters(), O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return;
    auto message = ByteString::formatted("{}\t{}\n", session, id);
    (void)::write(fd, message.characters(), message.length());
    ::close(fd);
    dbgln("WindowServer: global shortcut activated ('{}' {})", id, session);
}

static Hardware::BrightnessController& brightness_controller()
{
    static auto* controller = [] {
        auto const* override_root = getenv("SDE_BACKLIGHT_ROOT");
        if (override_root && *override_root)
            return new Hardware::BrightnessController(StringView { override_root, strlen(override_root) });
        return new Hardware::BrightnessController("/sys/class/backlight"sv);
    }();
    return *controller;
}

// Laptop brightness keys (KEY_BRIGHTNESSDOWN/KEY_BRIGHTNESSUP, which xkb maps to
// XF86MonBrightnessDown/Up). These are hardware controls rather than ordinary
// shortcuts, so they are handled even when a fullscreen client inhibits
// compositor keybindings. The step matches the Battery applet's slider.
static bool handle_brightness_key(xkb_keysym_t sym)
{
    constexpr int brightness_step_percentage = 5;
    if (sym != XKB_KEY_XF86MonBrightnessDown && sym != XKB_KEY_XF86MonBrightnessUp)
        return false;

    auto& brightness = brightness_controller();
    int const delta = sym == XKB_KEY_XF86MonBrightnessUp ? brightness_step_percentage : -brightness_step_percentage;
    if (brightness.adjust_percentage(delta)) {
        dbgln("WindowServer: brightness {}% ({})", brightness.percentage(),
            brightness.device_name().is_empty() ? "no backlight"sv : StringView { brightness.device_name() });
    } else if (!brightness.has_backlight()) {
        static bool s_reported_missing = false;
        if (!s_reported_missing) {
            s_reported_missing = true;
            dbgln("WindowServer: brightness key pressed but no backlight device was found");
        }
    }
    return true;
}

// The Audio applet's manager protocol client, used lazily by the volume keys.
// Connecting to the running AudioServer service avoids a second PipeWire client
// (and its thread) in the compositor, and AudioServer's existing broadcast makes
// the applet update at once.
class VolumeKeyController {
public:
    void adjust_volume(int delta_percentage)
    {
        auto* client = ensure_connection();
        if (!client)
            return;
        double const current_volume = client->get_main_mix_volume();
        int const current_percent = clamp(static_cast<int>(current_volume * 100.0 + 0.5), 0, 100);
        int const target_percent = clamp(current_percent + delta_percentage, 0, 100);
        if (target_percent == current_percent)
            return;
        if (auto result = client->try_set_main_mix_volume(target_percent / 100.0); result.is_error()) {
            connection_failed();
            return;
        }
        dbgln("WindowServer: volume {}%", target_percent);
    }

    void toggle_mute()
    {
        auto* client = ensure_connection();
        if (!client)
            return;
        bool const target_muted = !client->is_main_mix_muted();
        if (auto result = client->try_set_main_mix_muted(target_muted); result.is_error()) {
            connection_failed();
            return;
        }
        dbgln("WindowServer: volume {}", target_muted ? "muted" : "unmuted");
    }

private:
    Audio::ConnectionToManagerServer* ensure_connection()
    {
        if (m_client && m_client->is_open())
            return m_client.ptr();
        m_client = nullptr;
        auto created = Audio::ConnectionToManagerServer::try_create();
        if (created.is_error()) {
            if (!m_logged_failure) {
                m_logged_failure = true;
                dbgln("WindowServer: volume key pressed but AudioServer is not reachable ({})", created.error());
            }
            return nullptr;
        }
        m_client = created.release_value();
        m_logged_failure = false;
        return m_client.ptr();
    }

    void connection_failed()
    {
        m_client = nullptr;
        if (!m_logged_failure) {
            m_logged_failure = true;
            dbgln("WindowServer: volume key lost its connection to AudioServer");
        }
    }

    RefPtr<Audio::ConnectionToManagerServer> m_client;
    bool m_logged_failure { false };
};

static VolumeKeyController& volume_key_controller()
{
    static auto* controller = new VolumeKeyController;
    return *controller;
}

static bool handle_volume_key(xkb_keysym_t sym)
{
    constexpr int volume_step_percentage = 5;
    switch (sym) {
    case XKB_KEY_XF86AudioRaiseVolume:
        volume_key_controller().adjust_volume(volume_step_percentage);
        return true;
    case XKB_KEY_XF86AudioLowerVolume:
        volume_key_controller().adjust_volume(-volume_step_percentage);
        return true;
    case XKB_KEY_XF86AudioMute:
        volume_key_controller().toggle_mute();
        return true;
    default:
        return false;
    }
}

static bool handle_keybinding(Server& server, xkb_keysym_t sym, uint32_t modifiers)
{
    // Alt+Escape quits the compositor (development convenience).
    if (modifiers & WLR_MODIFIER_ALT) {
        switch (sym) {
        case XKB_KEY_Escape:
            // The compositor runs Core's event loop, not wl_display_run(), so
            // wl_display_terminate() would not stop it.
            Core::EventLoop::current().quit(0);
            return true;
        default:
            break;
        }
    }
    // SerenityOS: Super+H toggles the cursor highlight. (Without Shift the
    // keysym is the lowercase 'h', as with Super+D above.)
    if (config_modifiers(modifiers) == Config::ModSuper && (sym == XKB_KEY_H || sym == XKB_KEY_h)) {
        // A Super+H is not a Super tap, so do not open the Taskbar menu.
        WindowManager::clear_super_tap();
        toggle_cursor_highlight(server);
        return true;
    }
    // SerenityOS: Ctrl+Super+Shift+I reloads the icon bitmaps after a scale change.
    if (config_modifiers(modifiers) == (Config::ModCtrl | Config::ModSuper | Config::ModShift) && (sym == XKB_KEY_I || sym == XKB_KEY_i)) {
        reload_icon_bitmaps_after_scale_change(server);
        return true;
    }
    return false;
}

u32 monotonic_time_msec()
{
    timespec now { };
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<u32>(static_cast<u64>(now.tv_sec) * 1000 + static_cast<u64>(now.tv_nsec) / 1000000);
}

// A client (a game, a VM viewer) can inhibit the compositor's keybindings for its
// focused surface (zwp_keyboard_shortcuts_inhibit_v1). While active, keys are
// forwarded to the client without triggering compositor actions.
static bool keyboard_shortcuts_inhibited(Server& server, wlr_surface* surface)
{
    if (!server.input.keyboard_shortcuts_inhibit || !surface)
        return false;
    wlr_keyboard_shortcuts_inhibitor_v1* inhibitor = nullptr;
    wl_list_for_each(inhibitor, &server.input.keyboard_shortcuts_inhibit->inhibitors, link) {
        if (inhibitor->active && inhibitor->surface == surface)
            return true;
    }
    return false;
}

// R5 accessibility (docs/29-accessibility.md): the modifier a keysym is, for sticky
// keys. 0 for anything that is not a modifier.
static uint32_t sticky_modifier_for_keysym(xkb_keysym_t keysym)
{
    switch (keysym) {
    case XKB_KEY_Shift_L:
    case XKB_KEY_Shift_R:
        return WLR_MODIFIER_SHIFT;
    case XKB_KEY_Control_L:
    case XKB_KEY_Control_R:
        return WLR_MODIFIER_CTRL;
    case XKB_KEY_Alt_L:
    case XKB_KEY_Alt_R:
        return WLR_MODIFIER_ALT;
    case XKB_KEY_Super_L:
    case XKB_KEY_Super_R:
    case XKB_KEY_Meta_L:
    case XKB_KEY_Meta_R:
        return WLR_MODIFIER_LOGO;
    default:
        return 0;
    }
}

struct LockKeyEvent {
    uint32_t serial;
    uint32_t time;
    uint32_t key;
    uint32_t state;
};

struct PendingLockKey {
    uint32_t time;
    uint32_t key;
    uint32_t state;
};

// A locked client can be "ready" before it has exported its wl_keyboard
// resource: the capability event and the client's get_keyboard request race the
// first key burst. Keep those events rather than dropping them.
static Vector<PendingLockKey> s_pending_lock_keys;
static size_t s_lock_key_resources_sent { 0 };

static enum wl_iterator_result send_lock_key_to_resource(wl_resource* resource, void* data)
{
    if (wl_resource_get_interface(resource) != &wl_keyboard_interface)
        return WL_ITERATOR_CONTINUE;
    auto& event = *static_cast<LockKeyEvent*>(data);
    wl_keyboard_send_key(resource, event.serial, event.time, event.key, event.state);
    ++s_lock_key_resources_sent;
    return WL_ITERATOR_CONTINUE;
}

static bool send_lock_key_now(wl_client* client, uint32_t time, uint32_t key, uint32_t state)
{
    LockKeyEvent event {
        .serial = wl_display_next_serial(wl_client_get_display(client)),
        .time = time,
        .key = key,
        .state = state,
    };
    s_lock_key_resources_sent = 0;
    wl_client_for_each_resource(client, send_lock_key_to_resource, &event);
    return s_lock_key_resources_sent > 0;
}

static void send_lock_key(wl_client* client, uint32_t time, uint32_t key, uint32_t state)
{
    if (!send_lock_key_now(client, time, key, state)) {
        s_pending_lock_keys.append({ time, key, state });
        return;
    }
    // The keyboard resource exists now; replay anything that arrived before it.
    for (auto const& pending : s_pending_lock_keys)
        (void)send_lock_key_now(client, pending.time, pending.key, pending.state);
    s_pending_lock_keys.clear();
}

void clear_pending_lock_keys()
{
    s_pending_lock_keys.clear();
}

// Deliver a key to the locker while locked. The lock surface's client is
// authoritative: wlr_seat's focused seat-client can be the pre-capabilities
// object and have no wl_keyboard resource after the locker connected. The
// direct path also covers the compositor's own deliveries.
static void send_key_to_focus(Server& server, uint32_t time, uint32_t key, uint32_t state)
{
    if (session_locked(server)) {
        if (auto* lock = lock_surface_at_cursor(server))
            send_lock_key(wl_resource_get_client(lock->lock_surface->surface->resource), time, key, state);
        return;
    }
    wlr_seat_keyboard_notify_key(server.seat, time, key, state);
}

void keyboard_key(wl_listener* listener, void* data)
{
    Keyboard* keyboard = nullptr;
    keyboard = wl_container_of(listener, keyboard, key);
    auto& server = *keyboard->server;
    auto* event = static_cast<wlr_keyboard_key_event*>(data);

    notify_activity(server);
    uint32_t keycode = event->keycode + 8;

    // R5 accessibility: a latched modifier is used up by one key press, and that
    // press has already been delivered with it, so drop the latch before this event
    // recomputes the masks below.
    if (keyboard->sticky_consumed) {
        keyboard->sticky_consumed = false;
        keyboard->sticky_mask = 0;
    }

    // Update the keyboard's xkb state ourselves (we handle keys before the seat
    // does), so the modifier mask is correct for keybindings and for the client's
    // wl_keyboard.modifiers.
    enum xkb_key_direction direction = event->state == WL_KEYBOARD_KEY_STATE_PRESSED ? XKB_KEY_DOWN : XKB_KEY_UP;
    auto* xkb_state = keyboard->keyboard->xkb_state;
    xkb_state_update_key(xkb_state, keycode, direction);
    keyboard->keyboard->modifiers.depressed = xkb_state_serialize_mods(xkb_state, XKB_STATE_MODS_DEPRESSED);
    keyboard->keyboard->modifiers.latched = xkb_state_serialize_mods(xkb_state, XKB_STATE_MODS_LATCHED);
    keyboard->keyboard->modifiers.locked = xkb_state_serialize_mods(xkb_state, XKB_STATE_MODS_LOCKED);
    keyboard->keyboard->modifiers.group = xkb_state_serialize_layout(xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);

    // R5 accessibility: sticky keys (docs/29-accessibility.md). Wayland clients
    // translate keycodes themselves, so a latched modifier only has to be in the
    // modifier mask they are told about -- the notification just below carries it,
    // and a client that sees it applies it to the following key. Settling it here
    // means keybindings, InputCapture and the input method see it too.
    if (Config::accessibility().sticky_keys) {
        bool const pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
        uint32_t const tapped_bit = sticky_modifier_for_keysym(xkb_state_key_get_one_sym(xkb_state, keycode));
        if (tapped_bit != 0) {
            if (pressed) {
                keyboard->sticky_pending = true;
                keyboard->sticky_pending_bit = tapped_bit;
            } else if (keyboard->sticky_pending && keyboard->sticky_pending_bit == tapped_bit) {
                // Tapping the same modifier again cancels, so a latch made by
                // accident is not a trap.
                keyboard->sticky_mask ^= tapped_bit;
                keyboard->sticky_pending = false;
                keyboard->sticky_pending_bit = 0;
                dbgln("WindowServer: sticky keys {} (mask {:#x})", keyboard->sticky_mask != 0 ? "latched" : "cleared", keyboard->sticky_mask);
            }
        } else {
            keyboard->sticky_pending = false;
            keyboard->sticky_pending_bit = 0;
            if (pressed && keyboard->sticky_mask != 0) {
                keyboard->keyboard->modifiers.depressed |= keyboard->sticky_mask;
                keyboard->sticky_consumed = true;
                dbgln("WindowServer: sticky keys applied (mask {:#x})", keyboard->sticky_mask);
            }
        }
    }

    // R5 accessibility: the at-spi2-core a11y manager sees the key after the
    // compositor's accessibility features (sticky keys above) and before its own
    // shortcuts and the focused app. A grabbed key is reported to the screen
    // reader and goes no further; a watched one is reported and still handled.
    {
        A11y::KeyEvent a11y_event {
            .pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED,
            .state = xkb_state_serialize_mods(xkb_state, XKB_STATE_MODS_EFFECTIVE),
            .keysym = static_cast<u32>(xkb_state_key_get_one_sym(xkb_state, keycode)),
            .unichar = xkb_state_key_get_utf32(xkb_state, keycode),
            .keycode = static_cast<u16>(keycode),
        };
        if (A11y::handle_key(a11y_event, session_locked(server)) == A11y::Disposition::Grab)
            return;
    }

    if (!InputMethod::handle_modifiers(server, keyboard->keyboard))
        wlr_seat_keyboard_notify_modifiers(server.seat, &keyboard->keyboard->modifiers);

    // R5: InputCapture — while keyboard capture is active, keys go to the EIS client.
    if (InputCapture::handle_keyboard_key(server, event->keycode, event->state == WL_KEYBOARD_KEY_STATE_PRESSED,
            keyboard->keyboard->modifiers.depressed, keyboard->keyboard->modifiers.latched,
            keyboard->keyboard->modifiers.locked, keyboard->keyboard->modifiers.group))
        return;

    // While the session is locked, keys go to the lock surface, not the shell.
    if (session_locked(server)) {
        if (auto* lock = lock_surface_at_cursor(server)) {
            if (keyboard->lock_focus_pending) {
                keyboard->lock_focus_pending = false;
                wlr_seat_keyboard_clear_focus(server.seat);
            }
            wlr_seat_set_keyboard(server.seat, keyboard->keyboard);
            wlr_seat_keyboard_notify_enter(server.seat, lock->lock_surface->surface, keyboard->keyboard->keycodes, keyboard->keyboard->num_keycodes, &keyboard->keyboard->modifiers);
            send_lock_key(wl_resource_get_client(lock->lock_surface->surface->resource), event->time_msec, event->keycode, event->state);
        }
        return;
    }

    xkb_keysym_t const* syms = nullptr;
    int syms_count = xkb_state_key_get_syms(xkb_state, keycode, &syms);

    bool handled = false;
    uint32_t modifiers = wlr_keyboard_get_modifiers(keyboard->keyboard);
    if (server.window_menu.open) {
        // The open window menu grabs the keyboard.
        if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            for (int i = 0; i < syms_count; ++i)
                window_menu_handle_key(server, syms[i]);
        }
        return;
    }
    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        for (int i = 0; i < syms_count; ++i) {
            handled |= handle_brightness_key(syms[i]);
            handled |= handle_volume_key(syms[i]);
        }
    }
    bool inhibited = keyboard_shortcuts_inhibited(server, server.seat->keyboard_state.focused_surface);
    if (!inhibited && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        // R4.4: configured keybindings (defaults match the historical bindings).
        u32 const config_mods = config_modifiers(modifiers);
        // SerenityOS: Alt+Shift switches the keyboard layout (KeymapSwitcher).
        if (config_mods == (Config::ModAlt | Config::ModShift)) {
            for (int i = 0; i < syms_count; ++i) {
                if (syms[i] == XKB_KEY_Shift_L || syms[i] == XKB_KEY_Shift_R || syms[i] == XKB_KEY_Alt_L || syms[i] == XKB_KEY_Alt_R) {
                    handled |= cycle_keyboard_layout(server);
                    break;
                }
            }
        }
        for (int i = 0; i < syms_count; ++i) {
            if (auto action = Config::action_for(syms[i], config_mods); action.has_value())
                handled |= perform_key_action(server, action.value());
        }
        // R5: app global shortcuts (GlobalShortcuts portal).
        for (int i = 0; i < syms_count; ++i) {
            for (auto const& shortcut : Config::global_shortcuts()) {
                if (shortcut.keysym == syms[i] && shortcut.modifiers == config_mods) {
                    report_global_shortcut(shortcut.session, shortcut.id);
                    handled = true;
                    break;
                }
            }
        }
    }
    if (!inhibited) {
        // The window switcher (Alt+Tab / Super+Tab) grabs the keyboard while open.
        bool switcher_handled = false;
        for (int i = 0; i < syms_count; ++i)
            switcher_handled |= WindowSwitcher::handle_key(server, syms[i], modifiers, event->state == WL_KEYBOARD_KEY_STATE_PRESSED);
        // SerenityOS: while the window switcher is open, fragile (popup/menu)
        // windows are closed.
        if (WindowSwitcher::is_visible())
            dismiss_fragile_windows(server, "window switcher"sv);
        if (switcher_handled) {
            // A Super+Tab/Super+Shift+Tab shortcut is not a Super tap.
            WindowManager::clear_super_tap();
            return;
        }
        for (int i = 0; i < syms_count; ++i)
            handled |= WindowManager::handle_super_key(server, syms[i], modifiers, event->state == WL_KEYBOARD_KEY_STATE_PRESSED);
        if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            for (int i = 0; i < syms_count; ++i)
                handled |= handle_keybinding(server, syms[i], modifiers);
        }
    }

    if (!handled && InputMethod::handle_key(server, event->time_msec, event->keycode, event->state)) {
        // R5 IME: the input method's keyboard grab consumed the key.
        return;
    }

    if (!handled) {
        wlr_seat_set_keyboard(server.seat, keyboard->keyboard);
        wlr_seat_keyboard_notify_key(server.seat, event->time_msec, event->keycode, event->state);
    }
}

// Advertise the seat's current capabilities to clients. Kept in one place so a
// hotplug adds the keyboard capability and an unplug removes it again; otherwise
// the seat keeps advertising a keyboard that is no longer there.
void update_seat_capabilities(Server& server)
{
    uint32_t capabilities = WL_SEAT_CAPABILITY_POINTER;
    if (!server.input.keyboards.is_empty())
        capabilities |= WL_SEAT_CAPABILITY_KEYBOARD;
    if (!server.input.touch_devices.is_empty() || server.input.virtual_touch_count > 0)
        capabilities |= WL_SEAT_CAPABILITY_TOUCH;
    wlr_seat_set_capabilities(server.seat, capabilities);
}

void add_virtual_touch_device(Server& server)
{
    ++server.input.virtual_touch_count;
    update_seat_capabilities(server);
}

void remove_virtual_touch_device(Server& server)
{
    if (server.input.virtual_touch_count > 0)
        --server.input.virtual_touch_count;
    update_seat_capabilities(server);
}

void keyboard_destroy(wl_listener* listener, void*)
{
    Keyboard* keyboard = nullptr;
    keyboard = wl_container_of(listener, keyboard, destroy);
    auto& server = *keyboard->server;
    wl_list_remove(&keyboard->modifiers.link);
    wl_list_remove(&keyboard->key.link);
    wl_list_remove(&keyboard->destroy.link);
    remove_owned(server.input.keyboards, keyboard);
    // Drop the keyboard capability once the last keyboard is gone, so clients do
    // not keep a stale wl_keyboard (a later client would otherwise get one with
    // no keymap). Symmetric with server_new_input().
    update_seat_capabilities(server);
}
