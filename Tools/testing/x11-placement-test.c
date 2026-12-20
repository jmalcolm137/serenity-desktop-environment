// X11 placement test client for scripts/run-xwayland-test.sh.
//
// Usage: x11-placement-test <maximized|oversize|fullscreen>
//
// The maximized mode reproduces an app (e.g. Steam) restoring a window sized
// for another display with _NET_WM_STATE_MAXIMIZED_{VERT,HORZ} set: the
// compositor must configure it to the current usable workarea.
// The fullscreen mode restores a window with _NET_WM_STATE_FULLSCREEN set: it
// must fill the whole output and cover the top layer (Taskbar) while active.
// The oversize mode creates an oversized non-maximized window at a positive
// saved x/y; the compositor must keep its visible origin at the workarea origin.
// The client prints the ConfigureNotify geometry it ends up with.
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Atom intern(Display* dpy, char const* name)
{
    return XInternAtom(dpy, name, False);
}

int main(int argc, char** argv)
{
    int const maximized = argc > 1 && strcmp(argv[1], "maximized") == 0;
    int const fullscreen = argc > 1 && strcmp(argv[1], "fullscreen") == 0;
    int const fills_output = maximized || fullscreen;
    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "x11-placement-test: cannot connect to X server\n");
        return 1;
    }
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    int const requested_x = fills_output ? 0 : 250;
    int const requested_y = fills_output ? 0 : 120;
    unsigned const requested_w = fills_output ? 1920 : 1400;
    unsigned const requested_h = fills_output ? 1036 : 800;
    Window win = XCreateSimpleWindow(dpy, root, requested_x, requested_y, requested_w, requested_h, 0, 0, 0);

    // Borderless client-side decorations, like Steam's main window.
    Atom motif = intern(dpy, "_MOTIF_WM_HINTS");
    struct {
        unsigned long flags;
        unsigned long functions;
        unsigned long decorations;
        long input_mode;
        unsigned long status;
    } hints = { 2, 0, 0, 0, 0 };
    XChangeProperty(dpy, win, motif, motif, 32, PropModeReplace, (unsigned char*)&hints, 5);

    XClassHint class_hint = { "xplacement", "XPlacementTest" };
    XSetClassHint(dpy, win, &class_hint);
    XStoreName(dpy, win, maximized ? "xplacement-max" : fullscreen ? "xplacement-full" : "xplacement-oversize");

    XSizeHints size_hints;
    memset(&size_hints, 0, sizeof(size_hints));
    size_hints.flags = USPosition | USSize;
    size_hints.x = requested_x;
    size_hints.y = requested_y;
    size_hints.width = requested_w;
    size_hints.height = requested_h;
    XSetWMNormalHints(dpy, win, &size_hints);

    if (maximized || fullscreen) {
        Atom state = intern(dpy, "_NET_WM_STATE");
        Atom atoms[2];
        int atom_count = 1;
        if (fullscreen) {
            atoms[0] = intern(dpy, "_NET_WM_STATE_FULLSCREEN");
        } else {
            atoms[0] = intern(dpy, "_NET_WM_STATE_MAXIMIZED_VERT");
            atoms[1] = intern(dpy, "_NET_WM_STATE_MAXIMIZED_HORZ");
            atom_count = 2;
        }
        XChangeProperty(dpy, win, state, XA_ATOM, 32, PropModeReplace, (unsigned char*)atoms, atom_count);
    }

    XSelectInput(dpy, win, StructureNotifyMask);
    XMapRaised(dpy, win);
    XFlush(dpy);

    // Pump events long enough for the compositor's initial configure to arrive.
    for (int i = 0; i < 30; ++i) {
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
        }
        struct pollfd pfd = { ConnectionNumber(dpy), POLLIN, 0 };
        poll(&pfd, 1, 50);
    }
    int x = 0, y = 0;
    unsigned w = 0, h = 0, border = 0, depth = 0;
    Window root_return = 0, child = 0;
    if (!XGetGeometry(dpy, win, &root_return, &x, &y, &w, &h, &border, &depth)) {
        fprintf(stderr, "x11-placement-test: XGetGeometry failed\n");
        XCloseDisplay(dpy);
        return 2;
    }
    int rx = 0, ry = 0;
    if (XTranslateCoordinates(dpy, win, root, 0, 0, &rx, &ry, &child))
        x = rx, y = ry;
    printf("geometry=%d,%d %ux%u\n", x, y, w, h);
    fflush(stdout);
    usleep(500000);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}
