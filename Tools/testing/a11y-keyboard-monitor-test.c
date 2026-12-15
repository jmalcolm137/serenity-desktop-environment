/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// A fake screen reader for the compositor's org.freedesktop.a11y.Manager.
//
// It owns org.gnome.Orca.KeyboardMonitor (unless --denied), calls the
// KeyboardMonitor/PointerLocator methods and prints the events it receives:
//
//   READY
//   REPLY WatchKeyboard
//   KEY released=0 state=0 keysym=97 unichar=97 keycode=38
//   POINTER x=12.5 y=7.0 pid=1234
//   ERROR org.freedesktop.DBus.Error.AccessDenied
//
// The test driver starts it, injects keys with virtual-input-test, and checks
// both what the screen reader saw and what the focused app received.

#ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#endif

#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MANAGER_NAME "org.freedesktop.a11y.Manager"
#define MANAGER_PATH "/org/freedesktop/a11y/Manager"
#define KEYBOARD_IFACE "org.freedesktop.a11y.KeyboardMonitor"
#define POINTER_IFACE "org.freedesktop.a11y.PointerLocator"
#define ORCA_NAME "org.gnome.Orca.KeyboardMonitor"

static DBusConnection* connection;

static void print_error(DBusError* error, char const* what)
{
    printf("ERROR %s%s%s\n", what ? what : "", what ? " " : "",
        error && dbus_error_is_set(error) ? error->name : "unknown");
    fflush(stdout);
}

static DBusHandlerResult filter(DBusConnection* conn, DBusMessage* message, void* data)
{
    (void)conn;
    (void)data;
    if (dbus_message_is_signal(message, KEYBOARD_IFACE, "KeyEvent")) {
        dbus_bool_t released = 0;
        dbus_uint32_t state = 0;
        dbus_uint32_t keysym = 0;
        dbus_uint32_t unichar = 0;
        dbus_uint16_t keycode = 0;
        if (dbus_message_get_args(message, NULL,
                DBUS_TYPE_BOOLEAN, &released,
                DBUS_TYPE_UINT32, &state,
                DBUS_TYPE_UINT32, &keysym,
                DBUS_TYPE_UINT32, &unichar,
                DBUS_TYPE_UINT16, &keycode,
                DBUS_TYPE_INVALID)) {
            printf("KEY released=%d state=%u keysym=%u unichar=%u keycode=%u\n",
                released ? 1 : 0, state, keysym, unichar, keycode);
            fflush(stdout);
        }
    } else if (dbus_message_is_signal(message, POINTER_IFACE, "PointerPositionChanged")) {
        printf("POINTER_CHANGED\n");
        fflush(stdout);
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static void pump(int milliseconds)
{
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (now.tv_sec - start.tv_sec) * 1000L + (now.tv_nsec - start.tv_nsec) / 1000000L;
        if (elapsed >= milliseconds)
            break;
        int remaining = (int)(milliseconds - elapsed);
        dbus_connection_read_write_dispatch(connection, remaining > 20 ? 20 : remaining);
    }
}

static int send_and_wait(DBusMessage* message, DBusMessage** reply_out, char const* label)
{
    DBusError error;
    dbus_error_init(&error);
    *reply_out = dbus_connection_send_with_reply_and_block(connection, message, 3000, &error);
    dbus_message_unref(message);
    if (!*reply_out) {
        print_error(&error, label);
        if (dbus_error_is_set(&error))
            dbus_error_free(&error);
        return 1;
    }
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);
    printf("REPLY %s\n", label);
    fflush(stdout);
    return 0;
}

static int call_simple(char const* interface, char const* method)
{
    DBusMessage* message = dbus_message_new_method_call(MANAGER_NAME, MANAGER_PATH, interface, method);
    if (!message) {
        printf("ERROR no_memory\n");
        return 1;
    }
    DBusMessage* reply = NULL;
    int result = send_and_wait(message, &reply, method);
    if (reply)
        dbus_message_unref(reply);
    return result;
}

static int call_set_key_grabs(int argc, char** argv)
{
    DBusMessage* message = dbus_message_new_method_call(MANAGER_NAME, MANAGER_PATH, KEYBOARD_IFACE, "SetKeyGrabs");
    if (!message)
        return 1;
    DBusMessageIter iterator;
    DBusMessageIter array;
    dbus_message_iter_init_append(message, &iterator);

    /* modifiers: empty au */
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_ARRAY, "u", &array);
    dbus_message_iter_close_container(&iterator, &array);

    /* keystrokes: a(uu), each with modifier mask 0 */
    dbus_message_iter_open_container(&iterator, DBUS_TYPE_ARRAY, "(uu)", &array);
    for (int i = 0; i < argc; ++i) {
        dbus_uint32_t keysym = (dbus_uint32_t)strtoul(argv[i], NULL, 0);
        dbus_uint32_t mask = 0;
        DBusMessageIter entry;
        dbus_message_iter_open_container(&array, DBUS_TYPE_STRUCT, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_UINT32, &keysym);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_UINT32, &mask);
        dbus_message_iter_close_container(&array, &entry);
    }
    dbus_message_iter_close_container(&iterator, &array);

    DBusMessage* reply = NULL;
    int result = send_and_wait(message, &reply, "SetKeyGrabs");
    if (reply)
        dbus_message_unref(reply);
    return result;
}

static int call_query_pointer(void)
{
    DBusMessage* message = dbus_message_new_method_call(MANAGER_NAME, MANAGER_PATH, POINTER_IFACE, "QueryPointer");
    if (!message)
        return 1;
    DBusMessage* reply = NULL;
    if (send_and_wait(message, &reply, "QueryPointer") != 0)
        return 1;

    DBusMessageIter iterator;
    if (!dbus_message_iter_init(reply, &iterator)) {
        printf("POINTER unknown\n");
        dbus_message_unref(reply);
        return 1;
    }

    int pid = -1;
    if (dbus_message_iter_get_arg_type(&iterator) == DBUS_TYPE_ARRAY) {
        DBusMessageIter dictionary;
        dbus_message_iter_recurse(&iterator, &dictionary);
        while (dbus_message_iter_get_arg_type(&dictionary) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter entry;
            dbus_message_iter_recurse(&dictionary, &entry);
            char const* key = NULL;
            dbus_message_iter_get_basic(&entry, &key);
            dbus_message_iter_next(&entry);
            if (key && strcmp(key, "pid") == 0 && dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
                DBusMessageIter variant;
                dbus_message_iter_recurse(&entry, &variant);
                if (dbus_message_iter_get_arg_type(&variant) == DBUS_TYPE_INT32)
                    dbus_message_iter_get_basic(&variant, &pid);
            }
            dbus_message_iter_next(&dictionary);
        }
    }

    double x = 0;
    double y = 0;
    if (dbus_message_iter_next(&iterator) && dbus_message_iter_get_arg_type(&iterator) == DBUS_TYPE_DOUBLE)
        dbus_message_iter_get_basic(&iterator, &x);
    if (dbus_message_iter_next(&iterator) && dbus_message_iter_get_arg_type(&iterator) == DBUS_TYPE_DOUBLE)
        dbus_message_iter_get_basic(&iterator, &y);
    printf("POINTER x=%.2f y=%.2f pid=%d\n", x, y, pid);
    fflush(stdout);
    dbus_message_unref(reply);
    return 0;
}

int main(int argc, char** argv)
{
    int own_name = 1;
    int watch = 0;
    int grab_all = 0;
    int grabs = 0;
    int pointer = 0;
    int deny = 0;
    int duration_ms = 0;
    int keysym_start = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--denied") == 0) {
            deny = 1;
            own_name = 0;
        } else if (strcmp(argv[i], "--watch") == 0 && i + 1 < argc) {
            watch = 1;
            duration_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--grab-all") == 0 && i + 1 < argc) {
            grab_all = 1;
            duration_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--grab") == 0 && i + 2 < argc) {
            grabs = 1;
            duration_ms = atoi(argv[++i]);
            keysym_start = i + 1;
            break;
        } else if (strcmp(argv[i], "--pointer") == 0) {
            pointer = 1;
        } else {
            fprintf(stderr, "a11y-keyboard-monitor-test: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }

    DBusError error;
    dbus_error_init(&error);
    connection = dbus_bus_get(DBUS_BUS_SESSION, &error);
    if (!connection) {
        print_error(&error, "connect");
        dbus_error_free(&error);
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(connection, FALSE);

    if (own_name) {
        int result = dbus_bus_request_name(connection, ORCA_NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
        if (dbus_error_is_set(&error) || result != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
            print_error(&error, "request_name");
            if (dbus_error_is_set(&error))
                dbus_error_free(&error);
            dbus_connection_unref(connection);
            return 1;
        }
    }

    dbus_bus_add_match(connection, "type='signal',sender='" MANAGER_NAME "'", &error);
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);
    dbus_connection_add_filter(connection, filter, NULL, NULL);

    printf("READY\n");
    fflush(stdout);

    int status = 0;
    if (deny) {
        status = call_simple(KEYBOARD_IFACE, "WatchKeyboard");
    } else if (pointer) {
        status = call_query_pointer();
    } else if (watch) {
        status = call_simple(KEYBOARD_IFACE, "WatchKeyboard");
        if (status == 0)
            pump(duration_ms);
    } else if (grab_all) {
        status = call_simple(KEYBOARD_IFACE, "GrabKeyboard");
        if (status == 0)
            pump(duration_ms);
        if (status == 0)
            call_simple(KEYBOARD_IFACE, "UngrabKeyboard");
    } else if (grabs) {
        int count = argc - keysym_start;
        status = call_set_key_grabs(count, argv + keysym_start);
        if (status == 0)
            pump(duration_ms);
    }

    dbus_connection_flush(connection);
    dbus_connection_unref(connection);
    return status;
}
