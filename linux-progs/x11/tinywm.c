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

#include "panel_proto.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* Only terminals are our children to reap.  libx11 also forks the X server
 * from XOpenDisplay(); a blanket waitpid(-1, ...) would reap that server and
 * leave XNextEvent() spinning on a dead connection after Ctrl+C in a PTY. */
#define MAX_TERMINALS 16
static pid_t g_terminals[MAX_TERMINALS];
static int g_terminal_slots[MAX_TERMINALS];
static int g_slot_used[MAX_TERMINALS];
static pid_t g_panel_pid;
static int g_panel_fd = -1;
static uint32_t g_panel_bar;
static uint32_t g_panel_menu;
static uint32_t g_panel_about;
static int g_panel_height;
static Display *g_dpy_global;
static int g_panel_quit;

/* Reuse the lowest free slot instead of a monotonic counter: otherwise
 * closing TERMINAL and pressing F2 produced "TERMINAL 2" even though there
 * was no other terminal, and the title number never went back. */
static int allocate_terminal_slot(void) {
    for (int i = 0; i < MAX_TERMINALS; ++i) {
        if (!g_slot_used[i]) {
            g_slot_used[i] = 1;
            return i;
        }
    }
    return -1;
}

static void remember_terminal(pid_t pid, int slot) {
    for (int i = 0; i < MAX_TERMINALS; ++i) {
        if (g_terminals[i] <= 0) {
            g_terminals[i] = pid;
            g_terminal_slots[i] = slot;
            return;
        }
    }
    g_slot_used[slot] = 0;
}

static void forget_terminal(pid_t pid) {
    for (int i = 0; i < MAX_TERMINALS; ++i) {
        if (g_terminals[i] != pid) continue;
        int slot = g_terminal_slots[i];
        if (slot >= 0 && slot < MAX_TERMINALS) g_slot_used[slot] = 0;
        g_terminals[i] = 0;
        g_terminal_slots[i] = -1;
        return;
    }
}

/* Spawn another terminal.  Its slot decides both the cascade offset and the
 * title, so a new window never steals the previous one's number. */
static pid_t spawn_terminal(Display* dpy) {
    int slot = allocate_terminal_slot();
    if (slot < 0) {
        printf("TINYWM-TERM-FAIL slots\n");
        fflush(stdout);
        return -1;
    }
    pid_t child = fork();
    if (child < 0) {
        g_slot_used[slot] = 0;
        printf("TINYWM-TERM-FAIL fork\n");
        fflush(stdout);
        return -1;
    }
    if (child == 0) {
        /* The fork inherits the WM's X socket.  Keeping it open in the new
         * terminal makes the server deliver every other root-key grab (F2)
         * to this process instead of the WM, so only every second F2 opens
         * a window.  Drop our copy before exec; the parent keeps its own. */
        close(XConnectionNumber(dpy));
        char xbuf[16];
        char ybuf[16];
        char title[32];
        snprintf(xbuf, sizeof(xbuf), "%d", 620 - 60 * slot);
        snprintf(ybuf, sizeof(ybuf), "%d", 380 - 48 * slot);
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
    if (child > 0) remember_terminal(child, slot);
    return child;
}

/* Forward a pointer event to the panel when it lands on a panel/menu window,
 * or when a right-click lands on the empty desktop (context menu). */
static int forward_to_panel(Display* dpy, unsigned type, unsigned button,
                            int x_root, int y_root, uint32_t child) {
    (void)dpy;
    if (g_panel_fd < 0 || g_panel_bar == 0) return 0;
    int is_panel = child == g_panel_bar || child == g_panel_menu ||
                   child == g_panel_about;
    int is_desktop = child == 0;
    if (!is_panel && !is_desktop) return 0;
    if (is_desktop && button != 0 && button != 1 && button != 2 &&
        button != 3) return 0;
    WnkPanelMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.magic = WNK_PANEL_MAGIC;
    if (type == ButtonPress) msg.type = WNK_PANEL_BUTTON_PRESS;
    else if (type == ButtonRelease) msg.type = WNK_PANEL_BUTTON_RELEASE;
    else msg.type = WNK_PANEL_MOTION;
    msg.a = button;
    msg.b = x_root;
    msg.c = y_root;
    msg.d = child;
    return wnk_panel_send(g_panel_fd, &msg);
}

/* Auto-start the taskbar with a dedicated socketpair so the WM and panel can
 * exchange pointer events and commands without inheriting each other's X
 * connection (which would steal root grabs). */
static void spawn_panel(Display* dpy) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        printf("TINYWM-PANEL-FAIL socketpair errno=%d\n", errno);
        fflush(stdout);
        return;
    }
    pid_t child = fork();
    if (child < 0) {
        printf("TINYWM-PANEL-FAIL fork errno=%d\n", errno);
        fflush(stdout);
        close(fds[0]);
        close(fds[1]);
        return;
    }
    if (child == 0) {
        close(fds[0]);
        close(XConnectionNumber(dpy));
        char fd_buf[16];
        snprintf(fd_buf, sizeof(fd_buf), "%d", fds[1]);
        setenv(WNK_PANEL_FD_ENV, fd_buf, 1);
        execl("/bin/wnka-panel", "wnka-panel", (char *)NULL);
        execl("/wnka-panel", "wnka-panel", (char *)NULL);
        execl("/mnt/data/bin/wnka-panel", "wnka-panel", (char *)NULL);
        printf("TINYWM-PANEL-FAIL exec\n");
        fflush(stdout);
        _exit(127);
    }
    close(fds[1]);
    g_panel_fd = fds[0];
    g_panel_pid = child;
    printf("TINYWM-SPAWN panel pid=%d\n", (int)child);
    fflush(stdout);
}

static int poll_panel_command(void) {
    if (g_panel_fd < 0) return 0;
    struct pollfd pfd;
    pfd.fd = g_panel_fd;
    pfd.events = POLLIN;
    if (poll(&pfd, 1, 0) <= 0) return 0;
    WnkPanelMsg msg;
    int got = wnk_panel_recv(g_panel_fd, &msg);
    if (got < 0) return 0;
    if (got == 0) {
        close(g_panel_fd);
        g_panel_fd = -1;
        return 0;
    }
    if (msg.type == WNK_PANEL_HELLO) {
        g_panel_bar = msg.a;
        g_panel_menu = (uint32_t)msg.b;
        g_panel_about = (uint32_t)msg.c;
        g_panel_height = (int)msg.d;
        printf("TINYWM-PANEL-READY bar=%lu height=%d\n",
               (unsigned long)g_panel_bar, g_panel_height);
        fflush(stdout);
    } else if (msg.type == WNK_PANEL_SPAWN_TERMINAL) {
        pid_t spawned = spawn_terminal(g_dpy_global);
        if (spawned > 0) {
            printf("TINYWM-SPAWN terminal pid=%d\n", (int)spawned);
            fflush(stdout);
        }
    } else if (msg.type == WNK_PANEL_QUIT) {
        g_panel_quit = 1;
    }
    return 1;
}

int main(void) {
    Display *dpy = XOpenDisplay(0);
    if (dpy == 0) {
        printf("TINYWM-FAIL display\n");
        return 1;
    }
    g_dpy_global = dpy;
    Window root = DefaultRootWindow(dpy);
    KeyCode f1 = XKeysymToKeycode(dpy, XStringToKeysym("F1"));
    KeyCode f2 = XKeysymToKeycode(dpy, XStringToKeysym("F2"));
    KeyCode f12 = XKeysymToKeycode(dpy, XStringToKeysym("F12"));
    KeyCode key_r = XKeysymToKeycode(dpy, XStringToKeysym("r"));

    XGrabKey(dpy, f1, AnyModifier, root, False, GrabModeAsync,
             GrabModeAsync);
    XGrabKey(dpy, f2, AnyModifier, root, False, GrabModeAsync,
             GrabModeAsync);
    XGrabKey(dpy, f12, AnyModifier, root, False, GrabModeAsync,
             GrabModeAsync);
    XGrabKey(dpy, key_r, ControlMask, root, True, GrabModeAsync,
             GrabModeAsync);
    XSelectInput(dpy, root, PointerMotionMask);
    XGrabButton(dpy, Button1, 0, root, True,
                ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                GrabModeAsync, GrabModeAsync, None, None);
    /* PS/2 and USB HID boot mice report the physical right button in bit 1,
     * which the X server maps to Button2; QEMU's mouse_button 3 reports
     * Button3.  Grab both so right-click context menus work everywhere. */
    XGrabButton(dpy, Button2, 0, root, True,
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

    /* Auto-start the taskbar/menu and then a terminal so the desktop is not
     * empty.  Both children become ordinary second X11 clients. */
    spawn_panel(dpy);
    pid_t terminal = spawn_terminal(dpy);
    if (terminal > 0) {
        printf("TINYWM-SPAWN terminal pid=%d\n", (int)terminal);
        fflush(stdout);
    }

    XWindowAttributes attr;
    XButtonEvent start;
    XEvent ev;
    start.subwindow = None;
    for (;;) {
        /* Reap only the children we spawned.  waitpid(-1, ...) also matches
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
                forget_terminal(pid);
            } else if (reaped < 0 && errno == ECHILD) {
                forget_terminal(pid);
            }
        }
        if (g_panel_pid > 0) {
            int child_status = 0;
            pid_t reaped = waitpid(g_panel_pid, &child_status, WNOHANG);
            if (reaped == g_panel_pid || (reaped < 0 && errno == ECHILD)) {
                printf("TINYWM-CHILD-EXIT pid=%d status=%d\n",
                       (int)g_panel_pid, child_status);
                fflush(stdout);
                g_panel_pid = 0;
                if (g_panel_fd >= 0) {
                    close(g_panel_fd);
                    g_panel_fd = -1;
                }
            }
        }
        poll_panel_command();
        if (g_panel_quit) {
            printf("TINYWM-QUIT\n");
            fflush(stdout);
            break;
        }
        /* Consume already-queued X events before blocking; panel commands can
         * arrive at any time and must not wait for mouse/keyboard input. */
        if (XPending(dpy) == 0) {
            struct pollfd fds[2];
            fds[0].fd = XConnectionNumber(dpy);
            fds[0].events = POLLIN;
            fds[1].fd = g_panel_fd;
            fds[1].events = POLLIN;
            int nfds = g_panel_fd >= 0 ? 2 : 1;
            if (poll(fds, nfds, -1) < 0) continue;
            if (poll_panel_command() && g_panel_quit) {
                printf("TINYWM-QUIT\n");
                fflush(stdout);
                break;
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
                break;
            }
            if (ev.xkey.keycode == f2) {
                pid_t spawned = spawn_terminal(dpy);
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
        } else if (ev.type == ButtonPress || ev.type == ButtonRelease ||
                   ev.type == MotionNotify) {
            unsigned button = ev.type == MotionNotify ? 0 : ev.xbutton.button;
            uint32_t child = ev.xbutton.subwindow;
            int x_root = ev.xbutton.x_root;
            int y_root = ev.xbutton.y_root;
            if (forward_to_panel(dpy, ev.type, button, x_root, y_root, child)) {
                continue;
            }
            if (ev.type == ButtonPress && child != None) {
                if (XGetWindowAttributes(dpy, child, &attr)) {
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
    }
    XCloseDisplay(dpy);
    return 0;
}
