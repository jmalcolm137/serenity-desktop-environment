// X11 server-side titlebar regression client (scripts/run-titlebar-semantics-test.sh).
//
// Usage: x11-titlebar-test <title> <x> <y> <width> <height> <linger-ms> [--maximized]
//
// Creates a normal, compositor-decorated X11 window (no _MOTIF_WM_HINTS) and
// prints every ConfigureNotify geometry it receives. --maximized sets
// _NET_WM_STATE_MAXIMIZED_{VERT,HORZ} before mapping, so the compositor applies
// the maximized state when the window maps.
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void drain_events(Display* dpy)
{
    while (XPending(dpy) > 0) {
        XEvent event;
        XNextEvent(dpy, &event);
        if (event.type == ConfigureNotify) {
            printf("x11-titlebar-test: configure %d,%d %ux%u\n",
                event.xconfigure.x, event.xconfigure.y,
                (unsigned)event.xconfigure.width, (unsigned)event.xconfigure.height);
            fflush(stdout);
        }
    }
}

int main(int argc, char** argv)
{
    if (argc < 7) {
        fprintf(stderr,
            "usage: x11-titlebar-test <title> <x> <y> <width> <height> <linger-ms> [--maximized]\n");
        return 2;
    }

    char const* title = argv[1];
    int const x = atoi(argv[2]);
    int const y = atoi(argv[3]);
    unsigned const width = (unsigned)atoi(argv[4]);
    unsigned const height = (unsigned)atoi(argv[5]);
    int const linger_ms = atoi(argv[6]);
    bool const maximized = argc > 7 && strcmp(argv[7], "--maximized") == 0;

    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "x11-titlebar-test: cannot connect to X server\n");
        return 1;
    }

    int const screen = DefaultScreen(dpy);
    Window const root = RootWindow(dpy, screen);
    Window const window = XCreateSimpleWindow(dpy, root, x, y, width, height, 0, 0, 0);
    if (!window) {
        fprintf(stderr, "x11-titlebar-test: XCreateSimpleWindow failed\n");
        XCloseDisplay(dpy);
        return 1;
    }

    XStoreName(dpy, window, title);
    XClassHint class_hint = { "x11-titlebar-test", "X11TitlebarTest" };
    XSetClassHint(dpy, window, &class_hint);

    XSizeHints size_hints;
    memset(&size_hints, 0, sizeof(size_hints));
    size_hints.flags = USPosition | USSize;
    size_hints.x = x;
    size_hints.y = y;
    size_hints.width = (int)width;
    size_hints.height = (int)height;
    XSetWMNormalHints(dpy, window, &size_hints);

    if (maximized) {
        Atom const state = XInternAtom(dpy, "_NET_WM_STATE", False);
        Atom atoms[2];
        atoms[0] = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
        atoms[1] = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
        XChangeProperty(dpy, window, state, XA_ATOM, 32, PropModeReplace, (unsigned char*)atoms, 2);
        // Make sure Xwayland has the state before the surface maps; otherwise the
        // compositor can read the creation-time hints before this property lands.
        XSync(dpy, False);
    }

    XSelectInput(dpy, window, StructureNotifyMask);
    XMapRaised(dpy, window);
    XFlush(dpy);

    uint64_t const deadline = monotonic_ms() + (uint64_t)linger_ms;
    while (monotonic_ms() < deadline) {
        drain_events(dpy);
        struct pollfd pfd = { ConnectionNumber(dpy), POLLIN, 0 };
        poll(&pfd, 1, 50);
    }
    drain_events(dpy);

    XDestroyWindow(dpy, window);
    XCloseDisplay(dpy);
    return 0;
}
