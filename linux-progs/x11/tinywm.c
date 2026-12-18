/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* tinywm for WnkaOS WnkaU4X.
 *
 * Adapted from Nick Welch's public-domain TinyWM (2005, 2011).  The original
 * binds Mod1+Button1/Button3 on the root window; the WnkaOS console does not
 * report an Alt modifier, so this build uses plain Button1 (move) and Button3
 * (resize).  F1 and Ctrl+R raise the window under the pointer, and F12 closes
 * the window manager.  It otherwise follows the original event loop:
 * passive grabs on the root, XGetWindowAttributes at press time and
 * XMoveResizeWindow for every motion event.
 *
 * Because the shell runs one program at a time, a bare window manager would
 * leave the user staring at an empty desktop.  After announcing readiness it
 * forks /wnka-term, so `run /tinywm` opens a real terminal window. */
#include <X11/Xlib.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* Only terminals are our children to reap.  libx11 also forks the X server
 * from XOpenDisplay(); a blanket waitpid(-1, ...) would reap that server and
 * leave XNextEvent() spinning on a dead connection after Ctrl+C in a PTY. */
#define MAX_TERMINALS 16
static pid_t g_terminals[MAX_TERMINALS];

static void remember_terminal(pid_t pid) {
    for (int i = 0; i < MAX_TERMINALS; ++i) {
        if (g_terminals[i] <= 0) {
            g_terminals[i] = pid;
            return;
        }
    }
}

/* Spawn another terminal.  Each one is offset from the previous so windows
 * cascade instead of covering each other completely. */
static pid_t spawn_terminal(void) {
    static int cascade;
    int slot = cascade++ % 4;
    pid_t child = fork();
    if (child == 0) {
        char xbuf[16];
        char ybuf[16];
        char title[32];
        snprintf(xbuf, sizeof(xbuf), "%d", 620 - 40 * slot);
        snprintf(ybuf, sizeof(ybuf), "%d", 380 - 40 * slot);
        if (slot == 0) snprintf(title, sizeof(title), "TERMINAL");
        else snprintf(title, sizeof(title), "TERMINAL %d", slot + 1);
        setenv("WNKA_TERM_X", xbuf, 1);
        setenv("WNKA_TERM_Y", ybuf, 1);
        setenv("WNKA_TERM_TITLE", title, 1);
        execl("/bin/wnka-term", "wnka-term", (char *)NULL);
        execl("/wnka-term", "wnka-term", (char *)NULL);
        printf("TINYWM-TERM-FAIL\n");
        fflush(stdout);
        _exit(127);
    }
    if (child > 0) remember_terminal(child);
    return child;
}

int main(void) {
    Display *dpy = XOpenDisplay(0);
    if (dpy == 0) {
        printf("TINYWM-FAIL display\n");
        return 1;
    }
    Window root = DefaultRootWindow(dpy);
    KeyCode f1 = XKeysymToKeycode(dpy, XStringToKeysym("F1"));
    KeyCode f2 = XKeysymToKeycode(dpy, XStringToKeysym("F2"));
    KeyCode f12 = XKeysymToKeycode(dpy, XStringToKeysym("F12"));
    KeyCode key_r = XKeysymToKeycode(dpy, XStringToKeysym("r"));

    XGrabKey(dpy, f1, AnyModifier, root, True, GrabModeAsync,
             GrabModeAsync);
    XGrabKey(dpy, f2, AnyModifier, root, True, GrabModeAsync,
             GrabModeAsync);
    XGrabKey(dpy, f12, AnyModifier, root, True, GrabModeAsync,
             GrabModeAsync);
    XGrabKey(dpy, key_r, ControlMask, root, True, GrabModeAsync,
             GrabModeAsync);
    XGrabButton(dpy, Button1, 0, root, True,
                ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                GrabModeAsync, GrabModeAsync, None, None);
    XGrabButton(dpy, Button3, 0, root, True,
                ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                GrabModeAsync, GrabModeAsync, None, None);
    XSync(dpy, False);
    printf("TINYWM-READY\n");
    printf("TINYWM-HELP F12=quit F1=raise F2=new-window drag=move "
           "right-drag=resize\n");
    fflush(stdout);

    /* Start a terminal so the desktop is not empty.  The child becomes an
     * ordinary second X11 client; the parent keeps running as the WM. */
    pid_t terminal = spawn_terminal();
    if (terminal > 0) {
        printf("TINYWM-SPAWN terminal pid=%d\n", (int)terminal);
        fflush(stdout);
    }

    XWindowAttributes attr;
    XButtonEvent start;
    XEvent ev;
    start.subwindow = None;
    for (;;) {
        /* Reap only the terminals we spawned.  waitpid(-1, ...) also matches
         * the X server forked by libx11; losing that child made the event loop
         * spin forever on a dead display after a terminal closed. */
        for (int i = 0; i < MAX_TERMINALS; ++i) {
            pid_t pid = g_terminals[i];
            if (pid <= 0) continue;
            int child_status = 0;
            pid_t reaped = waitpid(pid, &child_status, WNOHANG);
            if (reaped == pid) {
                printf("TINYWM-CHILD-EXIT pid=%d status=%d\n", (int)reaped,
                       child_status);
                fflush(stdout);
                g_terminals[i] = 0;
            } else if (reaped < 0 && errno == ECHILD) {
                g_terminals[i] = 0;
            }
        }
        /* XNextEvent returns non-zero when the server closed the connection.
         * Retrying it in a tight loop was an unkillable TinyWM "hang". */
        if (XNextEvent(dpy, &ev) != 0) {
            printf("TINYWM-SERVER-GONE\n");
            fflush(stdout);
            break;
        }
        if (ev.type == KeyPress) {
            if (ev.xkey.keycode == f12) {
                printf("TINYWM-QUIT\n");
                fflush(stdout);
                XCloseDisplay(dpy);
                return 0;
            }
            if (ev.xkey.keycode == f2) {
                pid_t spawned = spawn_terminal();
                if (spawned > 0) {
                    printf("TINYWM-SPAWN terminal pid=%d\n", (int)spawned);
                    fflush(stdout);
                }
                continue;
            }
            if ((ev.xkey.keycode == key_r || ev.xkey.keycode == f1) &&
                ev.xkey.subwindow != None) {
                XRaiseWindow(dpy, ev.xkey.subwindow);
                printf("TINYWM-RAISE window=%lu\n",
                       (unsigned long)ev.xkey.subwindow);
                fflush(stdout);
            }
        } else if (ev.type == ButtonPress && ev.xbutton.subwindow != None) {
            if (XGetWindowAttributes(dpy, ev.xbutton.subwindow, &attr)) {
                start = ev.xbutton;
                printf("TINYWM-GRAB window=%lu x=%d y=%d w=%d h=%d\n",
                       (unsigned long)start.subwindow, attr.x, attr.y,
                       attr.width, attr.height);
                fflush(stdout);
            }
        } else if (ev.type == MotionNotify && start.subwindow != None) {
            int xdiff = ev.xmotion.x_root - start.x_root;
            int ydiff = ev.xmotion.y_root - start.y_root;
            int x = attr.x + (start.button == Button1 ? xdiff : 0);
            int y = attr.y + (start.button == Button1 ? ydiff : 0);
            int w = MAX(1, attr.width + (start.button == Button3 ? xdiff : 0));
            int h = MAX(1, attr.height + (start.button == Button3 ? ydiff : 0));
            XMoveResizeWindow(dpy, start.subwindow, x, y,
                              (unsigned int)w, (unsigned int)h);
        } else if (ev.type == ButtonRelease) {
            printf("TINYWM-RELEASE window=%lu\n",
                   (unsigned long)start.subwindow);
            fflush(stdout);
            start.subwindow = None;
        }
    }
    XCloseDisplay(dpy);
    return 0;
}
