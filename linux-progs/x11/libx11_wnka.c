/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Xlib-compatible client for the WnkaOS X11 server.
 *
 * This is a genuine X11 client: XOpenDisplay() opens the abstract AF_UNIX
 * socket, performs the standard connection setup handshake, and every drawing
 * call below encodes an ordinary X11 request.  XFlush()/XSync() send the
 * request buffer and wait for a server round-trip so pixel reads are
 * deterministic, while events (Expose, KeyPress) arrive through the same
 * connection.
 *
 * The X server owns the framebuffer.  The client keeps a read-only mapping of
 * it purely for the two WnkaOS extension helpers (XWnkReadScreenPixel and the
 * close-key handshake); it never draws into it directly. */
#include <X11/Xlib.h>

#include "x11_proto.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_EVENTS 256
#define IO_CAPACITY 65536
#define REPLY_CAPACITY (1u << 20)

typedef struct {
    XEvent event;
    unsigned char raw;
} QueuedEvent;

struct _XDisplay {
    int open;
    int fd;
    int eof;
    WnkFbInfo fb;
    uint32_t *screen;
    int width;
    int height;
    int stride;
    uint32_t base;
    uint32_t mask;
    uint32_t next_id;
    uint32_t root;
    unsigned char out[IO_CAPACITY];
    size_t out_len;
    unsigned char in[IO_CAPACITY];
    size_t in_len;
    unsigned char *reply;
    size_t reply_len;
    int got_reply;
    QueuedEvent events[MAX_EVENTS];
    unsigned event_head;
    unsigned event_count;
};

static Display g_display;
static pid_t g_server_pid;

/* --- low-level socket helpers ------------------------------------------- */

static int flush_out(Display *display) {
    size_t offset = 0;
    while (offset < display->out_len) {
        ssize_t written = write(display->fd, display->out + offset,
                                display->out_len - offset);
        if (written <= 0) {
            display->open = 0;
            display->out_len = 0;
            return 0;
        }
        offset += (size_t)written;
    }
    display->out_len = 0;
    return 1;
}

static unsigned char *request_start(Display *display, unsigned opcode,
                                    unsigned data, size_t size) {
    if ((size & 3u) != 0 || size < 4 || size > sizeof(display->out)) {
        return NULL;
    }
    if (display->out_len + size > sizeof(display->out)) {
        if (!flush_out(display)) return NULL;
    }
    unsigned char *request = display->out + display->out_len;
    memset(request, 0, size);
    request[0] = (unsigned char)opcode;
    request[1] = (unsigned char)data;
    wnk_put16(request + 2, (unsigned)(size / 4));
    display->out_len += size;
    return request;
}

static int read_more(Display *display, int block) {
    if (display->in_len >= sizeof(display->in)) return 1;
    struct pollfd input;
    input.fd = display->fd;
    input.events = POLLIN;
    input.revents = 0;
    int ready = poll(&input, 1, block ? -1 : 0);
    if (ready < 0) return 0;
    if (ready == 0) return 0;
    ssize_t got = read(display->fd, display->in + display->in_len,
                       sizeof(display->in) - display->in_len);
    if (got <= 0) {
        display->eof = 1;
        return -1;
    }
    display->in_len += (size_t)got;
    return 1;
}

static void queue_event(Display *display, const unsigned char *raw) {
    if (display->event_count >= MAX_EVENTS) return;
    unsigned index = (display->event_head + display->event_count) % MAX_EVENTS;
    QueuedEvent *queued = &display->events[index];
    memset(queued, 0, sizeof(*queued));
    XEvent *event = &queued->event;
    event->type = raw[0];

    if (event->type == Expose) {
        event->xexpose.serial = wnk_get16(raw + 2);
        event->xexpose.send_event = False;
        event->xexpose.display = display;
        event->xexpose.window = wnk_get32(raw + 4);
        event->xexpose.x = (int)(int16_t)wnk_get16(raw + 8);
        event->xexpose.y = (int)(int16_t)wnk_get16(raw + 10);
        event->xexpose.width = (int)wnk_get16(raw + 12);
        event->xexpose.height = (int)wnk_get16(raw + 14);
        event->xexpose.count = (int)wnk_get16(raw + 16);
    } else if (event->type == KeyPress || event->type == KeyRelease) {
        event->xkey.serial = wnk_get16(raw + 2);
        event->xkey.send_event = False;
        event->xkey.display = display;
        event->xkey.time = wnk_get32(raw + 4);
        event->xkey.root = wnk_get32(raw + 8);
        event->xkey.window = wnk_get32(raw + 12);
        event->xkey.subwindow = wnk_get32(raw + 16);
        event->xkey.x_root = (int)(int16_t)wnk_get16(raw + 20);
        event->xkey.y_root = (int)(int16_t)wnk_get16(raw + 22);
        event->xkey.x = (int)(int16_t)wnk_get16(raw + 24);
        event->xkey.y = (int)(int16_t)wnk_get16(raw + 26);
        event->xkey.state = wnk_get16(raw + 28);
        event->xkey.keycode = raw[1];
        event->xkey.same_screen = raw[30] ? True : False;
        unsigned char byte = wnk_byte_for_keycode(raw[1]);
        if ((event->xkey.state & ControlMask) != 0) {
            /* Ctrl+letter produces the corresponding control byte, as a real
             * terminal/Xlib client expects (Ctrl+C -> 0x03). */
            if (byte >= 'a' && byte <= 'z') {
                byte = (unsigned char)(byte - 'a' + 1);
            } else if (byte >= 'A' && byte <= 'Z') {
                byte = (unsigned char)(byte - 'A' + 1);
            }
        }
        queued->raw = byte;
    } else if (event->type == ButtonPress || event->type == ButtonRelease) {
        event->xbutton.serial = wnk_get16(raw + 2);
        event->xbutton.send_event = False;
        event->xbutton.display = display;
        event->xbutton.time = wnk_get32(raw + 4);
        event->xbutton.root = wnk_get32(raw + 8);
        event->xbutton.window = wnk_get32(raw + 12);
        event->xbutton.subwindow = wnk_get32(raw + 16);
        event->xbutton.x_root = (int)(int16_t)wnk_get16(raw + 20);
        event->xbutton.y_root = (int)(int16_t)wnk_get16(raw + 22);
        event->xbutton.x = (int)(int16_t)wnk_get16(raw + 24);
        event->xbutton.y = (int)(int16_t)wnk_get16(raw + 26);
        event->xbutton.state = wnk_get16(raw + 28);
        event->xbutton.button = raw[1];
        event->xbutton.same_screen = raw[30] ? True : False;
        queued->raw = 0;
    } else if (event->type == MotionNotify) {
        /* XButtonEvent and XMotionEvent share the same layout up to and
         * including x_root/y_root, which is what tinywm relies on. */
        event->xmotion.serial = wnk_get16(raw + 2);
        event->xmotion.send_event = False;
        event->xmotion.display = display;
        event->xmotion.time = wnk_get32(raw + 4);
        event->xmotion.root = wnk_get32(raw + 8);
        event->xmotion.window = wnk_get32(raw + 12);
        event->xmotion.subwindow = wnk_get32(raw + 16);
        event->xmotion.x_root = (int)(int16_t)wnk_get16(raw + 20);
        event->xmotion.y_root = (int)(int16_t)wnk_get16(raw + 22);
        event->xmotion.x = (int)(int16_t)wnk_get16(raw + 24);
        event->xmotion.y = (int)(int16_t)wnk_get16(raw + 26);
        event->xmotion.state = wnk_get16(raw + 28);
        event->xmotion.is_hint = (char)raw[1];
        event->xmotion.same_screen = raw[30] ? True : False;
        queued->raw = 0;
    } else {
        event->xany.serial = wnk_get16(raw + 2);
        event->xany.send_event = False;
        event->xany.display = display;
        event->xany.window = wnk_get32(raw + 4);
        queued->raw = 0;
    }
    ++display->event_count;
}

static void parse_messages(Display *display) {
    size_t offset = 0;
    while (display->in_len - offset >= 32) {
        const unsigned char *message = display->in + offset;
        unsigned type = message[0];
        size_t total = 32;
        if (type == 1) {
            /* Replies put the sequence number at +2 and the additional
             * length in 4-byte units at +4.  (Events and errors are fixed
             * 32-byte messages.) */
            unsigned length = wnk_get32(message + 4);
            total = 32 + (size_t)length * 4;
        }
        if (display->in_len - offset < total) break;
        if (type == 1) {
            if (total <= REPLY_CAPACITY) {
                unsigned char *next =
                    (unsigned char *)realloc(display->reply, total);
                if (next != NULL) {
                    memcpy(next, message, total);
                    display->reply = next;
                    display->reply_len = total;
                    display->got_reply = 1;
                }
            }
        } else if (type != 0) {
            queue_event(display, message);
        }
        offset += total;
    }
    if (offset != 0) {
        memmove(display->in, display->in + offset, display->in_len - offset);
        display->in_len -= offset;
    }
}

static unsigned char *wait_reply(Display *display) {
    display->got_reply = 0;
    for (;;) {
        parse_messages(display);
        if (display->got_reply) return display->reply;
        if (display->eof || !display->open) return NULL;
        if (read_more(display, 1) < 0) return NULL;
    }
}

static int sync_display(Display *display) {
    if (display == NULL || !display->open) return 0;
    if (request_start(display, X11_GetInputFocus, 0, 4) == NULL) return 0;
    if (!flush_out(display)) return 0;
    return wait_reply(display) != NULL;
}

static int pump_events(Display *display, int block) {
    parse_messages(display);
    if (display->event_count != 0) return (int)display->event_count;
    for (;;) {
        int status = read_more(display, block);
        if (status < 0) {
            display->eof = 1;
            return 0;
        }
        if (status == 0) {
            if (!block) return 0;
            continue;
        }
        parse_messages(display);
        if (display->event_count != 0) return (int)display->event_count;
        if (!block) return 0;
    }
}

static int read_exact(int fd, void *destination, size_t length) {
    unsigned char *bytes = (unsigned char *)destination;
    size_t offset = 0;
    while (offset < length) {
        ssize_t got = read(fd, bytes + offset, length - offset);
        if (got <= 0) return 0;
        offset += (size_t)got;
    }
    return 1;
}

static int connect_server(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un address;
    socklen_t length = wnk_x11_address(&address, WNK_X11_SOCKET_NAME);
    if (connect(fd, (struct sockaddr *)&address, length) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static pid_t spawn_server(void) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        execl("/bin/xserver", "xserver", (char *)NULL);
        execl("/xserver", "xserver", (char *)NULL);
        execl("/mnt/data/bin/xserver", "xserver", (char *)NULL);
        execl("/programs/xserver", "xserver", (char *)NULL);
        _exit(127);
    }
    g_server_pid = child;
    return child;
}

static uint32_t alloc_id(Display *display) {
    uint32_t id = display->base |
                  ((display->next_id++) & display->mask);
    return id != 0 ? id : (display->base | 1u);
}

/* --- display lifecycle --------------------------------------------------- */

Display *XOpenDisplay(const char *display_name) {
    (void)display_name;
    if (g_display.open) return &g_display;

    memset(&g_display, 0, sizeof(g_display));
    g_display.fd = -1;

    /* Spawn the server before mapping the framebuffer: fork copies the whole
     * address space, and the server maps the framebuffer itself anyway. */
    int fd = connect_server();
    int connect_errno = errno;
    /* Another client may have just spawned the server.  Give it a short
     * window to start listening before adding another /xserver process. */
    for (int attempt = 0; attempt < 20 && fd < 0; ++attempt) {
        usleep(5000);
        fd = connect_server();
        if (fd < 0 && errno != 0) connect_errno = errno;
    }
    if (fd < 0) {
        if (spawn_server() < 0) {
            printf("X11-FAIL spawn-server errno=%d\n", connect_errno);
            return NULL;
        }
        for (int attempt = 0; attempt < 600 && fd < 0; ++attempt) {
            usleep(5000);
            fd = connect_server();
            if (fd < 0 && errno != 0) connect_errno = errno;
        }
    }
    if (fd < 0) {
        printf("X11-FAIL connect errno=%d (xserver path /bin, /, "
               "/mnt/data/bin, /programs)\n", connect_errno);
        return NULL;
    }

    WnkFbInfo info;
    memset(&info, 0, sizeof(info));
    long fb_result = syscall(SYS_FB_INFO, &info);
    if (fb_result != 0) {
        printf("X11-FAIL fb_info result=%ld errno=%d\n", fb_result, errno);
        close(fd);
        return NULL;
    }
    uintptr_t screen = 0;
    long map_result = syscall(SYS_FB_MAP, &screen);
    if (map_result <= 0 || screen == 0) {
        printf("X11-FAIL fb_map result=%ld addr=%lu errno=%d\n",
               map_result, (unsigned long)screen, errno);
        close(fd);
        return NULL;
    }
    g_display.fb = info;
    g_display.screen = (uint32_t *)screen;
    g_display.width = (int)info.width;
    g_display.height = (int)info.height;
    g_display.stride = (int)info.stride;

    unsigned char setup[12];
    memset(setup, 0, sizeof(setup));
    setup[0] = 'l';
    wnk_put16(setup + 2, WNK_X11_PROTOCOL_MAJOR);
    wnk_put16(setup + 4, WNK_X11_PROTOCOL_MINOR);
    if (write(fd, setup, sizeof(setup)) != (ssize_t)sizeof(setup)) {
        printf("X11-FAIL setup-write errno=%d\n", errno);
        close(fd);
        return NULL;
    }

    unsigned char header[40];
    if (!read_exact(fd, header, sizeof(header)) || header[0] != 1) {
        printf("X11-FAIL setup-reply header0=%u errno=%d\n",
               (unsigned)header[0], errno);
        close(fd);
        return NULL;
    }
    unsigned additional = wnk_get16(header + 6);
    unsigned vendor_length = wnk_get16(header + 24);
    unsigned format_count = header[29];
    g_display.base = wnk_get32(header + 12);
    g_display.mask = wnk_get32(header + 16);

    size_t bytes = (size_t)additional * 4;
    unsigned char *extra = bytes != 0
        ? (unsigned char *)malloc(bytes) : (unsigned char *)NULL;
    if (bytes != 0 && (extra == NULL ||
                       !read_exact(fd, extra, bytes))) {
        free(extra);
        close(fd);
        return NULL;
    }
    size_t offset = (size_t)((vendor_length + 3) & ~3u) +
                    (size_t)format_count * 8;
    if (offset + 40 <= bytes) {
        g_display.root = wnk_get32(extra + offset);
        unsigned width = wnk_get16(extra + offset + 20);
        unsigned height = wnk_get16(extra + offset + 22);
        if (width != 0) g_display.width = (int)width;
        if (height != 0) g_display.height = (int)height;
    } else {
        g_display.root = WNK_X11_ROOT_ID;
    }
    free(extra);

    if (g_display.width <= 0 || g_display.height <= 0) {
        close(fd);
        return NULL;
    }
    g_display.fd = fd;
    g_display.open = 1;
    g_display.next_id = 1;
    g_display.eof = 0;
    return &g_display;
}

int XCloseDisplay(Display *display) {
    if (display == NULL || !display->open) return 0;
    (void)flush_out(display);
    (void)shutdown(display->fd, 1); /* SHUT_WR: the server sees EOF and restores
                                     * the console before closing its side. */
    unsigned char sink[256];
    while (read(display->fd, sink, sizeof(sink)) > 0) {
    }
    close(display->fd);
    if (g_server_pid > 0) {
        /* The server exits as soon as it sees our SHUT_WR and closes the
         * socket; reap it so an X session does not leave a zombie task. */
        (void)waitpid(g_server_pid, NULL, 0);
        g_server_pid = 0;
    }
    display->fd = -1;
    display->open = 0;
    free(display->reply);
    display->reply = NULL;
    display->reply_len = 0;
    return 1;
}

int XDisplayWidth(Display *display, int screen_number) {
    (void)screen_number;
    return display != NULL ? display->width : 0;
}

int XDisplayHeight(Display *display, int screen_number) {
    (void)screen_number;
    return display != NULL ? display->height : 0;
}

int XDefaultDepth(Display *display, int screen_number) {
    (void)display;
    (void)screen_number;
    return 32;
}

unsigned long XWhitePixel(Display *display, int screen_number) {
    (void)display;
    (void)screen_number;
    return 0xffffffUL;
}

unsigned long XBlackPixel(Display *display, int screen_number) {
    (void)display;
    (void)screen_number;
    return 0x000000UL;
}

Window XDefaultRootWindow(Display *display) {
    return display != NULL && display->open ? display->root : None;
}

Window XRootWindow(Display *display, int screen_number) {
    (void)screen_number;
    return XDefaultRootWindow(display);
}

/* --- windows ------------------------------------------------------------- */

Window XCreateSimpleWindow(Display *display, Window parent, int x, int y,
                           unsigned int width, unsigned int height,
                           unsigned int border_width,
                           unsigned long background,
                           unsigned long border) {
    if (display == NULL || !display->open || width == 0 || height == 0) {
        return None;
    }
    unsigned char *request = request_start(display, X11_CreateWindow, 0, 40);
    if (request == NULL) return None;
    uint32_t id = alloc_id(display);
    wnk_put32(request + 4, id);
    wnk_put32(request + 8, parent);
    wnk_put16(request + 12, (unsigned)(x & 0xffff));
    wnk_put16(request + 14, (unsigned)(y & 0xffff));
    wnk_put16(request + 16, width);
    wnk_put16(request + 18, height);
    wnk_put16(request + 20, border_width);
    wnk_put16(request + 22, 1); /* InputOutput class */
    wnk_put32(request + 24, 0); /* CopyFromParent visual */
    wnk_put32(request + 28, X11_CWBackPixel | X11_CWBorderPixel);
    wnk_put32(request + 32, (uint32_t)(background & 0x00ffffffUL));
    wnk_put32(request + 36, (uint32_t)(border & 0x00ffffffUL));
    return id;
}

int XMapWindow(Display *display, Window window) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_MapWindow, 0, 8);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    return 1;
}

int XUnmapWindow(Display *display, Window window) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_UnmapWindow, 0, 8);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    return 1;
}

int XDestroyWindow(Display *display, Window window) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_DestroyWindow, 0, 8);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    return 1;
}

static int configure_window(Display *display, Window window, uint32_t mask,
                            const int32_t *values, unsigned count) {
    size_t size = 12 + (size_t)count * 4;
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_ConfigureWindow, 0,
                                           size);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    wnk_put16(request + 8, mask);
    for (unsigned i = 0; i < count; ++i) {
        wnk_put32(request + 12 + (size_t)i * 4, (uint32_t)values[i]);
    }
    return 1;
}

int XMoveWindow(Display *display, Window window, int x, int y) {
    int32_t values[2] = {(int32_t)x, (int32_t)y};
    return configure_window(display, window, X11_CWX | X11_CWY, values, 2);
}

int XResizeWindow(Display *display, Window window,
                  unsigned int width, unsigned int height) {
    int32_t values[2] = {(int32_t)width, (int32_t)height};
    return configure_window(display, window,
                            X11_CWWidth | X11_CWHeight, values, 2);
}

int XRaiseWindow(Display *display, Window window) {
    int32_t values[1] = {X11_StackAbove};
    return configure_window(display, window, X11_CWStackMode, values, 1);
}

int XLowerWindow(Display *display, Window window) {
    int32_t values[1] = {X11_StackBelow};
    return configure_window(display, window, X11_CWStackMode, values, 1);
}

int XMapRaised(Display *display, Window window) {
    if (!XMapWindow(display, window)) return 0;
    return XRaiseWindow(display, window);
}

int XClearWindow(Display *display, Window window) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_ClearArea, 0, 16);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    return 1;
}

int XClearArea(Display *display, Window window, int x, int y,
               unsigned int width, unsigned int height, Bool exposures) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_ClearArea,
                                           exposures ? 1u : 0u, 16);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    wnk_put16(request + 8, (unsigned)(x & 0xffff));
    wnk_put16(request + 10, (unsigned)(y & 0xffff));
    wnk_put16(request + 12, width);
    wnk_put16(request + 14, height);
    return 1;
}

int XMoveResizeWindow(Display *display, Window window, int x, int y,
                      unsigned int width, unsigned int height) {
    int32_t values[4] = {(int32_t)x, (int32_t)y,
                         (int32_t)width, (int32_t)height};
    return configure_window(display, window,
                            X11_CWX | X11_CWY | X11_CWWidth | X11_CWHeight,
                            values, 4);
}

int XSelectInput(Display *display, Window window, long event_mask) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display,
                                           X11_ChangeWindowAttributes, 0, 16);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    wnk_put32(request + 8, X11_CWEventMask);
    wnk_put32(request + 12, (uint32_t)event_mask);
    return 1;
}

int XGrabButton(Display *display, unsigned int button, unsigned int modifiers,
                Window grab_window, Bool owner_events, unsigned int event_mask,
                int pointer_mode, int keyboard_mode, Window confine_to,
                unsigned long cursor) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_GrabButton,
                                           owner_events ? 1u : 0u, 24);
    if (request == NULL) return 0;
    wnk_put32(request + 4, grab_window);
    wnk_put16(request + 8, event_mask);
    request[10] = (unsigned char)pointer_mode;
    request[11] = (unsigned char)keyboard_mode;
    wnk_put32(request + 12, confine_to);
    wnk_put32(request + 16, (uint32_t)cursor);
    request[20] = (unsigned char)button;
    wnk_put16(request + 22, modifiers);
    return 1;
}

int XUngrabButton(Display *display, unsigned int button,
                  unsigned int modifiers, Window grab_window) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_UngrabButton,
                                           button, 12);
    if (request == NULL) return 0;
    wnk_put32(request + 4, grab_window);
    wnk_put16(request + 8, modifiers);
    return 1;
}

int XGrabKey(Display *display, int keycode, unsigned int modifiers,
             Window grab_window, Bool owner_events, int pointer_mode,
             int keyboard_mode) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_GrabKey,
                                           owner_events ? 1u : 0u, 16);
    if (request == NULL) return 0;
    wnk_put32(request + 4, grab_window);
    wnk_put16(request + 8, modifiers);
    request[10] = (unsigned char)keycode;
    request[11] = (unsigned char)pointer_mode;
    request[12] = (unsigned char)keyboard_mode;
    return 1;
}

int XUngrabKey(Display *display, int keycode, unsigned int modifiers,
               Window grab_window) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_UngrabKey, 0, 16);
    if (request == NULL) return 0;
    wnk_put32(request + 4, grab_window);
    wnk_put16(request + 8, modifiers);
    request[10] = (unsigned char)keycode;
    return 1;
}

int XGetWindowAttributes(Display *display, Window window,
                         XWindowAttributes *attributes) {
    if (display == NULL || !display->open || attributes == NULL) return 0;
    memset(attributes, 0, sizeof(*attributes));
    unsigned char *request = request_start(display, X11_GetWindowAttributes,
                                           0, 8);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    if (!flush_out(display)) return 0;
    unsigned char *reply = wait_reply(display);
    if (reply == NULL || reply[0] != 1 || display->reply_len < 44) return 0;
    attributes->class = (int)wnk_get16(reply + 12);
    attributes->bit_gravity = reply[14];
    attributes->win_gravity = reply[15];
    attributes->backing_planes = wnk_get32(reply + 16);
    attributes->backing_pixel = wnk_get32(reply + 20);
    attributes->save_under = reply[24] ? True : False;
    attributes->map_installed = reply[25] ? True : False;
    attributes->map_state = reply[26];
    attributes->override_redirect = reply[27] ? True : False;
    attributes->colormap = wnk_get32(reply + 28);
    attributes->all_event_masks = (long)wnk_get32(reply + 32);
    attributes->your_event_mask = (long)wnk_get32(reply + 36);
    attributes->do_not_propagate_mask = (long)wnk_get32(reply + 40);

    /* Xlib fills the geometry fields from GetGeometry; the
     * GetWindowAttributes reply does not carry them. */
    request = request_start(display, X11_GetGeometry, 0, 8);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    if (!flush_out(display)) return 0;
    reply = wait_reply(display);
    if (reply == NULL || reply[0] != 1 || display->reply_len < 24) return 0;
    attributes->depth = reply[1];
    attributes->root = wnk_get32(reply + 8);
    attributes->x = (int)(int16_t)wnk_get16(reply + 12);
    attributes->y = (int)(int16_t)wnk_get16(reply + 14);
    attributes->width = (int)wnk_get16(reply + 16);
    attributes->height = (int)wnk_get16(reply + 18);
    attributes->border_width = (int)wnk_get16(reply + 20);
    return 1;
}

KeySym XStringToKeysym(const char *name) {
    if (name == NULL) return 0;
    if (name[0] == 'F' && name[1] >= '1' && name[1] <= '9') {
        if (name[2] == '\0') return XK_F1 + (KeySym)(name[1] - '1');
        if (name[1] == '1' && name[2] >= '0' && name[2] <= '2' &&
            name[3] == '\0') {
            return XK_F1 + 9u + (KeySym)(name[2] - '0');
        }
    }
    if (strcmp(name, "Escape") == 0) return XK_Escape;
    if (strcmp(name, "Return") == 0) return XK_Return;
    if (strcmp(name, "Tab") == 0) return XK_Tab;
    if (strcmp(name, "BackSpace") == 0) return XK_BackSpace;
    if (strcmp(name, "space") == 0) return ' ';
    if (name[0] != '\0' && name[1] == '\0') return (KeySym)(unsigned char)name[0];
    return 0;
}

KeyCode XKeysymToKeycode(Display *display, KeySym keysym) {
    (void)display;
    if (keysym >= XK_F1 && keysym <= XK_F12) {
        return (KeyCode)(67u + (unsigned)(keysym - XK_F1));
    }
    if (keysym == XK_Escape) return 9;
    if (keysym == XK_Return) return 36;
    if (keysym == XK_Tab) return 23;
    if (keysym == XK_BackSpace) return 22;
    if (keysym == ' ') return 65;
    if (keysym >= 0x20 && keysym <= 0x7e) {
        return (KeyCode)((unsigned)keysym + 8u);
    }
    return 0;
}

/* --- graphics contexts --------------------------------------------------- */

GC XCreateGC(Display *display, Drawable drawable, unsigned long valuemask,
             const XGCValues *values) {
    if (display == NULL || !display->open) return None;
    uint32_t mask = 0;
    uint32_t data[2] = {0, 0};
    unsigned count = 0;
    if (values != NULL) {
        if ((valuemask & GCForeground) != 0) {
            mask |= X11_GCForeground;
            data[count++] = (uint32_t)(values->foreground & 0x00ffffffUL);
        }
        if ((valuemask & GCBackground) != 0) {
            mask |= X11_GCBackground;
            data[count++] = (uint32_t)(values->background & 0x00ffffffUL);
        }
    }
    unsigned char *request = request_start(display, X11_CreateGC, 0,
                                           16 + (size_t)count * 4);
    if (request == NULL) return None;
    uint32_t id = alloc_id(display);
    wnk_put32(request + 4, id);
    wnk_put32(request + 8, drawable);
    wnk_put32(request + 12, mask);
    for (unsigned i = 0; i < count; ++i) {
        wnk_put32(request + 16 + (size_t)i * 4, data[i]);
    }
    return id;
}

int XFreeGC(Display *display, GC gc) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_FreeGC, 0, 8);
    if (request == NULL) return 0;
    wnk_put32(request + 4, gc);
    return 1;
}

static int change_gc(Display *display, GC gc, uint32_t mask,
                     unsigned long value) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_ChangeGC, 0, 16);
    if (request == NULL) return 0;
    wnk_put32(request + 4, gc);
    wnk_put32(request + 8, mask);
    wnk_put32(request + 12, (uint32_t)(value & 0x00ffffffUL));
    return 1;
}

int XSetForeground(Display *display, GC gc, unsigned long foreground) {
    return change_gc(display, gc, X11_GCForeground, foreground);
}

int XSetBackground(Display *display, GC gc, unsigned long background) {
    return change_gc(display, gc, X11_GCBackground, background);
}

/* --- drawing ------------------------------------------------------------- */

int XFillRectangle(Display *display, Drawable drawable, GC gc,
                   int x, int y, unsigned int width, unsigned int height) {
    if (display == NULL || !display->open || width == 0 || height == 0) {
        return 0;
    }
    unsigned char *request =
        request_start(display, X11_PolyFillRectangle, 0, 20);
    if (request == NULL) return 0;
    wnk_put32(request + 4, drawable);
    wnk_put32(request + 8, gc);
    wnk_put16(request + 12, (unsigned)(x & 0xffff));
    wnk_put16(request + 14, (unsigned)(y & 0xffff));
    wnk_put16(request + 16, width);
    wnk_put16(request + 18, height);
    return 1;
}

int XDrawRectangle(Display *display, Drawable drawable, GC gc,
                   int x, int y, unsigned int width, unsigned int height) {
    if (display == NULL || !display->open || width == 0 || height == 0) {
        return 0;
    }
    unsigned char *request =
        request_start(display, X11_PolyRectangle, 0, 20);
    if (request == NULL) return 0;
    wnk_put32(request + 4, drawable);
    wnk_put32(request + 8, gc);
    wnk_put16(request + 12, (unsigned)(x & 0xffff));
    wnk_put16(request + 14, (unsigned)(y & 0xffff));
    wnk_put16(request + 16, width);
    wnk_put16(request + 18, height);
    return 1;
}

int XDrawLine(Display *display, Drawable drawable, GC gc,
              int x1, int y1, int x2, int y2) {
    if (display == NULL || !display->open) return 0;
    unsigned char *request = request_start(display, X11_PolyLine, 0, 20);
    if (request == NULL) return 0;
    wnk_put32(request + 4, drawable);
    wnk_put32(request + 8, gc);
    wnk_put16(request + 12, (unsigned)(x1 & 0xffff));
    wnk_put16(request + 14, (unsigned)(y1 & 0xffff));
    wnk_put16(request + 16, (unsigned)(x2 & 0xffff));
    wnk_put16(request + 18, (unsigned)(y2 & 0xffff));
    return 1;
}

int XDrawString(Display *display, Drawable drawable, GC gc,
                int x, int y, const char *string, int length) {
    if (display == NULL || !display->open || string == NULL || length < 0 ||
        length > 255) {
        return 0;
    }
    size_t padded = ((size_t)length + 3u) & ~(size_t)3u;
    unsigned char *request =
        request_start(display, X11_ImageText8, (unsigned)length, 16 + padded);
    if (request == NULL) return 0;
    wnk_put32(request + 4, drawable);
    wnk_put32(request + 8, gc);
    wnk_put16(request + 12, (unsigned)(x & 0xffff));
    wnk_put16(request + 14, (unsigned)(y & 0xffff));
    memcpy(request + 16, string, (size_t)length);
    return 1;
}

int XWnkDrawText8(Display *display, Drawable drawable, GC gc,
                  int x, int y, const char *string, int length) {
    if (display == NULL || !display->open || string == NULL || length < 0 ||
        length > 255) {
        return 0;
    }
    size_t padded = ((size_t)length + 3u) & ~(size_t)3u;
    unsigned char *request =
        request_start(display, X11_WnkImageText8, (unsigned)length,
                      16 + padded);
    if (request == NULL) return 0;
    wnk_put32(request + 4, drawable);
    wnk_put32(request + 8, gc);
    wnk_put16(request + 12, (unsigned)(x & 0xffff));
    wnk_put16(request + 14, (unsigned)(y & 0xffff));
    memcpy(request + 16, string, (size_t)length);
    return 1;
}

int XConnectionNumber(Display *display) {
    return display != NULL && display->open ? display->fd : -1;
}

int XWnkSetOverrideRedirect(Display *display, Window window,
                            Bool override_redirect) {
    if (display == NULL || !display->open || window == None) return 0;
    unsigned char *request = request_start(display, X11_ChangeWindowAttributes,
                                           0, 16);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    wnk_put32(request + 8, X11_CWOverrideRedirect);
    wnk_put32(request + 12, override_redirect ? 1u : 0u);
    return 1;
}

int XWnkSetWindowTitle(Display *display, Window window, const char *title) {
    if (display == NULL || !display->open || title == NULL) return 0;
    size_t length = strlen(title);
    if (length > 31) length = 31;
    size_t padded = (length + 3u) & ~(size_t)3u;
    unsigned char *request =
        request_start(display, X11_WnkSetTitle, 0, 12 + padded);
    if (request == NULL) return 0;
    wnk_put32(request + 4, window);
    request[8] = (unsigned char)length;
    memcpy(request + 12, title, length);
    return 1;
}

int XCopyArea(Display *display, Drawable src, Drawable dest, GC gc,
              int src_x, int src_y, unsigned int width, unsigned int height,
              int dest_x, int dest_y) {
    if (display == NULL || !display->open || width == 0 || height == 0) {
        return 0;
    }
    unsigned char *request = request_start(display, X11_CopyArea, 0, 28);
    if (request == NULL) return 0;
    wnk_put32(request + 4, src);
    wnk_put32(request + 8, dest);
    wnk_put32(request + 12, gc);
    wnk_put16(request + 16, (unsigned)(src_x & 0xffff));
    wnk_put16(request + 18, (unsigned)(src_y & 0xffff));
    wnk_put16(request + 20, (unsigned)(dest_x & 0xffff));
    wnk_put16(request + 22, (unsigned)(dest_y & 0xffff));
    wnk_put16(request + 24, width);
    wnk_put16(request + 26, height);
    return 1;
}

/* --- images -------------------------------------------------------------- */

XImage *XCreateImage(Display *display, Visual *visual, unsigned int depth,
                     int format, int xoffset, char *data,
                     unsigned int width, unsigned int height,
                     int bitmap_pad, int bytes_per_line) {
    (void)display;
    (void)visual;
    if (format != ZPixmap || width == 0 || height == 0) return NULL;
    if (bytes_per_line <= 0) bytes_per_line = (int)width * 4;
    if (bytes_per_line < (int)width * 4) return NULL;

    XImage *image = (XImage *)calloc(1, sizeof(*image));
    if (image == NULL) return NULL;
    image->width = (int)width;
    image->height = (int)height;
    image->xoffset = xoffset;
    image->format = format;
    image->depth = (int)depth;
    image->bytes_per_line = bytes_per_line;
    image->bits_per_pixel = 32;
    image->bitmap_pad = bitmap_pad;
    image->red_mask = 0x00ff0000UL;
    image->green_mask = 0x0000ff00UL;
    image->blue_mask = 0x000000ffUL;
    if (data == NULL) {
        image->data = (char *)malloc((size_t)bytes_per_line * (size_t)height);
        if (image->data == NULL) {
            free(image);
            return NULL;
        }
        memset(image->data, 0, (size_t)bytes_per_line * (size_t)height);
        image->owns_data = 1;
    } else {
        image->data = data;
        image->owns_data = 0;
    }
    return image;
}

int XDestroyImage(XImage *image) {
    if (image == NULL) return 0;
    if (image->owns_data) free(image->data);
    free(image);
    return 1;
}

XImage *XGetImage(Display *display, Drawable drawable, int x, int y,
                  unsigned int width, unsigned int height,
                  unsigned long plane_mask, int format) {
    if (display == NULL || !display->open || format != ZPixmap ||
        width == 0 || height == 0 || plane_mask == 0) {
        return NULL;
    }
    unsigned char *request = request_start(display, X11_GetImage, 2, 20);
    if (request == NULL) return NULL;
    wnk_put32(request + 4, drawable);
    wnk_put16(request + 8, (unsigned)(x & 0xffff));
    wnk_put16(request + 10, (unsigned)(y & 0xffff));
    wnk_put16(request + 12, width);
    wnk_put16(request + 14, height);
    wnk_put32(request + 16, (uint32_t)plane_mask);
    if (!flush_out(display)) return NULL;
    unsigned char *reply = wait_reply(display);
    size_t bytes = (size_t)width * (size_t)height * 4;
    if (reply == NULL || display->reply_len < 32 + bytes) return NULL;

    XImage *image = XCreateImage(display, NULL, 32, format, 0, NULL,
                                 width, height, 32, (int)width * 4);
    if (image == NULL) return NULL;
    memcpy(image->data, reply + 32, bytes);
    return image;
}

int XPutImage(Display *display, Drawable drawable, GC gc, XImage *image,
              int src_x, int src_y, int dest_x, int dest_y,
              unsigned int width, unsigned int height) {
    if (display == NULL || !display->open || image == NULL ||
        image->data == NULL || image->format != ZPixmap ||
        image->bits_per_pixel != 32 || width == 0 || height == 0) {
        return 0;
    }
    size_t row_bytes = (size_t)width * 4;
    size_t size = 24 + row_bytes * (size_t)height;
    unsigned char *request = request_start(display, X11_PutImage, 2, size);
    if (request == NULL) return 0;
    wnk_put32(request + 4, drawable);
    wnk_put32(request + 8, gc);
    wnk_put16(request + 12, width);
    wnk_put16(request + 14, height);
    wnk_put16(request + 16, (unsigned)(dest_x & 0xffff));
    wnk_put16(request + 18, (unsigned)(dest_y & 0xffff));
    request[20] = 0; /* left pad */
    request[21] = 32; /* depth */
    for (unsigned row = 0; row < height; ++row) {
        int image_y = src_y + (int)row;
        if (image_y < 0 || image_y >= image->height) continue;
        const unsigned char *source =
            (const unsigned char *)image->data +
            (size_t)image_y * (size_t)image->bytes_per_line +
            (size_t)src_x * 4;
        unsigned char *target = request + 24 + (size_t)row * row_bytes;
        memcpy(target, source, row_bytes);
    }
    return 1;
}

/* --- events and flush ---------------------------------------------------- */

int XFlush(Display *display) {
    return sync_display(display);
}

int XSync(Display *display, Bool discard) {
    (void)discard;
    return sync_display(display);
}

int XPending(Display *display) {
    if (display == NULL || !display->open) return 0;
    (void)flush_out(display);
    return pump_events(display, 0);
}

int XNextEvent(Display *display, XEvent *event_return) {
    if (display == NULL || event_return == NULL || !display->open) return 1;
    (void)flush_out(display);
    if (pump_events(display, 1) == 0) return 1;
    *event_return = display->events[display->event_head].event;
    display->event_head = (display->event_head + 1) % MAX_EVENTS;
    --display->event_count;
    return 0;
}

static KeySym keysym_from_keycode(unsigned int keycode) {
    switch (keycode) {
        case 9:  return XK_Escape;
        case 22: return XK_BackSpace;
        case 23: return XK_Tab;
        case 36: return XK_Return;
        case 65: return ' ';
        default:
            if (keycode >= 8u && keycode <= 8u + 0x7eu) {
                return (KeySym)(keycode - 8u);
            }
            return 0;
    }
}

int XLookupString(XKeyEvent *event_struct, char *buffer_return,
                  int bytes_buffer, KeySym *keysym_return, void *status_in_out) {
    (void)status_in_out;
    if (event_struct == NULL) return 0;
    const KeySym sym = keysym_from_keycode(event_struct->keycode);
    if (keysym_return != NULL) *keysym_return = sym;

    char ch = '\0';
    if (sym == XK_Return) ch = '\r';
    else if (sym == XK_Tab) ch = '\t';
    else if (sym == XK_BackSpace) ch = '\b';
    else if (sym != XK_Escape && sym != 0) ch = (char)sym;

    if ((event_struct->state & ControlMask) != 0) {
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 1);
        else if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 1);
    }

    if (buffer_return == NULL || bytes_buffer <= 0 || ch == '\0') return 0;
    buffer_return[0] = ch;
    if (bytes_buffer > 1) buffer_return[1] = '\0';
    return 1;
}

/* --- WnkaOS extension helpers ------------------------------------------- */

int XWnkReadPixel(Display *display, Drawable drawable,
                  int x, int y, unsigned long *pixel) {
    if (display == NULL || !display->open || pixel == NULL ||
        x < 0 || y < 0) {
        return 0;
    }
    unsigned char *request = request_start(display, X11_GetImage, 2, 20);
    if (request == NULL) return 0;
    wnk_put32(request + 4, drawable);
    wnk_put16(request + 8, (unsigned)(x & 0xffff));
    wnk_put16(request + 10, (unsigned)(y & 0xffff));
    wnk_put16(request + 12, 1);
    wnk_put16(request + 14, 1);
    wnk_put32(request + 16, 0xffffffffu);
    if (!flush_out(display)) return 0;
    unsigned char *reply = wait_reply(display);
    if (reply == NULL || display->reply_len < 36) return 0;
    *pixel = wnk_unpack_rgb(display->fb.pixel_format, wnk_get32(reply + 32));
    return 1;
}

int XWnkWaitForClose(Display *display, int *key) {
    if (display == NULL || !display->open || key == NULL) return 0;
    for (;;) {
        if (display->event_count == 0 && pump_events(display, 1) == 0) {
            return 0;
        }
        QueuedEvent *queued = &display->events[display->event_head];
        unsigned char raw = queued->raw;
        int type = queued->event.type;
        display->event_head = (display->event_head + 1) % MAX_EVENTS;
        --display->event_count;
        if (type == KeyPress && (raw == 0x1b || raw == 0x03)) {
            *key = raw;
            return 1;
        }
    }
}

int XWnkReadScreenPixel(Display *display, int x, int y, unsigned long *pixel) {
    if (display == NULL || display->screen == NULL || pixel == NULL ||
        x < 0 || y < 0 || x >= display->width || y >= display->height) {
        return 0;
    }
    const uint32_t raw =
        display->screen[(size_t)y * (size_t)display->stride + (size_t)x];
    *pixel = wnk_unpack_rgb(display->fb.pixel_format, raw);
    return 1;
}
