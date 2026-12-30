/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* WnkaU4X menu/taskbar auto-started by TinyWM.
 *
 * The panel owns override-redirect X11 windows: a bottom taskbar, a popup
 * context menu and an "About" dialog.  The bar shows a shaded blue
 * gradient, a raised "START" button, a "TERM" quick launch button, the
 * WnkaU4X 0.03.3v badge and a live clock.  Left-clicking "START" or pressing
 * the right mouse button over the bar or the free desktop opens a context menu
 * ("New Terminal", "About", "Close Menu", "Exit TinyWM").  All labels are
 * plain ASCII because the bundled X11 fonts have no Cyrillic glyphs.
 *
 * The X server gives root passive grabs to TinyWM, so the WM forwards pointer
 * events addressed to the panel/menu (and desktop clicks) over an AF_UNIX
 * socketpair (panel_proto.h).  Commands from the panel travel back over the
 * same socket: spawn a terminal or quit the WM. */
#include <X11/Xlib.h>

#include "panel_proto.h"
#include "wnk_font8x16.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PANEL_HEIGHT 44
#define START_W 100
#define TERM_W 96
#define MENU_W 244
#define MENU_ROW_H 34
#define MENU_BORDER 3
#define MENU_ITEMS 4
#define MENU_H (MENU_BORDER * 2 + MENU_ITEMS * MENU_ROW_H)
#define ABOUT_W 300
#define ABOUT_H 132

typedef struct {
    int x, y, w, h;
} Box;

static const char *const g_menu_labels[MENU_ITEMS] = {
    "New Terminal",
    "About",
    "Close Menu",
    "Exit TinyWM",
};

static int g_ipc = -1;
static int g_screen_w = 0;
static int g_screen_h = 0;
static int g_panel_y = 0;
static int g_menu_open = 0;
static int g_menu_x = 0;
static int g_menu_y = 0;
static int g_menu_hover = -1;
static int g_about_open = 0;
static Window g_bar = None;
static GC g_bar_gc = None;
static Window g_menu_win = None;
static GC g_menu_gc = None;
static Window g_about_win = None;
static GC g_about_gc = None;
static Box g_start;   /* bar-local coordinates */
static Box g_term;    /* bar-local coordinates */
static Box g_about;   /* screen coordinates */
static char g_clock[16] = "--:--";

static unsigned long rgb(unsigned r, unsigned g, unsigned b) {
    return ((r & 0xffu) << 16) | ((g & 0xffu) << 8) | (b & 0xffu);
}

static void fill(Display *dpy, Window win, GC gc,
                 int x, int y, unsigned w, unsigned h, unsigned long color) {
    XSetForeground(dpy, gc, color);
    XFillRectangle(dpy, win, gc, x, y, w, h);
}

static void text(Display *dpy, Window win, GC gc,
                 int x, int y, const char *s, unsigned long color) {
    XSetForeground(dpy, gc, color);
    XWnkDrawText8(dpy, win, gc, x, y, s, (int)strlen(s));
}

static int inside(const Box *box, int x, int y) {
    return x >= box->x && x < box->x + box->w &&
           y >= box->y && y < box->y + box->h;
}

/* Win9x-style beveled button drawn in bar-local coordinates. */
static void draw_button(Display *dpy, const Box *box,
                        const char *label, int pressed) {
    const unsigned long face = rgb(0xd4, 0xd0, 0xc8);
    const unsigned long light = rgb(0xff, 0xff, 0xff);
    const unsigned long dark = rgb(0x40, 0x40, 0x40);
    const int x = box->x;
    const int y = box->y;
    const unsigned w = (unsigned)box->w;
    const unsigned h = (unsigned)box->h;

    fill(dpy, g_bar, g_bar_gc, x, y, w, h, rgb(0x00, 0x00, 0x00));
    fill(dpy, g_bar, g_bar_gc, x + 1, y + 1, w - 2, h - 2, face);
    fill(dpy, g_bar, g_bar_gc, x + 1, y + 1, w - 2, 1, pressed ? dark : light);
    fill(dpy, g_bar, g_bar_gc, x + 1, y + 1, 1, h - 2, pressed ? dark : light);
    fill(dpy, g_bar, g_bar_gc, x + 1, y + h - 2, w - 2, 1,
         pressed ? light : dark);
    fill(dpy, g_bar, g_bar_gc, x + w - 2, y + 1, 1, h - 2,
         pressed ? light : dark);
    int tx = x + ((int)w - (int)strlen(label) * 8) / 2;
    if (tx < x + 2) tx = x + 2;
    text(dpy, g_bar, g_bar_gc, tx, y + (int)(h - 16) / 2, label,
         rgb(0x10, 0x10, 0x20));
}

static void draw_panel(Display *dpy, int start_pressed, int term_pressed) {
    /* Classic gradient taskbar strip with a bright top bevel. */
    for (int column = 0; column < g_screen_w; ++column) {
        unsigned t = (unsigned)((column * 255u) /
                                (g_screen_w > 1 ? g_screen_w - 1 : 1));
        unsigned long color = rgb(12u + (30u * t) / 255u,
                                  48u + (88u * t) / 255u,
                                  132u + (80u * t) / 255u);
        fill(dpy, g_bar, g_bar_gc, column, 0, 1, PANEL_HEIGHT, color);
    }
    fill(dpy, g_bar, g_bar_gc, 0, 0, (unsigned)g_screen_w, 1,
         rgb(0xbf, 0xd4, 0xff));
    fill(dpy, g_bar, g_bar_gc, 0, PANEL_HEIGHT - 1, (unsigned)g_screen_w, 1,
         rgb(0x00, 0x00, 0x30));

    draw_button(dpy, &g_start, "START", start_pressed);
    draw_button(dpy, &g_term, "TERM", term_pressed);

    /* Recessed version badge and clock. */
    int badge_x = g_term.x + g_term.w + 12;
    int badge_w = 208;
    int badge_y = 10;
    int badge_h = 24;
    fill(dpy, g_bar, g_bar_gc, badge_x, badge_y, badge_w, badge_h,
         rgb(0x08, 0x18, 0x40));
    fill(dpy, g_bar, g_bar_gc, badge_x, badge_y, badge_w, 1,
         rgb(0x40, 0x40, 0x60));
    fill(dpy, g_bar, g_bar_gc, badge_x, badge_y, 1, badge_h,
         rgb(0x40, 0x40, 0x60));
    fill(dpy, g_bar, g_bar_gc, badge_x, badge_y + badge_h - 1, badge_w, 1,
         rgb(0xbf, 0xd4, 0xff));
    fill(dpy, g_bar, g_bar_gc, badge_x + badge_w - 1, badge_y, 1, badge_h,
         rgb(0xbf, 0xd4, 0xff));
    text(dpy, g_bar, g_bar_gc, badge_x + 8, badge_y + 4, "WnkaU4X 0.03.3v",
         rgb(0xe8, 0xf4, 0xff));

    int clock_x = g_screen_w - 92;
    if (clock_x < badge_x + badge_w + 12) clock_x = badge_x + badge_w + 12;
    if (clock_x + 80 <= g_screen_w) {
        fill(dpy, g_bar, g_bar_gc, clock_x, badge_y, 80, badge_h,
             rgb(0x08, 0x18, 0x40));
        fill(dpy, g_bar, g_bar_gc, clock_x, badge_y, 80, 1,
             rgb(0x40, 0x40, 0x60));
        fill(dpy, g_bar, g_bar_gc, clock_x, badge_y, 1, badge_h,
             rgb(0x40, 0x40, 0x60));
        fill(dpy, g_bar, g_bar_gc, clock_x, badge_y + badge_h - 1, 80, 1,
             rgb(0xbf, 0xd4, 0xff));
        fill(dpy, g_bar, g_bar_gc, clock_x + 79, badge_y, 1, badge_h,
             rgb(0xbf, 0xd4, 0xff));
        text(dpy, g_bar, g_bar_gc, clock_x + 8, badge_y + 4, g_clock,
             rgb(0xff, 0xff, 0xb0));
    }
    XFlush(dpy);
}

static void draw_menu(Display *dpy) {
    if (!g_menu_open) return;
    fill(dpy, g_menu_win, g_menu_gc, 0, 0, MENU_W, MENU_H, rgb(0, 0, 0));
    fill(dpy, g_menu_win, g_menu_gc, 1, 1, MENU_W - 2, MENU_H - 2,
         rgb(0xd4, 0xd0, 0xc8));
    fill(dpy, g_menu_win, g_menu_gc, 1, 1, MENU_W - 2, 1, rgb(255, 255, 255));
    fill(dpy, g_menu_win, g_menu_gc, 1, 1, 1, MENU_H - 2, rgb(255, 255, 255));
    fill(dpy, g_menu_win, g_menu_gc, 1, MENU_H - 2, MENU_W - 2, 1,
         rgb(0x40, 0x40, 0x40));
    fill(dpy, g_menu_win, g_menu_gc, MENU_W - 2, 1, 1, MENU_H - 2,
         rgb(0x40, 0x40, 0x40));
    for (int i = 0; i < MENU_ITEMS; ++i) {
        int y = MENU_BORDER + i * MENU_ROW_H;
        if (i == g_menu_hover) {
            fill(dpy, g_menu_win, g_menu_gc, MENU_BORDER, y,
                 MENU_W - 2 * MENU_BORDER, MENU_ROW_H, rgb(0x10, 0x40, 0xa8));
            text(dpy, g_menu_win, g_menu_gc, MENU_BORDER + 12, y + 9,
                 g_menu_labels[i], rgb(255, 255, 255));
        } else {
            text(dpy, g_menu_win, g_menu_gc, MENU_BORDER + 12, y + 9,
                 g_menu_labels[i], rgb(0x10, 0x10, 0x20));
        }
    }
    XFlush(dpy);
}

static void draw_about(Display *dpy) {
    if (!g_about_open) return;
    fill(dpy, g_about_win, g_about_gc, 0, 0, ABOUT_W, ABOUT_H, rgb(0, 0, 0));
    fill(dpy, g_about_win, g_about_gc, 2, 2, ABOUT_W - 4, ABOUT_H - 4,
         rgb(0x10, 0x28, 0x70));
    fill(dpy, g_about_win, g_about_gc, 2, 2, ABOUT_W - 4, 28,
         rgb(0x10, 0x4c, 0xb8));
    text(dpy, g_about_win, g_about_gc, 14, 8, "About WnkaU4X",
         rgb(255, 255, 255));
    text(dpy, g_about_win, g_about_gc, 14, 48, "WnkaU4X 0.03.3v",
         rgb(0xe8, 0xf4, 0xff));
    text(dpy, g_about_win, g_about_gc, 14, 72, "WKernelU4X / LSSFWO",
         rgb(0xc0, 0xd8, 0xff));
    text(dpy, g_about_win, g_about_gc, 14, 96, "TinyWM + wnka-panel",
         rgb(0xc0, 0xd8, 0xff));
    fill(dpy, g_about_win, g_about_gc, ABOUT_W - 26, 6, 18, 18,
         rgb(0xd4, 0xd0, 0xc8));
    text(dpy, g_about_win, g_about_gc, ABOUT_W - 23, 7, "X", rgb(0, 0, 0));
    XFlush(dpy);
}

static void send_cmd(uint32_t type) {
    if (g_ipc < 0) return;
    WnkPanelMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.magic = WNK_PANEL_MAGIC;
    msg.type = type;
    wnk_panel_send(g_ipc, &msg);
}

static void set_menu(Display *dpy, int open, int x, int y) {
    g_menu_open = open;
    g_menu_hover = -1;
    if (open) {
        if (x + MENU_W > g_screen_w) x = g_screen_w - MENU_W - 4;
        if (y + MENU_H > g_panel_y) y = g_panel_y - MENU_H - 4;
        if (x < 4) x = 4;
        if (y < 4) y = 4;
        g_menu_x = x;
        g_menu_y = y;
        /* Terminals spawned after the panel would otherwise stack over our
         * popups; raise before mapping so the menu is always on top. */
        XRaiseWindow(dpy, g_menu_win);
        XMoveResizeWindow(dpy, g_menu_win, g_menu_x, g_menu_y, MENU_W, MENU_H);
        XMapWindow(dpy, g_menu_win);
    } else {
        XUnmapWindow(dpy, g_menu_win);
    }
    XFlush(dpy);
    draw_menu(dpy);
}

static void set_about(Display *dpy, int open) {
    g_about_open = open;
    if (open) {
        XRaiseWindow(dpy, g_about_win);
        XMapWindow(dpy, g_about_win);
        XFlush(dpy);
        draw_about(dpy);
    } else {
        XUnmapWindow(dpy, g_about_win);
        XFlush(dpy);
    }
}

static void dismiss_popups(Display *dpy) {
    if (g_menu_open) set_menu(dpy, 0, 0, 0);
    if (g_about_open) set_about(dpy, 0);
}

static void update_clock(Display *dpy) {
    time_t now = time(0);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    char buf[16];
    snprintf(buf, sizeof(buf), "%02d:%02d", tm_buf.tm_hour, tm_buf.tm_min);
    if (strcmp(buf, g_clock) == 0) return;
    strcpy(g_clock, buf);
    draw_panel(dpy, 0, 0);
}

static void handle_ipc_pointer(Display *dpy, const WnkPanelMsg *msg) {
    const unsigned button = msg->a;
    const int x = msg->b;
    const int y = msg->c;
    const int bar_local_y = y - g_panel_y;
    const int from_desktop = msg->d == 0;
    const int on_popup = msg->d == g_menu_win || msg->d == g_about_win;

    if (msg->type == WNK_PANEL_MOTION) {
        int hover = -1;
        if (g_menu_open && x >= g_menu_x && x < g_menu_x + MENU_W &&
            y >= g_menu_y + MENU_BORDER &&
            y < g_menu_y + MENU_BORDER + MENU_ITEMS * MENU_ROW_H) {
            hover = (y - g_menu_y - MENU_BORDER) / MENU_ROW_H;
        }
        if (hover != g_menu_hover) {
            g_menu_hover = hover;
            draw_menu(dpy);
        }
        return;
    }
    if (msg->type == WNK_PANEL_BUTTON_RELEASE) {
        g_menu_hover = -1;
        draw_menu(dpy);
        return;
    }
    /* Both X Button2 and Button3 are accepted as "right click": PS/2 and
     * USB HID boot mice report the physical right button in bit 1, which the
     * server maps to X Button2. */
    int is_right = button == 2 || button == 3;
    if (from_desktop && button != 1 && !is_right) return;

    /* Any click outside an open popup dismisses it. */
    if ((g_menu_open || g_about_open) && (from_desktop || !on_popup)) {
        dismiss_popups(dpy);
        if (from_desktop && !is_right) return;
    }
    if (g_menu_open && x >= g_menu_x && x < g_menu_x + MENU_W &&
        y >= g_menu_y && y < g_menu_y + MENU_H) {
        int row = (y - g_menu_y - MENU_BORDER) / MENU_ROW_H;
        if (button == 1 && row >= 0 && row < MENU_ITEMS &&
            y >= g_menu_y + MENU_BORDER &&
            y < g_menu_y + MENU_BORDER + MENU_ITEMS * MENU_ROW_H) {
            set_menu(dpy, 0, 0, 0);
            printf("WNKA-PANEL-ACTION %s\n", g_menu_labels[row]);
            fflush(stdout);
            if (row == 0) send_cmd(WNK_PANEL_SPAWN_TERMINAL);
            else if (row == 1) set_about(dpy, 1);
            else if (row == 3) send_cmd(WNK_PANEL_QUIT);
        }
        return;
    }
    if (g_about_open && inside(&g_about, x, y)) {
        if (button == 1 && x >= g_about.x + ABOUT_W - 28 &&
            y < g_about.y + 26) {
            set_about(dpy, 0);
        }
        return;
    }
    if (is_right) {
        if (from_desktop) {
            set_menu(dpy, 1, x - 12, y - 12);
        } else {
            set_menu(dpy, 1, x - 12, g_panel_y - MENU_H - 4);
        }
        printf("WNKA-PANEL-MENU x=%d y=%d\n", g_menu_x, g_menu_y);
        fflush(stdout);
        return;
    }
    if (button != 1) return;
    if (inside(&g_start, x, bar_local_y)) {
        draw_button(dpy, &g_start, "START", 1);
        set_menu(dpy, 1, g_start.x, g_panel_y - MENU_H - 4);
        printf("WNKA-PANEL-MENU x=%d y=%d\n", g_menu_x, g_menu_y);
        fflush(stdout);
        draw_button(dpy, &g_start, "START", 0);
        return;
    }
    if (inside(&g_term, x, bar_local_y)) {
        draw_button(dpy, &g_term, "TERM", 1);
        printf("WNKA-PANEL-ACTION TERM\n");
        fflush(stdout);
        send_cmd(WNK_PANEL_SPAWN_TERMINAL);
        draw_button(dpy, &g_term, "TERM", 0);
        return;
    }
    draw_panel(dpy, 0, 0);
}

int main(void) {
    const char *fd_env = getenv(WNK_PANEL_FD_ENV);
    if (fd_env == NULL) {
        printf("WNKA-PANEL-FAIL no ipc fd\n");
        return 1;
    }
    g_ipc = atoi(fd_env);
    if (g_ipc < 0) {
        printf("WNKA-PANEL-FAIL bad ipc fd\n");
        return 1;
    }

    Display *dpy = XOpenDisplay(0);
    if (dpy == NULL) {
        printf("WNKA-PANEL-FAIL display\n");
        return 1;
    }
    g_screen_w = XDisplayWidth(dpy, 0);
    g_screen_h = XDisplayHeight(dpy, 0);
    if (g_screen_w < 320 || g_screen_h < 200) {
        printf("WNKA-PANEL-FAIL screen %dx%d\n", g_screen_w, g_screen_h);
        return 1;
    }
    g_panel_y = g_screen_h - PANEL_HEIGHT;

    Window root = DefaultRootWindow(dpy);
    g_bar = XCreateSimpleWindow(dpy, root, 0, g_panel_y,
                                (unsigned)g_screen_w, PANEL_HEIGHT,
                                0, 0, rgb(0x10, 0x30, 0x90));
    if (g_bar == None) {
        printf("WNKA-PANEL-FAIL bar\n");
        return 1;
    }
    XWnkSetOverrideRedirect(dpy, g_bar, True);
    g_bar_gc = XCreateGC(dpy, g_bar, 0, 0);
    if (g_bar_gc == None) {
        printf("WNKA-PANEL-FAIL gc\n");
        return 1;
    }
    XRaiseWindow(dpy, g_bar);
    XMapWindow(dpy, g_bar);

    g_start.x = 8;
    g_start.y = 10;
    g_start.w = START_W;
    g_start.h = 24;
    g_term.x = g_start.x + g_start.w + 8;
    g_term.y = 10;
    g_term.w = TERM_W;
    g_term.h = 24;

    g_menu_win = XCreateSimpleWindow(dpy, root, 0, 0, MENU_W, MENU_H,
                                     0, 0, rgb(0xd4, 0xd0, 0xc8));
    g_menu_gc = g_menu_win != None ? XCreateGC(dpy, g_menu_win, 0, 0) : None;
    g_about.x = (g_screen_w - ABOUT_W) / 2;
    g_about.y = (g_panel_y - ABOUT_H) / 2;
    g_about.w = ABOUT_W;
    g_about.h = ABOUT_H;
    g_about_win = XCreateSimpleWindow(dpy, root, g_about.x, g_about.y,
                                      ABOUT_W, ABOUT_H, 0, 0,
                                      rgb(0x10, 0x28, 0x70));
    g_about_gc = g_about_win != None ? XCreateGC(dpy, g_about_win, 0, 0) : None;
    if (g_menu_gc == None || g_about_gc == None) {
        printf("WNKA-PANEL-FAIL popups\n");
        return 1;
    }
    XWnkSetOverrideRedirect(dpy, g_menu_win, True);
    XWnkSetOverrideRedirect(dpy, g_about_win, True);
    XUnmapWindow(dpy, g_menu_win);
    XUnmapWindow(dpy, g_about_win);

    /* HELLO is sent only after every override-redirect window exists. */
    WnkPanelMsg hello;
    memset(&hello, 0, sizeof(hello));
    hello.magic = WNK_PANEL_MAGIC;
    hello.type = WNK_PANEL_HELLO;
    hello.a = g_bar;
    hello.b = (int32_t)g_menu_win;
    hello.c = (int32_t)g_about_win;
    hello.d = (uint32_t)PANEL_HEIGHT;
    if (!wnk_panel_send(g_ipc, &hello)) {
        printf("WNKA-PANEL-FAIL hello\n");
        return 1;
    }
    draw_panel(dpy, 0, 0);
    printf("WNKA-PANEL-READY bar=%lu panel_y=%d\n",
           (unsigned long)g_bar, g_panel_y);
    fflush(stdout);

    struct pollfd fds[2];
    fds[0].fd = g_ipc;
    fds[0].events = POLLIN;
    fds[1].fd = XConnectionNumber(dpy);
    fds[1].events = POLLIN;

    for (;;) {
        update_clock(dpy);
        int ready = poll(fds, 2, 1000);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            WnkPanelMsg msg;
            int got = wnk_panel_recv(g_ipc, &msg);
            if (got == 0) break;
            if (got < 0) continue;
            if (msg.type == WNK_PANEL_DISMISS) {
                dismiss_popups(dpy);
            } else if (msg.type == WNK_PANEL_BUTTON_PRESS ||
                       msg.type == WNK_PANEL_BUTTON_RELEASE ||
                       msg.type == WNK_PANEL_MOTION) {
                handle_ipc_pointer(dpy, &msg);
            }
        }
        /* Expose events redraw our override-redirect surfaces; the X socket
         * otherwise only carries replies to our own requests. */
        while (XPending(dpy) > 0) {
            XEvent ev;
            if (XNextEvent(dpy, &ev) != 0) goto done;
            if (ev.type == Expose) {
                if (ev.xexpose.window == g_bar) draw_panel(dpy, 0, 0);
                else if (ev.xexpose.window == g_menu_win) draw_menu(dpy);
                else if (ev.xexpose.window == g_about_win) draw_about(dpy);
            }
        }
        if (fds[1].revents & (POLLHUP | POLLERR)) break;
    }
done:
    XCloseDisplay(dpy);
    return 0;
}
