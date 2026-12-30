/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* IPC between tinywm and its auto-started wnka-panel taskbar.
 *
 * The X server only delivers root passive grabs (Button1 move / Button3
 * resize) to the window manager.  To let the panel own its own buttons and
 * right-click context menu without breaking window dragging, TinyWM spawns the
 * panel with an AF_UNIX SOCK_STREAM socketpair and forwards pointer events
 * destined for the panel/menu (and desktop right-clicks) over this protocol.
 * Fixed 24-byte messages keep both sides simple and allocation-free. */
#ifndef WNK_PANEL_PROTO_H
#define WNK_PANEL_PROTO_H

#include <errno.h>
#include <stdint.h>
#include <unistd.h>

#define WNK_PANEL_MAGIC 0x574E5041u /* "WNPA" */
#define WNK_PANEL_FD_ENV "WNKA_PANEL_FD"

enum {
    WNK_PANEL_HELLO = 1,           /* panel -> WM: register panel/menu windows */
    WNK_PANEL_BUTTON_PRESS = 2,    /* WM -> panel: button, x_root, y_root, child */
    WNK_PANEL_BUTTON_RELEASE = 3,  /* WM -> panel: button, x_root, y_root, child */
    WNK_PANEL_MOTION = 4,          /* WM -> panel: x_root, y_root */
    WNK_PANEL_DISMISS = 5,         /* WM -> panel: click outside panel/menu */
    WNK_PANEL_SPAWN_TERMINAL = 6,  /* panel -> WM: F2 equivalent */
    WNK_PANEL_QUIT = 7             /* panel -> WM: F12 equivalent */
};

typedef struct {
    uint32_t magic;
    uint32_t type;
    uint32_t a;  /* button / bar or popup window id */
    int32_t b;   /* x_root / menu window id */
    int32_t c;   /* y_root / about window id */
    uint32_t d;  /* child window id / panel height */
} WnkPanelMsg;

static inline int wnk_panel_send(int fd, const WnkPanelMsg *msg) {
    const unsigned char *bytes = (const unsigned char *)msg;
    size_t offset = 0;
    while (offset < sizeof(*msg)) {
        ssize_t written = write(fd, bytes + offset, sizeof(*msg) - offset);
        if (written > 0) {
            offset += (size_t)written;
            continue;
        }
        if (written < 0 && errno == EINTR) continue;
        return 0;
    }
    return 1;
}

static inline int wnk_panel_recv(int fd, WnkPanelMsg *msg) {
    unsigned char *bytes = (unsigned char *)msg;
    size_t offset = 0;
    while (offset < sizeof(*msg)) {
        ssize_t got = read(fd, bytes + offset, sizeof(*msg) - offset);
        if (got > 0) {
            offset += (size_t)got;
            continue;
        }
        if (got < 0 && errno == EINTR) continue;
        if (offset == 0) return 0;
        /* Keep the partial message in msg and let the caller retry. */
        return -1;
    }
    return msg->magic == WNK_PANEL_MAGIC ? 1 : 0;
}

#endif /* WNK_PANEL_PROTO_H */
