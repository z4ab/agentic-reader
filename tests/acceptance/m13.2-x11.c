/* X11 helper of tests/acceptance/m13.2-gesture.py.
 *
 * usage: m13.2-x11 clip            print the clipboard as UTF-8. Like clip_read.c, and it
 *                                  also takes a text sent in pieces (INCR), which GTK uses
 *                                  above 256 KB.
 *        m13.2-x11 ping <window>   ask the window "are you there?" (_NET_WM_PING) every
 *                                  10 ms until SIGTERM. GTK answers from its event loop,
 *                                  so an answer takes as long as the UI thread is busy.
 *                                  The next ping goes out after the last answer. After
 *                                  SIGTERM the open ping is still waited for.
 * ping prints one line per answer: the time it was sent (CLOCK_MONOTONIC, Python's
 * time.monotonic()) and how long the answer took, both in seconds.
 *
 * exit: 0 ok, 1 no display or bad usage, 2 the clipboard has no owner, 3 the owner
 *       refused or did not answer for 5 s, 4 a ping had no answer for 120 s
 *
 * build: cc -O2 -o m13.2-x11 tests/acceptance/m13.2-x11.c -lX11
 */
#include <X11/Xatom.h>
#include <X11/Xlib.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

static Display* dpy;
static volatile sig_atomic_t stop;

static void onTerm(int sig)
{
    (void)sig;
    stop = 1;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* The next event, or 0 when none came before `end`. */
static int nextEvent(XEvent* ev, double end)
{
    while (!XPending(dpy)) {
        const double left = end - now();
        if (left <= 0)
            return 0;
        struct timeval tv = {(long)left, (long)((left - (long)left) * 1e6)};
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(ConnectionNumber(dpy), &fds);
        select(ConnectionNumber(dpy) + 1, &fds, NULL, NULL, &tv);
    }
    XNextEvent(dpy, ev);
    return 1;
}

/* Prints and deletes the property. Returns its byte count, and its type. */
static unsigned long takeProperty(Window win, Atom prop, Atom incr, Atom* type)
{
    int format;
    unsigned long count = 0, after;
    unsigned char* data = NULL;
    XGetWindowProperty(dpy, win, prop, 0, 1L << 24, True, AnyPropertyType, type, &format, &count,
                       &after, &data);
    if (data && format == 8 && *type != incr)
        fwrite(data, 1, count, stdout);
    if (data)
        XFree(data);
    XFlush(dpy);
    return count;
}

static int clip(void)
{
    const Atom clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    const Atom utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    const Atom incr = XInternAtom(dpy, "INCR", False);
    const Atom prop = XInternAtom(dpy, "M13_2_CLIP", False);
    if (XGetSelectionOwner(dpy, clipboard) == None)
        return 2;
    const Window win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    XSelectInput(dpy, win, PropertyChangeMask);
    XConvertSelection(dpy, clipboard, utf8, prop, win, CurrentTime);

    XEvent ev;
    do {
        if (!nextEvent(&ev, now() + 5))
            return 3;
    } while (ev.type != SelectionNotify);
    if (ev.xselection.property == None)
        return 3;
    Atom type = None;
    takeProperty(win, prop, incr, &type);
    if (type != incr)
        return 0;
    /* Each deleted piece asks for the next one. An empty piece ends the text. */
    for (;;) {
        if (!nextEvent(&ev, now() + 5))
            return 3;
        if (ev.type == PropertyNotify && ev.xproperty.atom == prop
            && ev.xproperty.state == PropertyNewValue && takeProperty(win, prop, incr, &type) == 0)
            return 0;
    }
}

static int ping(Window win)
{
    const Window root = DefaultRootWindow(dpy);
    const Atom protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
    const Atom netPing = XInternAtom(dpy, "_NET_WM_PING", False);
    /* The app answers by sending the message to the root window. */
    XSelectInput(dpy, root, SubstructureNotifyMask);
    signal(SIGTERM, onTerm);
    for (long serial = 1; !stop; ++serial) {
        XEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.xclient.type = ClientMessage;
        ev.xclient.window = win;
        ev.xclient.message_type = protocols;
        ev.xclient.format = 32;
        ev.xclient.data.l[0] = (long)netPing;
        ev.xclient.data.l[1] = serial;
        ev.xclient.data.l[2] = (long)win;
        const double sent = now();
        XSendEvent(dpy, win, False, NoEventMask, &ev);
        XFlush(dpy);
        do {
            if (!nextEvent(&ev, sent + 120)) {
                fprintf(stderr, "m13.2-x11: no answer to a ping for 120 s\n");
                return 4;
            }
        } while (ev.type != ClientMessage || ev.xclient.message_type != protocols
                 || (Atom)ev.xclient.data.l[0] != netPing || ev.xclient.data.l[1] != serial);
        printf("%.4f %.4f\n", sent, now() - sent);
        fflush(stdout);
        usleep(10000);
    }
    return 0;
}

int main(int argc, char** argv)
{
    dpy = XOpenDisplay(NULL);
    if (!dpy)
        return 1;
    if (argc == 2 && strcmp(argv[1], "clip") == 0)
        return clip();
    if (argc == 3 && strcmp(argv[1], "ping") == 0)
        return ping((Window)strtoul(argv[2], NULL, 0));
    return 1;
}
