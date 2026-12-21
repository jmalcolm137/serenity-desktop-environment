/*
 * Copyright (c) 2026, Serenity Desktop Environment contributors
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// GTK 4 toolkit-theme probe for scripts/run-toolkit-theme-test.sh. Prints the
// GtkSettings and the computed SDE/libadwaita named colours, optionally staying
// mapped for a screenshot (argv[1] == "linger").

#include <gtk/deprecated/gtkstylecontext.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>

static void print_rgba(char const* name, GdkRGBA const* color)
{
    printf("%s=#%02x%02x%02x\n", name,
        (int)(color->red * 255.0 + 0.5),
        (int)(color->green * 255.0 + 0.5),
        (int)(color->blue * 255.0 + 0.5));
}

static GMainLoop* s_loop;

static gboolean quit_loop(gpointer data)
{
    (void)data;
    g_main_loop_quit(s_loop);
    return G_SOURCE_REMOVE;
}

int main(int argc, char** argv)
{
    gboolean linger = argc > 1 && strcmp(argv[1], "linger") == 0;
    gtk_init();

    GtkWidget* window = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(window), "SDE GTK4 Theme Probe");
    gtk_window_set_default_size(GTK_WINDOW(window), 360, 220);
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top(box, 12);
    gtk_widget_set_margin_bottom(box, 12);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);
    gtk_box_append(GTK_BOX(box), gtk_label_new("SDE Theme"));
    gtk_box_append(GTK_BOX(box), gtk_button_new_with_label("Button"));
    gtk_window_set_child(GTK_WINDOW(window), box);
    gtk_window_present(GTK_WINDOW(window));

    GtkSettings* settings = gtk_settings_get_default();
    gchar* font = NULL;
    gchar* theme = NULL;
    gchar* icon = NULL;
    gchar* cursor = NULL;
    gint cursor_size = 0;
    gboolean prefer_dark = FALSE;
    g_object_get(settings,
        "gtk-font-name", &font,
        "gtk-theme-name", &theme,
        "gtk-icon-theme-name", &icon,
        "gtk-cursor-theme-name", &cursor,
        "gtk-cursor-theme-size", &cursor_size,
        "gtk-application-prefer-dark-theme", &prefer_dark,
        NULL);
    printf("theme=%s\nfont=%s\nicon=%s\ncursor=%s\ncursor_size=%d\nprefer_dark=%d\n",
        theme ? theme : "", font ? font : "", icon ? icon : "", cursor ? cursor : "",
        cursor_size, prefer_dark ? 1 : 0);

    GtkStyleContext* context = gtk_widget_get_style_context(window);
    GdkRGBA color;
    if (gtk_style_context_lookup_color(context, "window_bg_color", &color))
        print_rgba("named_bg", &color);
    if (gtk_style_context_lookup_color(context, "window_fg_color", &color))
        print_rgba("named_fg", &color);
    if (gtk_style_context_lookup_color(context, "theme_selected_bg_color", &color))
        print_rgba("named_selected_bg", &color);
    if (gtk_style_context_lookup_color(context, "theme_button_bg_color", &color))
        print_rgba("named_button_bg", &color);
    gtk_widget_get_color(window, &color);
    print_rgba("window_fg", &color);
    gtk_widget_get_color(GTK_WIDGET(gtk_widget_get_first_child(box)), &color);
    print_rgba("label_fg", &color);
    fflush(stdout);

    if (linger) {
        printf("ready=1\n");
        fflush(stdout);
    }
    s_loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add(linger ? 2500 : 100, quit_loop, NULL);
    g_main_loop_run(s_loop);
    g_main_loop_unref(s_loop);
    return 0;
}
