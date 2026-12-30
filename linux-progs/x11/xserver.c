/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* WnkaOS X11 server with a built-in compositor.
 *
 * The server owns the GOP framebuffer, listens on the abstract AF_UNIX socket
 * "\0wnka-x0" and speaks the real X11 wire protocol (little endian).  Each
 * client window owns an offscreen 32-bit buffer; drawing requests render into
 * that buffer and the compositor paints the mapped window stack (border +
 * contents, z-ordered) to the framebuffer.  Keyboard bytes from the console
 * tty are translated into standard X KeyPress events.
 *
 * Only the subset implemented by the bundled Xlib client is supported, but
 * every message uses the standard X11 framing, so a client that already knows
 * CreateWindow/MapWindow/CreateGC/PolyFillRectangle/GetImage can connect. */
#include "x11_proto.h"
#include "wnk_font8x16.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <termios.h>
#include <unistd.h>

#define MAX_WINDOWS 64
#define MAX_GCS 64
#define MAX_PIXMAPS 16
#define MAX_CLIENTS 32
#define MAX_KEY_GRABS 8
#define MAX_BUTTON_GRABS 8
#define IO_CAPACITY 65536

typedef struct Client Client;

typedef struct {
    int used;
    uint32_t id;
    uint32_t parent;
    int x, y;
    int width, height;
    int border;
    uint32_t background;
    uint32_t border_pixel;
    int mapped;
    int override_redirect;
    uint32_t event_mask;
    char title[32];
    uint32_t *pixels;
    int z;
    Client *owner;
} Window;

typedef struct {
    int used;
    uint32_t id;
    uint32_t foreground;
    uint32_t background;
    int function;
    int line_width;
    Client *owner;
} Gc;

typedef struct {
    int used;
    uint32_t id;
    int width, height;
    uint32_t *pixels;
    Client *owner;
} Pixmap;

typedef struct {
    int used;
    uint32_t window;
    uint32_t modifiers;
    unsigned keycode;
    int owner_events;
} KeyGrab;

typedef struct {
    int used;
    uint32_t window;
    uint32_t modifiers;
    uint32_t event_mask;
    unsigned button;
    int owner_events;
} ButtonGrab;

struct Client {
    int fd;
    int used;
    uint32_t base;
    uint32_t mask;
    uint32_t next_id;
    uint32_t sequence;
    uint32_t focus;
    uint32_t root_event_mask;
    KeyGrab key_grabs[MAX_KEY_GRABS];
    ButtonGrab button_grabs[MAX_BUTTON_GRABS];
    unsigned char in[IO_CAPACITY];
    size_t in_len;
    unsigned char out[IO_CAPACITY];
    size_t out_len;
};

typedef struct {
    uint32_t *pixels;
    int width;
    int height;
    int stride;
    int ok;
} Surface;

static void restore_console(void);
static void window_origin(const Window *window, int *out_x, int *out_y);
static int window_visible(const Window *window);
static int window_decorated(const Window *window);

static Window g_windows[MAX_WINDOWS];
static Gc g_gcs[MAX_GCS];
static Pixmap g_pixmaps[MAX_PIXMAPS];
static Client g_clients[MAX_CLIENTS];

static uint32_t *g_fb;
static uint32_t *g_back;
static int g_fb_width;
static int g_fb_height;
static int g_fb_stride;
static uint32_t g_fb_format;
static int g_client_count;
static int g_had_client;
static int g_z_counter;
static int g_graphics_active;
static int g_tty_raw;
static struct termios g_saved_termios;

/* Pointer state.  The kernel keeps accumulated PS/2 deltas; the server
 * integrates them into absolute screen coordinates and tracks button state.
 * tinywm-style passive grabs receive the resulting X button/motion events. */
static int g_mouse_x;
static int g_mouse_y;
static uint32_t g_mouse_buttons;
static uint32_t g_focus_window = WNK_X11_ROOT_ID;
static Client *g_grab_client;
static ButtonGrab g_grab;
static unsigned g_grab_button;
static unsigned char g_escape[8];
static size_t g_escape_len;

/* Dirty-region compositing.  Window moves used to repaint the whole
 * framebuffer for every MotionNotify, which is far too slow under QEMU TCG.
 * Requests only mark the rectangle they touched; composite() repaints that
 * union once per request batch.  The clip rectangle keeps the existing
 * drawing helpers (title bar gradient, glyphs, borders) inside the region. */
static int g_dirty_active;
static int g_dirty_x0;
static int g_dirty_y0;
static int g_dirty_x1;
static int g_dirty_y1;
static int g_clip_active;
static int g_clip_x0;
static int g_clip_y0;
static int g_clip_x1;
static int g_clip_y1;

static void mark_dirty_rect(int x, int y, int width, int height) {
    if (g_fb == NULL || width <= 0 || height <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + width;
    int y1 = y + height;
    if (x1 > g_fb_width) x1 = g_fb_width;
    if (y1 > g_fb_height) y1 = g_fb_height;
    if (x0 >= x1 || y0 >= y1) return;
    if (!g_dirty_active) {
        g_dirty_active = 1;
        g_dirty_x0 = x0;
        g_dirty_y0 = y0;
        g_dirty_x1 = x1;
        g_dirty_y1 = y1;
        return;
    }
    if (x0 < g_dirty_x0) g_dirty_x0 = x0;
    if (y0 < g_dirty_y0) g_dirty_y0 = y0;
    if (x1 > g_dirty_x1) g_dirty_x1 = x1;
    if (y1 > g_dirty_y1) g_dirty_y1 = y1;
}

static void mark_all_dirty(void) {
    mark_dirty_rect(0, 0, g_fb_width, g_fb_height);
}

/* SSE2 scanline copy. Baseline on x86-64 (v1) and much faster on weak CPUs. */
static inline void fast_copy32(uint32_t *dst, const uint32_t *src, size_t n) {
    size_t i = 0;
    while (i + 16 <= n) {
        __asm__ volatile(
            "movdqu   (%1), %%xmm0\n\t"
            "movdqu 16(%1), %%xmm1\n\t"
            "movdqu 32(%1), %%xmm2\n\t"
            "movdqu 48(%1), %%xmm3\n\t"
            "movdqu %%xmm0,   (%0)\n\t"
            "movdqu %%xmm1, 16(%0)\n\t"
            "movdqu %%xmm2, 32(%0)\n\t"
            "movdqu %%xmm3, 48(%0)\n\t"
            :
            : "r"(dst + i), "r"(src + i)
            : "memory", "xmm0", "xmm1", "xmm2", "xmm3");
        i += 16;
    }
    while (i + 4 <= n) {
        __asm__ volatile(
            "movdqu (%1), %%xmm0\n\t"
            "movdqu %%xmm0, (%0)\n\t"
            :
            : "r"(dst + i), "r"(src + i)
            : "memory", "xmm0");
        i += 4;
    }
    while (i < n) { dst[i] = src[i]; ++i; }
}

static void clip_set(int x0, int y0, int x1, int y1) {
    g_clip_active = 1;
    g_clip_x0 = x0;
    g_clip_y0 = y0;
    g_clip_x1 = x1;
    g_clip_y1 = y1;
}

static void clip_reset(void) {
    g_clip_active = 0;
}

/* --- window decorations and pointer cursor ------------------------------- */

/* Win9x-style title bar drawn by the built-in compositor.  Only top-level
 * windows get one: nested test windows stay undecorated so their geometry
 * matches the X11 wire coordinates exactly. */
#define TITLE_HEIGHT 32
#define CURSOR_WIDTH 12
#define CURSOR_HEIGHT 19

static const char *const g_cursor_shape[CURSOR_HEIGHT] = {
    "1...........",
    "11..........",
    "121.........",
    "1221........",
    "12221.......",
    "122221......",
    "1222221.....",
    "12222221....",
    "122222221...",
    "1222222221..",
    "12222222221.",
    "122222222221",
    "122222211111",
    "122221......",
    "1221.1......",
    "121..1......",
    "11....1.....",
    "1......1....",
    "............",
};

static int g_cursor_drawn;
static int g_cursor_x;
static int g_cursor_y;

/* --- glyphs (same 5x7 font as the client library) ------------------------ */

enum {
    GLYPH_SPACE = 0,
    GLYPH_A, GLYPH_B, GLYPH_C, GLYPH_D, GLYPH_E, GLYPH_F, GLYPH_G,
    GLYPH_H, GLYPH_I, GLYPH_J, GLYPH_K, GLYPH_L, GLYPH_M, GLYPH_N,
    GLYPH_O, GLYPH_P, GLYPH_Q, GLYPH_R, GLYPH_S, GLYPH_T, GLYPH_U,
    GLYPH_V, GLYPH_W, GLYPH_X, GLYPH_Y, GLYPH_Z,
    GLYPH_0, GLYPH_1, GLYPH_2, GLYPH_3, GLYPH_4,
    GLYPH_5, GLYPH_6, GLYPH_7, GLYPH_8, GLYPH_9,
    GLYPH_COLON, GLYPH_DASH, GLYPH_DOT, GLYPH_QUESTION,
    GLYPH_COUNT
};

static const uint8_t g_glyphs[GLYPH_COUNT][7] = {
    [GLYPH_SPACE]     = {0, 0, 0, 0, 0, 0, 0},
    [GLYPH_A]         = {14, 17, 17, 31, 17, 17, 17},
    [GLYPH_B]         = {30, 17, 17, 30, 17, 17, 30},
    [GLYPH_C]         = {14, 17, 16, 16, 16, 17, 14},
    [GLYPH_D]         = {30, 17, 17, 17, 17, 17, 30},
    [GLYPH_E]         = {31, 16, 16, 30, 16, 16, 31},
    [GLYPH_F]         = {31, 16, 16, 30, 16, 16, 16},
    [GLYPH_G]         = {14, 17, 16, 23, 17, 17, 14},
    [GLYPH_H]         = {17, 17, 17, 31, 17, 17, 17},
    [GLYPH_I]         = {31, 4, 4, 4, 4, 4, 31},
    [GLYPH_J]         = {7, 2, 2, 2, 2, 18, 12},
    [GLYPH_K]         = {17, 18, 20, 24, 20, 18, 17},
    [GLYPH_L]         = {16, 16, 16, 16, 16, 16, 31},
    [GLYPH_M]         = {17, 27, 21, 21, 17, 17, 17},
    [GLYPH_N]         = {17, 25, 21, 19, 17, 17, 17},
    [GLYPH_O]         = {14, 17, 17, 17, 17, 17, 14},
    [GLYPH_P]         = {30, 17, 17, 30, 16, 16, 16},
    [GLYPH_Q]         = {14, 17, 17, 17, 21, 18, 13},
    [GLYPH_R]         = {30, 17, 17, 30, 20, 18, 17},
    [GLYPH_S]         = {15, 16, 16, 14, 1, 1, 30},
    [GLYPH_T]         = {31, 4, 4, 4, 4, 4, 4},
    [GLYPH_U]         = {17, 17, 17, 17, 17, 17, 14},
    [GLYPH_V]         = {17, 17, 17, 17, 17, 10, 4},
    [GLYPH_W]         = {17, 17, 17, 21, 21, 27, 17},
    [GLYPH_X]         = {17, 17, 10, 4, 10, 17, 17},
    [GLYPH_Y]         = {17, 17, 10, 4, 4, 4, 4},
    [GLYPH_Z]         = {31, 1, 2, 4, 8, 16, 31},
    [GLYPH_0]         = {14, 17, 19, 21, 25, 17, 14},
    [GLYPH_1]         = {4, 12, 4, 4, 4, 4, 14},
    [GLYPH_2]         = {14, 17, 1, 2, 4, 8, 31},
    [GLYPH_3]         = {30, 1, 1, 14, 1, 1, 30},
    [GLYPH_4]         = {2, 6, 10, 18, 31, 2, 2},
    [GLYPH_5]         = {31, 16, 16, 30, 1, 1, 30},
    [GLYPH_6]         = {14, 16, 16, 30, 17, 17, 14},
    [GLYPH_7]         = {31, 1, 2, 4, 8, 8, 8},
    [GLYPH_8]         = {14, 17, 17, 14, 17, 17, 14},
    [GLYPH_9]         = {14, 17, 17, 15, 1, 1, 14},
    [GLYPH_COLON]     = {0, 4, 4, 0, 4, 4, 0},
    [GLYPH_DASH]      = {0, 0, 0, 31, 0, 0, 0},
    [GLYPH_DOT]       = {0, 0, 0, 0, 0, 4, 4},
    [GLYPH_QUESTION]  = {14, 17, 1, 2, 4, 0, 4},
};

static const uint8_t *glyph_for(char ch) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - ('a' - 'A'));
    if (ch >= 'A' && ch <= 'Z') return g_glyphs[GLYPH_A + (ch - 'A')];
    if (ch >= '0' && ch <= '9') return g_glyphs[GLYPH_0 + (ch - '0')];
    if (ch == ' ') return g_glyphs[GLYPH_SPACE];
    if (ch == ':') return g_glyphs[GLYPH_COLON];
    if (ch == '-') return g_glyphs[GLYPH_DASH];
    if (ch == '.') return g_glyphs[GLYPH_DOT];
    return g_glyphs[GLYPH_QUESTION];
}

/* --- lookups ------------------------------------------------------------- */

static Window *find_window(uint32_t id) {
    if (id == WNK_X11_ROOT_ID) return NULL;
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].id == id) return &g_windows[i];
    }
    return NULL;
}

static Gc *find_gc(uint32_t id) {
    for (int i = 0; i < MAX_GCS; ++i) {
        if (g_gcs[i].used && g_gcs[i].id == id) return &g_gcs[i];
    }
    return NULL;
}

static Pixmap *find_pixmap(uint32_t id) {
    for (int i = 0; i < MAX_PIXMAPS; ++i) {
        if (g_pixmaps[i].used && g_pixmaps[i].id == id) return &g_pixmaps[i];
    }
    return NULL;
}

static Surface surface_for(uint32_t id) {
    Surface surface;
    memset(&surface, 0, sizeof(surface));
    Window *window = find_window(id);
    if (window != NULL && window->pixels != NULL) {
        surface.pixels = window->pixels;
        surface.width = window->width;
        surface.height = window->height;
        surface.stride = window->width;
        surface.ok = 1;
        return surface;
    }
    Pixmap *pixmap = find_pixmap(id);
    if (pixmap != NULL && pixmap->pixels != NULL) {
        surface.pixels = pixmap->pixels;
        surface.width = pixmap->width;
        surface.height = pixmap->height;
        surface.stride = pixmap->width;
        surface.ok = 1;
    }
    return surface;
}

/* --- socket output ------------------------------------------------------- */

static void flush_client(Client *client) {
    size_t offset = 0;
    while (offset < client->out_len) {
        ssize_t written = write(client->fd, client->out + offset,
                                client->out_len - offset);
        if (written <= 0) {
            client->out_len = 0;
            return;
        }
        offset += (size_t)written;
    }
    client->out_len = 0;
}

static void flush_all_clients(void) {
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        if (g_clients[i].used) flush_client(&g_clients[i]);
    }
}

static unsigned char *out_reserve(Client *client, size_t amount) {
    if (client->out_len + amount > sizeof(client->out)) {
        flush_client(client);
        if (client->out_len + amount > sizeof(client->out)) return NULL;
    }
    unsigned char *p = client->out + client->out_len;
    client->out_len += amount;
    memset(p, 0, amount);
    return p;
}

static void emit_event(Client *client, const unsigned char event[32]) {
    unsigned char *p = out_reserve(client, 32);
    if (p != NULL) memcpy(p, event, 32);
}

static void emit_expose(Client *client, uint32_t window, int x, int y,
                        int width, int height) {
    if (client == NULL) return;
    unsigned char event[32];
    memset(event, 0, sizeof(event));
    event[0] = X11_Expose;
    wnk_put16(event + 2, (unsigned)(client->sequence & 0xffffu));
    wnk_put32(event + 4, window);
    wnk_put16(event + 8, (unsigned)(x & 0xffff));
    wnk_put16(event + 10, (unsigned)(y & 0xffff));
    wnk_put16(event + 12, (unsigned)(width & 0xffff));
    wnk_put16(event + 14, (unsigned)(height & 0xffff));
    wnk_put16(event + 16, 0);
    emit_event(client, event);
}

static unsigned char *reply_reserve(Client *client, unsigned char data,
                                    size_t extra_bytes) {
    unsigned char *p = out_reserve(client, 32 + extra_bytes);
    if (p == NULL) return NULL;
    p[0] = 1;
    p[1] = data;
    wnk_put16(p + 2, (unsigned)(client->sequence & 0xffffu));
    wnk_put32(p + 4, (unsigned)(extra_bytes / 4));
    return p;
}

/* --- pointer events ------------------------------------------------------ */

static Window *window_at(int x, int y) {
    Window *best = NULL;
    int best_z = 0;
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        Window *window = &g_windows[i];
        if (!window->used || !window->mapped || !window_visible(window)) {
            continue;
        }
        int origin_x = 0, origin_y = 0;
        window_origin(window, &origin_x, &origin_y);
        int border = window->border;
        int top = origin_y - border -
                  (window_decorated(window) ? TITLE_HEIGHT : 0);
        if (x < origin_x - border || x >= origin_x + window->width + border ||
            y < top || y >= origin_y + window->height + border) {
            continue;
        }
        if (best == NULL || window->z > best_z) {
            best = window;
            best_z = window->z;
        }
    }
    return best;
}

static Client *root_client(void) {
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        if (g_clients[i].used && g_clients[i].root_event_mask != 0) {
            return &g_clients[i];
        }
    }
    return NULL;
}

static void send_pointer_event(Client *client, int type, uint32_t window,
                               uint32_t child, int x_root, int y_root,
                               int x, int y, uint32_t state, unsigned detail) {
    if (client == NULL) return;
    unsigned char event[32];
    memset(event, 0, sizeof(event));
    event[0] = (unsigned char)type;
    event[1] = (unsigned char)detail;
    wnk_put16(event + 2, (unsigned)(client->sequence & 0xffffu));
    wnk_put32(event + 8, WNK_X11_ROOT_ID);
    wnk_put32(event + 12, window);
    wnk_put32(event + 16, child);
    wnk_put16(event + 20, (unsigned)(x_root & 0xffff));
    wnk_put16(event + 22, (unsigned)(y_root & 0xffff));
    wnk_put16(event + 24, (unsigned)(x & 0xffff));
    wnk_put16(event + 26, (unsigned)(y & 0xffff));
    wnk_put16(event + 28, state);
    event[30] = 1; /* same-screen */
    emit_event(client, event);
}

static Client *find_button_grab(unsigned button, unsigned state,
                                ButtonGrab **out) {
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        Client *client = &g_clients[i];
        if (!client->used) continue;
        for (int g = 0; g < MAX_BUTTON_GRABS; ++g) {
            ButtonGrab *grab = &client->button_grabs[g];
            if (!grab->used) continue;
            if (grab->window != WNK_X11_ROOT_ID) continue;
            if (grab->button != X11_ANY_BUTTON && grab->button != button) {
                continue;
            }
            if (grab->modifiers != X11_ANY_MODIFIER &&
                grab->modifiers != (state & 0xffu)) {
                continue;
            }
            *out = grab;
            return client;
        }
    }
    return NULL;
}

static Client *find_key_grab(unsigned keycode, unsigned state, KeyGrab **out) {
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        Client *client = &g_clients[i];
        if (!client->used) continue;
        for (int g = 0; g < MAX_KEY_GRABS; ++g) {
            KeyGrab *grab = &client->key_grabs[g];
            if (!grab->used) continue;
            if (grab->window != WNK_X11_ROOT_ID) continue;
            if (grab->keycode != keycode) continue;
            if (grab->modifiers != X11_ANY_MODIFIER &&
                grab->modifiers != (state & 0xffu)) {
                continue;
            }
            *out = grab;
            return client;
        }
    }
    return NULL;
}

/* --- drawing ------------------------------------------------------------- */

static void fill_surface(Surface surface, uint32_t color,
                         int x, int y, int width, int height) {
    if (!surface.ok || width <= 0 || height <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + width;
    int y1 = y + height;
    if (x1 > surface.width) x1 = surface.width;
    if (y1 > surface.height) y1 = surface.height;
    if (g_clip_active) {
        if (x0 < g_clip_x0) x0 = g_clip_x0;
        if (y0 < g_clip_y0) y0 = g_clip_y0;
        if (x1 > g_clip_x1) x1 = g_clip_x1;
        if (y1 > g_clip_y1) y1 = g_clip_y1;
    }
    if (x0 >= x1 || y0 >= y1) return;
    for (int row = y0; row < y1; ++row) {
        uint32_t *line = surface.pixels + (size_t)row * (size_t)surface.stride;
        for (int column = x0; column < x1; ++column) line[column] = color;
    }
}

static void draw_line(Surface surface, uint32_t color,
                      int x1, int y1, int x2, int y2) {
    int dx = x2 > x1 ? x2 - x1 : x1 - x2;
    int dy = y2 > y1 ? y2 - y1 : y1 - y2;
    int sx = x1 < x2 ? 1 : -1;
    int sy = y1 < y2 ? 1 : -1;
    int error = dx - dy;
    for (;;) {
        fill_surface(surface, color, x1, y1, 1, 1);
        if (x1 == x2 && y1 == y2) break;
        int twice = 2 * error;
        if (twice > -dy) { error -= dy; x1 += sx; }
        if (twice < dx) { error += dx; y1 += sy; }
    }
}

static void draw_string_scaled(Surface surface, uint32_t color,
                               int x, int y, const unsigned char *text,
                               int length, int scale) {
    int cursor = x;
    for (int index = 0; index < length; ++index) {
        const uint8_t *glyph = glyph_for((char)text[index]);
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 5; ++column) {
                if ((glyph[row] & (1u << (4u - (unsigned)column))) == 0) {
                    continue;
                }
                fill_surface(surface, color, cursor + column * scale,
                             y + row * scale, scale, scale);
            }
        }
        cursor += 6 * scale;
    }
}

/* Compact title text: the 5x7 glyphs are sampled into a 7x9 cell with an
 * 8-pixel advance, so the title is roughly one third of the previous 4x-scaled
 * size (28 px) while staying comfortably inside the 32-pixel title bar. */
static void draw_title_text(Surface surface, uint32_t color,
                            int x, int y, const unsigned char *text,
                            int length) {
    const int glyph_width = 7;
    const int glyph_height = 9;
    int cursor = x;
    for (int index = 0; index < length; ++index) {
        const uint8_t *glyph = glyph_for((char)text[index]);
        for (int row = 0; row < 7; ++row) {
            int top = y + (row * glyph_height) / 7;
            int bottom = y + ((row + 1) * glyph_height) / 7;
            for (int column = 0; column < 5; ++column) {
                if ((glyph[row] & (1u << (4u - (unsigned)column))) == 0) {
                    continue;
                }
                int left = cursor + (column * glyph_width) / 5;
                int right = cursor + ((column + 1) * glyph_width) / 5;
                fill_surface(surface, color, left, top, right - left,
                             bottom - top);
            }
        }
        cursor += 8;
    }
}

static void draw_string(Surface surface, uint32_t color,
                        int x, int y, const unsigned char *text, int length) {
    draw_string_scaled(surface, color, x, y, text, length, 2);
}

/* 8x16 VGA text used by the terminal extension: full ASCII plus cp866
 * Cyrillic.  `y` is the top of the cell, so terminals can place rows on a
 * fixed 16-pixel grid. */
static void draw_text8(Surface surface, uint32_t color,
                       int x, int y, const unsigned char *text, int length) {
    int cursor = x;
    for (int index = 0; index < length; ++index) {
        const unsigned char ch = text[index];
        if (ch >= 0x20 && ch != 0x7f) {
            const uint8_t *glyph = wnk_font8x16[ch];
            for (int row = 0; row < 16; ++row) {
                for (int column = 0; column < 8; ++column) {
                    if ((glyph[row] & (0x80u >> (unsigned)column)) == 0) {
                        continue;
                    }
                    fill_surface(surface, color, cursor + column, y + row,
                                 1, 1);
                }
            }
        }
        cursor += 8;
    }
}

static void copy_surface(Surface src, Surface dst, int src_x, int src_y,
                         int dst_x, int dst_y, int width, int height) {
    if (!src.ok || !dst.ok || width <= 0 || height <= 0) return;

    uint32_t *staged = NULL;
    if (src.pixels == dst.pixels) {
        staged = (uint32_t *)calloc((size_t)width * (size_t)height,
                                    sizeof(uint32_t));
        if (staged == NULL) return;
        for (int row = 0; row < height; ++row) {
            int sy = src_y + row;
            if (sy < 0 || sy >= src.height) continue;
            const uint32_t *line =
                src.pixels + (size_t)sy * (size_t)src.stride;
            for (int column = 0; column < width; ++column) {
                int sx = src_x + column;
                if (sx >= 0 && sx < src.width) {
                    staged[(size_t)row * (size_t)width + (size_t)column] =
                        line[sx];
                }
            }
        }
    }

    for (int row = 0; row < height; ++row) {
        int dy = dst_y + row;
        if (dy < 0 || dy >= dst.height) continue;
        int sy = src_y + row;
        const uint32_t *source = NULL;
        if (staged == NULL) {
            if (sy < 0 || sy >= src.height) continue;
            source = src.pixels + (size_t)sy * (size_t)src.stride;
        }
        uint32_t *line = dst.pixels + (size_t)dy * (size_t)dst.stride;
        for (int column = 0; column < width; ++column) {
            int dx = dst_x + column;
            if (dx < 0 || dx >= dst.width) continue;
            if (staged != NULL) {
                line[dx] =
                    staged[(size_t)row * (size_t)width + (size_t)column];
            } else {
                int sx = src_x + column;
                if (sx >= 0 && sx < src.width) line[dx] = source[sx];
            }
        }
    }
    free(staged);
}

/* --- compositor ---------------------------------------------------------- */

static void window_origin(const Window *window, int *out_x, int *out_y) {
    int x = window->x;
    int y = window->y;
    uint32_t parent_id = window->parent;
    for (int depth = 0; depth < MAX_WINDOWS && parent_id != WNK_X11_ROOT_ID;
         ++depth) {
        Window *parent = find_window(parent_id);
        if (parent == NULL) break;
        x += parent->x;
        y += parent->y;
        parent_id = parent->parent;
    }
    *out_x = x;
    *out_y = y;
}

static int window_visible(const Window *window) {
    if (!window->mapped) return 0;
    uint32_t parent_id = window->parent;
    for (int depth = 0; depth < MAX_WINDOWS && parent_id != WNK_X11_ROOT_ID;
         ++depth) {
        Window *parent = find_window(parent_id);
        if (parent == NULL) break;
        if (!parent->mapped) return 0;
        parent_id = parent->parent;
    }
    return 1;
}

static int window_decorated(const Window *window) {
    return window->parent == WNK_X11_ROOT_ID && !window->override_redirect;
}

/* Marks a window (title bar, frame and content) in framebuffer coordinates. */
static void mark_window_dirty(const Window *window) {
    if (window == NULL || !window->used) return;
    int base_x = 0, base_y = 0;
    window_origin(window, &base_x, &base_y);
    const int border = window->border;
    const int top = base_y - border -
                    (window_decorated(window) ? TITLE_HEIGHT : 0);
    mark_dirty_rect(base_x - border, top, window->width + 2 * border,
                    window->height + 2 * border +
                        (window_decorated(window) ? TITLE_HEIGHT : 0));
}

static void mark_drawable_dirty(uint32_t id) {
    if (id == WNK_X11_ROOT_ID) {
        mark_all_dirty();
        return;
    }
    mark_window_dirty(find_window(id));
}

/* Returns the top-level ancestor of `id` (or `id` itself for the root).  A
 * focused child keeps its top-level frame highlighted, like a real WM. */
static uint32_t top_level_id(uint32_t id) {
    for (int depth = 0; depth < MAX_WINDOWS; ++depth) {
        Window *window = find_window(id);
        if (window == NULL) return id;
        if (window->parent == WNK_X11_ROOT_ID) return window->id;
        id = window->parent;
    }
    return id;
}

static int window_active(const Window *window) {
    return top_level_id(g_focus_window) == window->id;
}

static Surface root_surface(void) {
    Surface surface;
    memset(&surface, 0, sizeof(surface));
    uint32_t *pixels = g_back != NULL ? g_back : g_fb;
    if (pixels == NULL) return surface;
    surface.pixels = pixels;
    surface.width = g_fb_width;
    surface.height = g_fb_height;
    surface.stride = g_fb_stride;
    surface.ok = 1;
    return surface;
}

static void mark_cursor_dirty(void) {
    mark_dirty_rect(g_mouse_x, g_mouse_y, CURSOR_WIDTH, CURSOR_HEIGHT);
}

static void draw_cursor(void) {
    uint32_t *pixels = g_back != NULL ? g_back : g_fb;
    if (pixels == NULL) return;
    const uint32_t black = wnk_pack_rgb(g_fb_format, 0x000000);
    const uint32_t white = wnk_pack_rgb(g_fb_format, 0xffffff);
    for (int row = 0; row < CURSOR_HEIGHT; ++row) {
        int y = g_mouse_y + row;
        if (y < 0 || y >= g_fb_height) continue;
        if (g_clip_active && (y < g_clip_y0 || y >= g_clip_y1)) continue;
        uint32_t *line = pixels + (size_t)y * (size_t)g_fb_stride;
        for (int column = 0; column < CURSOR_WIDTH; ++column) {
            int x = g_mouse_x + column;
            if (x < 0 || x >= g_fb_width) continue;
            if (g_clip_active && (x < g_clip_x0 || x >= g_clip_x1)) continue;
            const char shape = g_cursor_shape[row][column];
            if (shape == '1') line[x] = black;
            else if (shape == '2') line[x] = white;
        }
    }
    g_cursor_drawn = 1;
    g_cursor_x = g_mouse_x;
    g_cursor_y = g_mouse_y;
}

static void erase_cursor(void) {
    /* Back-buffer composition repaints the damaged region, so "erasing" the
     * cursor only means marking its old position for repaint. */
    if (!g_cursor_drawn) return;
    mark_dirty_rect(g_cursor_x, g_cursor_y, CURSOR_WIDTH, CURSOR_HEIGHT);
    g_cursor_drawn = 0;
}

/* Draws the Win9x title bar above a top-level client window.  The title bar
 * lives entirely outside the client content rectangle, so X11 coordinates and
 * the existing pixel tests remain exact. */
static void draw_title_bar(const Window *window, int base_x, int base_y) {
    if (!window_decorated(window)) return;
    Surface surface = root_surface();
    if (!surface.ok) return;

    const int border = window->border;
    const int left = base_x - border;
    const int width = window->width + 2 * border;
    const int top = base_y - border - TITLE_HEIGHT;
    if (width <= 0 || top >= g_fb_height) return;

    const int active = window_active(window);
    if (active) {
        for (int column = 0; column < width; ++column) {
            unsigned t = (unsigned)((column * 255) / (width > 1 ? width - 1 : 1));
            unsigned red = (16u * t) / 255u;
            unsigned green = (132u * t) / 255u;
            unsigned blue = 128u + (80u * t) / 255u;
            uint32_t color = wnk_pack_rgb(g_fb_format,
                                          (red << 16) | (green << 8) | blue);
            fill_surface(surface, color, left + column, top, 1, TITLE_HEIGHT);
        }
    } else {
        uint32_t color = wnk_pack_rgb(g_fb_format, 0x808080);
        fill_surface(surface, color, left, top, width, TITLE_HEIGHT);
    }

    const uint32_t highlight = wnk_pack_rgb(g_fb_format, active ? 0xbfd4ff
                                                               : 0xc0c0c0);
    const uint32_t shadow = wnk_pack_rgb(g_fb_format, active ? 0x000030
                                                              : 0x404040);
    fill_surface(surface, highlight, left, top, width, 1);
    fill_surface(surface, highlight, left, top, 1, TITLE_HEIGHT);
    fill_surface(surface, shadow, left, top + TITLE_HEIGHT - 1, width, 1);
    fill_surface(surface, shadow, left + width - 1, top, 1, TITLE_HEIGHT);

    /* Close box: compact raised Win9x button with a black X. */
    const int button_size = 16;
    const int button_x = left + width - button_size - 4;
    const int button_y = top + (TITLE_HEIGHT - button_size) / 2;
    if (button_x > left + 4) {
        uint32_t black = wnk_pack_rgb(g_fb_format, 0x000000);
        uint32_t face = wnk_pack_rgb(g_fb_format, 0xd4d0c8);
        uint32_t white = wnk_pack_rgb(g_fb_format, 0xffffff);
        uint32_t dark = wnk_pack_rgb(g_fb_format, 0x404040);
        fill_surface(surface, black, button_x, button_y, button_size,
                     button_size);
        fill_surface(surface, face, button_x + 1, button_y + 1,
                     button_size - 2, button_size - 2);
        fill_surface(surface, white, button_x + 1, button_y + 1,
                     button_size - 2, 1);
        fill_surface(surface, white, button_x + 1, button_y + 1, 1,
                     button_size - 2);
        fill_surface(surface, dark, button_x + 1,
                     button_y + button_size - 2, button_size - 2, 1);
        fill_surface(surface, dark, button_x + button_size - 2,
                     button_y + 1, 1, button_size - 2);
        draw_line(surface, black, button_x + 4, button_y + 4,
                  button_x + button_size - 5, button_y + button_size - 5);
        draw_line(surface, black, button_x + button_size - 5, button_y + 4,
                  button_x + 4, button_y + button_size - 5);
    }

    /* Title text: 5x7 glyphs sampled to a 7x9 cell (8px advance), one third
     * of the old 4x size and well inside the 32-pixel bar. */
    const char *title = window->title[0] != '\0' ? window->title : "WNKAOS";
    int limit = (button_x > left ? button_x - left - 8 : width - 8) / 8;
    int length = 0;
    while (title[length] != '\0' && length < limit) ++length;
    if (length > 0) {
        draw_title_text(surface, wnk_pack_rgb(g_fb_format, 0xffffff),
                        left + 6, top + 11,
                        (const unsigned char *)title, length);
    }
}

static void composite(void) {
    uint32_t *target = g_back != NULL ? g_back : g_fb;
    if (target == NULL || !g_dirty_active) return;

    int rx0 = g_dirty_x0;
    int ry0 = g_dirty_y0;
    int rx1 = g_dirty_x1;
    int ry1 = g_dirty_y1;
    g_dirty_active = 0;

    /* Compose into the back buffer so the front framebuffer never shows a
     * half-drawn window/title/cursor.  Only the damaged rectangle is copied
     * to the front at the end. */
    clip_set(rx0, ry0, rx1, ry1);

    /* The desktop uses the classic Win9x teal. */
    Surface root = root_surface();
    fill_surface(root, wnk_pack_rgb(g_fb_format, 0x008080),
                 rx0, ry0, rx1 - rx0, ry1 - ry0);

    int order[MAX_WINDOWS];
    int count = 0;
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].mapped &&
            window_visible(&g_windows[i])) {
            order[count++] = i;
        }
    }
    for (int i = 1; i < count; ++i) {
        int key = order[i];
        int value = g_windows[key].z;
        int j = i - 1;
        while (j >= 0 && g_windows[order[j]].z > value) {
            order[j + 1] = order[j];
            --j;
        }
        order[j + 1] = key;
    }

    for (int index = 0; index < count; ++index) {
        const Window *window = &g_windows[order[index]];
        int base_x = 0, base_y = 0;
        window_origin(window, &base_x, &base_y);
        draw_title_bar(window, base_x, base_y);
        int border = window->border;
        int outer_x = base_x - border;
        int outer_y = base_y - border;
        int outer_w = window->width + 2 * border;
        int outer_h = window->height + 2 * border;

        if (border > 0) {
            int x0 = outer_x < rx0 ? rx0 : outer_x;
            int y0 = outer_y < ry0 ? ry0 : outer_y;
            int x1 = outer_x + outer_w;
            int y1 = outer_y + outer_h;
            if (x1 > rx1) x1 = rx1;
            if (y1 > ry1) y1 = ry1;
            for (int row = y0; row < y1; ++row) {
                uint32_t *line = target + (size_t)row * (size_t)g_fb_stride;
                for (int column = x0; column < x1; ++column) {
                    line[column] = window->border_pixel;
                }
            }
        }

        /* Neat raised frame: light top/left and dark bottom/right on the
         * outermost border row.  Keeping it on the outer edge leaves interior
         * border colour and client content untouched, so pixel coordinates
         * remain exact. */
        if (window_decorated(window) && border > 0) {
            const uint32_t light = wnk_pack_rgb(g_fb_format, 0xffffff);
            const uint32_t dark = wnk_pack_rgb(g_fb_format, 0x404040);
            fill_surface(root, light, outer_x, outer_y, outer_w, 1);
            fill_surface(root, light, outer_x, outer_y, 1, outer_h);
            fill_surface(root, dark, outer_x, outer_y + outer_h - 1,
                         outer_w, 1);
            fill_surface(root, dark, outer_x + outer_w - 1, outer_y, 1,
                         outer_h);
        }

        int x0 = base_x < rx0 ? rx0 : base_x;
        int y0 = base_y < ry0 ? ry0 : base_y;
        int x1 = base_x + window->width;
        int y1 = base_y + window->height;
        if (x1 > rx1) x1 = rx1;
        if (y1 > ry1) y1 = ry1;
        if (x0 >= x1 || y0 >= y1) continue;
        for (int row = y0; row < y1; ++row) {
            const uint32_t *source = window->pixels +
                (size_t)(row - base_y) * (size_t)window->width;
            uint32_t *line = target + (size_t)row * (size_t)g_fb_stride;
            fast_copy32(line + x0, source + (x0 - base_x), (size_t)(x1 - x0));
        }
    }

    draw_cursor();
    clip_reset();

    if (g_back != NULL && g_fb != NULL) {
        for (int row = ry0; row < ry1; ++row) {
            uint32_t *dst = g_fb + (size_t)row * (size_t)g_fb_stride + rx0;
            const uint32_t *src =
                g_back + (size_t)row * (size_t)g_fb_stride + rx0;
            fast_copy32(dst, src, (size_t)(rx1 - rx0));
        }
    }
    (void)g_fb_format;
}

/* --- windows ------------------------------------------------------------- */

static void resize_window(Window *window, int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (width == window->width && height == window->height) return;
    uint32_t *next = (uint32_t *)calloc((size_t)width * (size_t)height,
                                        sizeof(uint32_t));
    if (next == NULL) return;
    uint32_t background = wnk_pack_rgb(g_fb_format, window->background);
    for (size_t i = 0; i < (size_t)width * (size_t)height; ++i) {
        next[i] = background;
    }
    int rows = window->height < height ? window->height : height;
    int columns = window->width < width ? window->width : width;
    for (int row = 0; row < rows; ++row) {
        memcpy(next + (size_t)row * (size_t)width,
               window->pixels + (size_t)row * (size_t)window->width,
               (size_t)columns * sizeof(uint32_t));
    }
    free(window->pixels);
    window->pixels = next;
    window->width = width;
    window->height = height;
}

static void destroy_window(uint32_t id) {
    if (g_focus_window == id) g_focus_window = WNK_X11_ROOT_ID;
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        Window *window = &g_windows[i];
        if (!window->used || window->id != id) continue;
        mark_window_dirty(window);
        free(window->pixels);
        memset(window, 0, sizeof(*window));
        /* Children are destroyed with their parent, as in X11. */
        for (int j = 0; j < MAX_WINDOWS; ++j) {
            if (g_windows[j].used && g_windows[j].parent == id) {
                destroy_window(g_windows[j].id);
            }
        }
        return;
    }
}

/* --- request handling ---------------------------------------------------- */

static void handle_change_window_attributes(Client *client,
                                            const unsigned char *r) {
    uint32_t id = wnk_get32(r + 4);
    uint32_t mask = wnk_get32(r + 8);
    const unsigned char *value = r + 12;
    const unsigned char *end = r + 4 + (size_t)wnk_get16(r + 2) * 4;
    for (unsigned bit = 0; bit < 16 && value + 4 <= end; ++bit) {
        if ((mask & (1u << bit)) == 0) continue;
        uint32_t data = wnk_get32(value);
        value += 4;
        if ((1u << bit) == X11_CWEventMask) {
            if (id == WNK_X11_ROOT_ID) {
                client->root_event_mask = data;
            } else {
                Window *window = find_window(id);
                if (window != NULL) window->event_mask = data;
            }
        } else if ((1u << bit) == X11_CWOverrideRedirect) {
            Window *window = find_window(id);
            if (window != NULL && window->override_redirect != (data != 0)) {
                mark_window_dirty(window);
                window->override_redirect = data != 0;
                mark_window_dirty(window);
                mark_all_dirty();
            }
        }
    }
}

static void handle_get_geometry(Client *client, const unsigned char *r) {
    unsigned char *reply = reply_reserve(client, 32, 0);
    if (reply == NULL) return;
    uint32_t id = wnk_get32(r + 4);
    Window *window = find_window(id);
    if (id == WNK_X11_ROOT_ID) {
        reply[1] = 32; /* depth */
        wnk_put32(reply + 8, WNK_X11_ROOT_ID);
        wnk_put16(reply + 16, (unsigned)g_fb_width);
        wnk_put16(reply + 18, (unsigned)g_fb_height);
        return;
    }
    if (window == NULL) return;
    reply[1] = 32; /* depth */
    wnk_put32(reply + 8, WNK_X11_ROOT_ID);
    wnk_put16(reply + 12, (unsigned)(window->x & 0xffff));
    wnk_put16(reply + 14, (unsigned)(window->y & 0xffff));
    wnk_put16(reply + 16, (unsigned)window->width);
    wnk_put16(reply + 18, (unsigned)window->height);
    wnk_put16(reply + 20, (unsigned)window->border);
}

static void handle_get_window_attributes(Client *client,
                                         const unsigned char *r) {
    uint32_t id = wnk_get32(r + 4);
    Window *window = find_window(id);
    if (id != WNK_X11_ROOT_ID && window == NULL) return;
    unsigned char *reply = reply_reserve(client, 32, 12);
    if (reply == NULL) return;
    const uint32_t event_mask =
        id == WNK_X11_ROOT_ID ? client->root_event_mask : window->event_mask;
    reply[1] = 0; /* backing-store: NotUseful */
    wnk_put32(reply + 8, 0x21); /* default visual */
    wnk_put16(reply + 12, 1);   /* class: InputOutput */
    reply[24] = 0;              /* save-under */
    reply[25] = 0;              /* map-is-installed */
    reply[26] = id == WNK_X11_ROOT_ID
                    ? 2
                    : (window->mapped ? 2 : 0); /* map-state */
    reply[27] = (id == WNK_X11_ROOT_ID ? 0 : window->override_redirect) ? 1 : 0;
    wnk_put32(reply + 28, 0x20); /* default colormap */
    wnk_put32(reply + 32, event_mask);
    wnk_put32(reply + 36, event_mask);
}

static void handle_grab_button(Client *client, const unsigned char *r) {
    unsigned button = r[20];
    uint32_t modifiers = wnk_get16(r + 22);
    uint32_t grab_window = wnk_get32(r + 4);
    ButtonGrab *slot = NULL;
    for (int i = 0; i < MAX_BUTTON_GRABS; ++i) {
        ButtonGrab *grab = &client->button_grabs[i];
        if (grab->used && grab->button == button &&
            grab->modifiers == modifiers && grab->window == grab_window) {
            slot = grab;
            break;
        }
        if (!grab->used && slot == NULL) slot = grab;
    }
    if (slot == NULL) return;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    slot->window = grab_window;
    slot->modifiers = modifiers;
    slot->event_mask = wnk_get16(r + 8);
    slot->button = button;
    slot->owner_events = r[1] != 0;
}

static void handle_ungrab_button(Client *client, const unsigned char *r) {
    unsigned button = r[1];
    uint32_t modifiers = wnk_get16(r + 8);
    for (int i = 0; i < MAX_BUTTON_GRABS; ++i) {
        ButtonGrab *grab = &client->button_grabs[i];
        if (grab->used && grab->button == button &&
            grab->modifiers == modifiers) {
            memset(grab, 0, sizeof(*grab));
        }
    }
}

static void handle_grab_key(Client *client, const unsigned char *r) {
    unsigned keycode = r[10];
    uint32_t modifiers = wnk_get16(r + 8);
    uint32_t grab_window = wnk_get32(r + 4);
    KeyGrab *slot = NULL;
    for (int i = 0; i < MAX_KEY_GRABS; ++i) {
        KeyGrab *grab = &client->key_grabs[i];
        if (grab->used && grab->keycode == keycode &&
            grab->modifiers == modifiers && grab->window == grab_window) {
            slot = grab;
            break;
        }
        if (!grab->used && slot == NULL) slot = grab;
    }
    if (slot == NULL) return;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    slot->window = grab_window;
    slot->modifiers = modifiers;
    slot->keycode = keycode;
    slot->owner_events = r[1] != 0;
}

static void handle_ungrab_key(Client *client, const unsigned char *r) {
    unsigned keycode = r[10];
    uint32_t modifiers = wnk_get16(r + 8);
    for (int i = 0; i < MAX_KEY_GRABS; ++i) {
        KeyGrab *grab = &client->key_grabs[i];
        if (grab->used && grab->keycode == keycode &&
            grab->modifiers == modifiers) {
            memset(grab, 0, sizeof(*grab));
        }
    }
}

static void handle_create_window(Client *client, const unsigned char *r) {
    uint32_t id = wnk_get32(r + 4);
    if (id == 0 || find_window(id) != NULL) return;
    int x = (int)(int16_t)wnk_get16(r + 12);
    int y = (int)(int16_t)wnk_get16(r + 14);
    int width = (int)wnk_get16(r + 16);
    int height = (int)wnk_get16(r + 18);
    int border = (int)wnk_get16(r + 20);
    uint32_t value_mask = wnk_get32(r + 28);
    if (width <= 0 || height <= 0) return;

    unsigned long background = 0;
    unsigned long border_pixel = 0;
    int override_redirect = 0;
    uint32_t event_mask = 0;
    const unsigned char *value = r + 32;
    const unsigned char *end = r + 4 + (size_t)wnk_get16(r + 2) * 4;
    for (unsigned bit = 0; bit < 16 && value + 4 <= end; ++bit) {
        if ((value_mask & (1u << bit)) == 0) continue;
        uint32_t data = wnk_get32(value);
        value += 4;
        switch (1u << bit) {
            case X11_CWBackPixel: background = data; break;
            case X11_CWBorderPixel: border_pixel = data; break;
            case X11_CWOverrideRedirect: override_redirect = data != 0; break;
            case X11_CWEventMask: event_mask = data; break;
            default: break;
        }
    }

    for (int i = 0; i < MAX_WINDOWS; ++i) {
        Window *window = &g_windows[i];
        if (window->used) continue;
        memset(window, 0, sizeof(*window));
        window->pixels = (uint32_t *)malloc((size_t)width * (size_t)height *
                                            sizeof(uint32_t));
        if (window->pixels == NULL) return;
        window->used = 1;
        window->id = id;
        window->parent = wnk_get32(r + 8);
        window->x = x;
        window->y = y;
        window->width = width;
        window->height = height;
        window->border = border;
        window->background = background & 0x00ffffffu;
        window->border_pixel =
            wnk_pack_rgb(g_fb_format, border_pixel & 0x00ffffffu);
        window->override_redirect = override_redirect;
        window->event_mask = event_mask;
        window->z = ++g_z_counter;
        window->owner = client;
        uint32_t packed = wnk_pack_rgb(g_fb_format, window->background);
        for (size_t n = 0; n < (size_t)width * (size_t)height; ++n) {
            window->pixels[n] = packed;
        }
        return;
    }
}

static void handle_configure_window(Client *client, const unsigned char *r) {
    Window *window = find_window(wnk_get32(r + 4));
    if (window == NULL) return;
    /* Mark the old geometry before moving/resizing and the new one afterwards,
     * so both the vacated and the occupied pixels are repainted. */
    mark_window_dirty(window);
    const int old_width = window->width;
    const int old_height = window->height;
    uint32_t mask = wnk_get16(r + 8);
    const unsigned char *value = r + 12;
    const unsigned char *end = r + 4 + (size_t)wnk_get16(r + 2) * 4;
    int new_width = -1, new_height = -1;
    int restacked = 0;
    for (unsigned bit = 0; bit < 16 && value + 4 <= end; ++bit) {
        if ((mask & (1u << bit)) == 0) continue;
        uint32_t data = wnk_get32(value);
        value += 4;
        switch (1u << bit) {
            case X11_CWX: window->x = (int)(int16_t)data; break;
            case X11_CWY: window->y = (int)(int16_t)data; break;
            case X11_CWWidth: new_width = (int)data; break;
            case X11_CWHeight: new_height = (int)data; break;
            case X11_CWBorderWidth: window->border = (int)data; break;
            case X11_CWStackMode:
                restacked = 1;
                if (data == X11_StackBelow) {
                    /* Move below every sibling, not just one step down:
                     * z values are sparse and may have ties from earlier
                     * raises. */
                    int minimum = 0;
                    int found = 0;
                    for (int i = 0; i < MAX_WINDOWS; ++i) {
                        if (!g_windows[i].used || &g_windows[i] == window) {
                            continue;
                        }
                        if (!found || g_windows[i].z < minimum) {
                            minimum = g_windows[i].z;
                            found = 1;
                        }
                    }
                    if (found) window->z = minimum - 1;
                } else {
                    window->z = ++g_z_counter;
                }
                break;
            default: break;
        }
    }
    if (new_width > 0) resize_window(window, new_width,
                                     new_height > 0 ? new_height
                                                    : window->height);
    else if (new_height > 0) resize_window(window, window->width, new_height);
    if (restacked) mark_all_dirty();
    else mark_window_dirty(window);
    /* Move-only changes preserve the client's offscreen contents, so there is
     * nothing to expose.  Emitting Expose on every motion made the terminal
     * repaint its full 80x24 grid during a drag; only a size change can expose
     * genuinely new pixels. */
    if (window->width != old_width || window->height != old_height) {
        emit_expose(client, window->id, 0, 0, window->width, window->height);
    }
}

static void handle_create_gc(Client *client, const unsigned char *r) {
    uint32_t id = wnk_get32(r + 4);
    if (id == 0 || find_gc(id) != NULL) return;
    uint32_t mask = wnk_get32(r + 12);
    unsigned long foreground = 0xffffffu;
    unsigned long background = 0;
    int function = 3;
    int line_width = 1;
    const unsigned char *value = r + 16;
    const unsigned char *end = r + 4 + (size_t)wnk_get16(r + 2) * 4;
    for (unsigned bit = 0; bit < 16 && value + 4 <= end; ++bit) {
        if ((mask & (1u << bit)) == 0) continue;
        uint32_t data = wnk_get32(value);
        value += 4;
        switch (1u << bit) {
            case X11_GCForeground:
                foreground = data & 0x00ffffffu;
                break;
            case X11_GCBackground:
                background = data & 0x00ffffffu;
                break;
            case X11_GCFunction:
                function = (int)data;
                break;
            case X11_GCLineWidth:
                line_width = (int)data;
                break;
            default: break;
        }
    }
    for (int i = 0; i < MAX_GCS; ++i) {
        Gc *gc = &g_gcs[i];
        if (gc->used) continue;
        memset(gc, 0, sizeof(*gc));
        gc->used = 1;
        gc->id = id;
        gc->foreground = foreground;
        gc->background = background;
        gc->function = function;
        gc->line_width = line_width;
        gc->owner = client;
        return;
    }
}

static void handle_change_gc(const unsigned char *r) {
    Gc *gc = find_gc(wnk_get32(r + 4));
    if (gc == NULL) return;
    uint32_t mask = wnk_get32(r + 8);
    const unsigned char *value = r + 12;
    const unsigned char *end = r + 4 + (size_t)wnk_get16(r + 2) * 4;
    for (unsigned bit = 0; bit < 16 && value + 4 <= end; ++bit) {
        if ((mask & (1u << bit)) == 0) continue;
        uint32_t data = wnk_get32(value);
        value += 4;
        switch (1u << bit) {
            case X11_GCForeground:
                gc->foreground = data & 0x00ffffffu;
                break;
            case X11_GCBackground:
                gc->background = data & 0x00ffffffu;
                break;
            case X11_GCFunction: gc->function = (int)data; break;
            case X11_GCLineWidth: gc->line_width = (int)data; break;
            default: break;
        }
    }
}

static void handle_clear_area(Client *client, const unsigned char *r) {
    Window *window = find_window(wnk_get32(r + 4));
    if (window == NULL) return;
    int x = (int)(int16_t)wnk_get16(r + 8);
    int y = (int)(int16_t)wnk_get16(r + 10);
    int width = (int)wnk_get16(r + 12);
    int height = (int)wnk_get16(r + 14);
    if (width == 0) width = window->width - x;
    if (height == 0) height = window->height - y;
    if (width < 0 || height < 0) return;
    Surface surface = surface_for(window->id);
    fill_surface(surface, wnk_pack_rgb(g_fb_format, window->background),
                 x, y, width, height);
    if (r[1] != 0) emit_expose(client, window->id, x, y, width, height);
}

static void handle_copy_area(const unsigned char *r) {
    Surface src = surface_for(wnk_get32(r + 4));
    Surface dst = surface_for(wnk_get32(r + 8));
    int src_x = (int)(int16_t)wnk_get16(r + 16);
    int src_y = (int)(int16_t)wnk_get16(r + 18);
    int dst_x = (int)(int16_t)wnk_get16(r + 20);
    int dst_y = (int)(int16_t)wnk_get16(r + 22);
    int width = (int)wnk_get16(r + 24);
    int height = (int)wnk_get16(r + 26);
    copy_surface(src, dst, src_x, src_y, dst_x, dst_y, width, height);
}

static void handle_poly_fill_rectangle(const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    Gc *gc = find_gc(wnk_get32(r + 8));
    if (gc == NULL) return;
    uint32_t color = wnk_pack_rgb(g_fb_format, gc->foreground);
    size_t length = (size_t)wnk_get16(r + 2) * 4;
    for (size_t offset = 12; offset + 8 <= length; offset += 8) {
        int x = (int)(int16_t)wnk_get16(r + offset);
        int y = (int)(int16_t)wnk_get16(r + offset + 2);
        int width = (int)wnk_get16(r + offset + 4);
        int height = (int)wnk_get16(r + offset + 6);
        fill_surface(surface, color, x, y, width, height);
    }
}

static void handle_poly_rectangle(const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    Gc *gc = find_gc(wnk_get32(r + 8));
    if (gc == NULL) return;
    uint32_t color = wnk_pack_rgb(g_fb_format, gc->foreground);
    size_t length = (size_t)wnk_get16(r + 2) * 4;
    for (size_t offset = 12; offset + 8 <= length; offset += 8) {
        int x = (int)(int16_t)wnk_get16(r + offset);
        int y = (int)(int16_t)wnk_get16(r + offset + 2);
        int width = (int)wnk_get16(r + offset + 4);
        int height = (int)wnk_get16(r + offset + 6);
        if (width <= 0 || height <= 0) continue;
        fill_surface(surface, color, x, y, width, 1);
        fill_surface(surface, color, x, y + height - 1, width, 1);
        fill_surface(surface, color, x, y, 1, height);
        fill_surface(surface, color, x + width - 1, y, 1, height);
    }
}

static void handle_poly_line(const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    Gc *gc = find_gc(wnk_get32(r + 8));
    if (gc == NULL) return;
    uint32_t color = wnk_pack_rgb(g_fb_format, gc->foreground);
    size_t length = (size_t)wnk_get16(r + 2) * 4;
    int have_previous = 0;
    int previous_x = 0, previous_y = 0;
    for (size_t offset = 12; offset + 4 <= length; offset += 4) {
        int x = (int)(int16_t)wnk_get16(r + offset);
        int y = (int)(int16_t)wnk_get16(r + offset + 2);
        if (have_previous) draw_line(surface, color, previous_x, previous_y,
                                     x, y);
        previous_x = x;
        previous_y = y;
        have_previous = 1;
    }
}

static void handle_poly_point(const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    Gc *gc = find_gc(wnk_get32(r + 8));
    if (gc == NULL) return;
    uint32_t color = wnk_pack_rgb(g_fb_format, gc->foreground);
    size_t length = (size_t)wnk_get16(r + 2) * 4;
    for (size_t offset = 12; offset + 4 <= length; offset += 4) {
        int x = (int)(int16_t)wnk_get16(r + offset);
        int y = (int)(int16_t)wnk_get16(r + offset + 2);
        fill_surface(surface, color, x, y, 1, 1);
    }
}

static void handle_image_text(const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    Gc *gc = find_gc(wnk_get32(r + 8));
    if (gc == NULL) return;
    int x = (int)(int16_t)wnk_get16(r + 12);
    int y = (int)(int16_t)wnk_get16(r + 14);
    int length = r[1];
    size_t available = (size_t)wnk_get16(r + 2) * 4;
    if ((size_t)length > available - 16) length = (int)(available - 16);
    draw_string(surface, wnk_pack_rgb(g_fb_format, gc->foreground),
                x, y, r + 16, length);
}

static void handle_wink_image_text(const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    Gc *gc = find_gc(wnk_get32(r + 8));
    if (gc == NULL) return;
    int x = (int)(int16_t)wnk_get16(r + 12);
    int y = (int)(int16_t)wnk_get16(r + 14);
    int length = r[1];
    size_t available = (size_t)wnk_get16(r + 2) * 4;
    if ((size_t)length > available - 16) length = (int)(available - 16);
    draw_text8(surface, wnk_pack_rgb(g_fb_format, gc->foreground),
               x, y, r + 16, length);
}

static void handle_wink_set_title(const unsigned char *r) {
    Window *window = find_window(wnk_get32(r + 4));
    if (window == NULL) return;
    size_t available = (size_t)wnk_get16(r + 2) * 4;
    if (available < 12) return;
    size_t length = r[8];
    if (length > available - 12) length = available - 12;
    if (length > sizeof(window->title) - 1) {
        length = sizeof(window->title) - 1;
    }
    memcpy(window->title, r + 12, length);
    window->title[length] = '\0';
}

static void handle_put_image(const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    if (!surface.ok) return;
    int width = (int)wnk_get16(r + 12);
    int height = (int)wnk_get16(r + 14);
    int dst_x = (int)(int16_t)wnk_get16(r + 16);
    int dst_y = (int)(int16_t)wnk_get16(r + 18);
    size_t length = (size_t)wnk_get16(r + 2) * 4;
    size_t row_bytes = ((size_t)width * 4 + 3) & ~(size_t)3;
    if (24 + row_bytes * (size_t)height > length) return;
    for (int row = 0; row < height; ++row) {
        int y = dst_y + row;
        if (y < 0 || y >= surface.height) continue;
        const unsigned char *source = r + 24 + (size_t)row * row_bytes;
        uint32_t *line = surface.pixels + (size_t)y * (size_t)surface.stride;
        for (int column = 0; column < width; ++column) {
            int x = dst_x + column;
            if (x < 0 || x >= surface.width) continue;
            line[x] = (uint32_t)wnk_get32(source + (size_t)column * 4);
        }
    }
}

static void handle_get_image(Client *client, const unsigned char *r) {
    Surface surface = surface_for(wnk_get32(r + 4));
    int x = (int)(int16_t)wnk_get16(r + 8);
    int y = (int)(int16_t)wnk_get16(r + 10);
    int width = (int)wnk_get16(r + 12);
    int height = (int)wnk_get16(r + 14);
    if (width <= 0 || height <= 0) return;
    size_t bytes = (size_t)width * (size_t)height * 4;
    unsigned char *reply = reply_reserve(client, 32, bytes);
    if (reply == NULL) return;
    wnk_put32(reply + 8, 0); /* visual id: 0 means the default visual */
    for (int row = 0; row < height; ++row) {
        int sy = y + row;
        if (!surface.ok || sy < 0 || sy >= surface.height) continue;
        const uint32_t *source =
            surface.pixels + (size_t)sy * (size_t)surface.stride;
        unsigned char *target = reply + 32 + (size_t)row * (size_t)width * 4;
        for (int column = 0; column < width; ++column) {
            int sx = x + column;
            uint32_t pixel = (sx >= 0 && sx < surface.width) ? source[sx] : 0;
            wnk_put32(target + (size_t)column * 4, pixel);
        }
    }
}

static void handle_query_extension(Client *client) {
    unsigned char *reply = reply_reserve(client, 0, 0);
    if (reply == NULL) return;
    reply[8] = 0; /* present */
}

static void handle_list_extensions(Client *client) {
    unsigned char *reply = reply_reserve(client, 0, 0);
    if (reply == NULL) return;
    reply[1] = 0; /* number of extensions */
}

static void process_request(Client *client, const unsigned char *r,
                            size_t length) {
    if (length < 4) return;
    unsigned opcode = r[0];
    ++client->sequence;
    switch (opcode) {
        case X11_CreateWindow:
            handle_create_window(client, r);
            break;
        case X11_ChangeWindowAttributes:
            handle_change_window_attributes(client, r);
            break;
        case X11_GetWindowAttributes:
            handle_get_window_attributes(client, r);
            break;
        case X11_DestroyWindow:
            destroy_window(wnk_get32(r + 4));
            break;
        case X11_MapWindow: {
            Window *window = find_window(wnk_get32(r + 4));
            if (window != NULL) {
                window->mapped = 1;
                client->focus = window->id;
                g_focus_window = window->id;
                mark_window_dirty(window);
                emit_expose(client, window->id, 0, 0,
                            window->width, window->height);
            }
            break;
        }
        case X11_UnmapWindow: {
            Window *window = find_window(wnk_get32(r + 4));
            if (window != NULL) {
                window->mapped = 0;
                if (g_focus_window == window->id) {
                    g_focus_window = WNK_X11_ROOT_ID;
                }
                mark_window_dirty(window);
                emit_expose(client, window->id, 0, 0,
                            window->width, window->height);
            }
            break;
        }
        case X11_ConfigureWindow:
            handle_configure_window(client, r);
            break;
        case X11_GetGeometry:
            handle_get_geometry(client, r);
            break;
        case X11_GrabButton:
            handle_grab_button(client, r);
            break;
        case X11_UngrabButton:
            handle_ungrab_button(client, r);
            break;
        case X11_GrabKey:
            handle_grab_key(client, r);
            break;
        case X11_UngrabKey:
            handle_ungrab_key(client, r);
            break;
        case X11_GetInputFocus: {
            unsigned char *reply = reply_reserve(client, 1, 0);
            if (reply == NULL) break;
            wnk_put32(reply + 8,
                      client->focus != 0 ? client->focus : WNK_X11_ROOT_ID);
            break;
        }
        case X11_CreateGC:
            handle_create_gc(client, r);
            break;
        case X11_ChangeGC:
            handle_change_gc(r);
            break;
        case X11_FreeGC: {
            Gc *gc = find_gc(wnk_get32(r + 4));
            if (gc != NULL) memset(gc, 0, sizeof(*gc));
            break;
        }
        case X11_CreatePixmap: {
            uint32_t id = wnk_get32(r + 4);
            int width = (int)wnk_get16(r + 8);
            int height = (int)wnk_get16(r + 10);
            if (id == 0 || width <= 0 || height <= 0 ||
                find_pixmap(id) != NULL) {
                break;
            }
            for (int i = 0; i < MAX_PIXMAPS; ++i) {
                Pixmap *pixmap = &g_pixmaps[i];
                if (pixmap->used) continue;
                pixmap->pixels = (uint32_t *)calloc(
                    (size_t)width * (size_t)height, sizeof(uint32_t));
                if (pixmap->pixels == NULL) break;
                pixmap->used = 1;
                pixmap->id = id;
                pixmap->width = width;
                pixmap->height = height;
                pixmap->owner = client;
                break;
            }
            break;
        }
        case X11_FreePixmap: {
            Pixmap *pixmap = find_pixmap(wnk_get32(r + 4));
            if (pixmap != NULL) {
                free(pixmap->pixels);
                memset(pixmap, 0, sizeof(*pixmap));
            }
            break;
        }
        case X11_ClearArea:
            handle_clear_area(client, r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_CopyArea:
            handle_copy_area(r);
            mark_drawable_dirty(wnk_get32(r + 8));
            break;
        case X11_PolyPoint:
            handle_poly_point(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_PolyLine:
        case X11_PolySegment:
            handle_poly_line(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_PolyRectangle:
            handle_poly_rectangle(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_PolyFillRectangle:
        case X11_PolyFillArc:
            handle_poly_fill_rectangle(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_PutImage:
            handle_put_image(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_GetImage:
            handle_get_image(client, r);
            break;
        case X11_ImageText8:
            handle_image_text(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_WnkImageText8:
            handle_wink_image_text(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_WnkSetTitle:
            handle_wink_set_title(r);
            mark_drawable_dirty(wnk_get32(r + 4));
            break;
        case X11_QueryExtension:
            handle_query_extension(client);
            break;
        case X11_ListExtensions:
            handle_list_extensions(client);
            break;
        case X11_GrabServer:
        case X11_UngrabServer:
        case X11_NoOperation:
            break;
        default:
            /* Unsupported requests are ignored; replies are only expected for
             * the known ones, and the client never sends the rest. */
            break;
    }
}

/* --- input --------------------------------------------------------------- */

static int clamp_coordinate(int value, int limit) {
    if (value < 0) return 0;
    if (value >= limit) return limit - 1;
    return value;
}

static uint32_t button_state_mask(uint32_t buttons) {
    return (buttons & 7u) << 8;
}

static void emit_key_event(Client *client, uint32_t window, uint32_t child,
                           unsigned keycode, unsigned state) {
    if (client == NULL) return;
    int origin_x = 0, origin_y = 0;
    Window *target = find_window(window);
    if (target != NULL) window_origin(target, &origin_x, &origin_y);
    unsigned char event[32];
    memset(event, 0, sizeof(event));
    event[0] = X11_KeyPress;
    event[1] = (unsigned char)(keycode & 0xffu);
    wnk_put16(event + 2, (unsigned)(client->sequence & 0xffffu));
    wnk_put32(event + 8, WNK_X11_ROOT_ID);
    wnk_put32(event + 12, window);
    wnk_put32(event + 16, child);
    wnk_put16(event + 20, (unsigned)(g_mouse_x & 0xffff));
    wnk_put16(event + 22, (unsigned)(g_mouse_y & 0xffff));
    wnk_put16(event + 24, (unsigned)((g_mouse_x - origin_x) & 0xffff));
    wnk_put16(event + 26, (unsigned)((g_mouse_y - origin_y) & 0xffff));
    wnk_put16(event + 28, state);
    event[30] = 1; /* same-screen */
    emit_event(client, event);
}

static void emit_keycode(unsigned keycode, unsigned state) {
    KeyGrab *grab = NULL;
    Client *grab_client = find_key_grab(keycode, state, &grab);
    Window *hit = window_at(g_mouse_x, g_mouse_y);
    if (grab_client != NULL) {
        emit_key_event(grab_client, grab->window,
                       hit != NULL ? hit->id : 0, keycode, state);
        return;
    }
    Window *focus = find_window(g_focus_window);
    Client *owner = focus != NULL ? focus->owner : root_client();
    if (owner != NULL) {
        emit_key_event(owner, g_focus_window, 0, keycode, state);
    }
}

static void emit_key(unsigned char byte) {
    emit_keycode(wnk_keycode_for(byte), wnk_state_for(byte));
}

static const struct {
    const char *sequence;
    unsigned keycode;
} g_function_keys[] = {
    {"\033[11~", 67}, {"\033[12~", 68}, {"\033[13~", 69},
    {"\033[14~", 70}, {"\033[15~", 71}, {"\033[17~", 72},
    {"\033[18~", 73}, {"\033[19~", 74}, {"\033[20~", 75},
    {"\033[21~", 76}, {"\033[23~", 77}, {"\033[24~", 78},
};

static void emit_function_key(unsigned keycode) {
    emit_keycode(keycode, 0);
}

static void read_keyboard(void) {
    unsigned char buffer[32];
    ssize_t got = read(0, buffer, sizeof(buffer));
    for (ssize_t i = 0; i < got; ++i) {
        unsigned char byte = buffer[i];
        if (g_escape_len == 0) {
            if (byte == 0x1b) {
                g_escape[0] = byte;
                g_escape_len = 1;
                continue;
            }
            emit_key(byte);
            continue;
        }
        /* A lone ESC is a normal key: function-key sequences always continue
         * with '[' or 'O'.  Emitting it right away keeps Escape and Ctrl+Esc
         * responsive instead of holding them until the next keystroke. */
        if (g_escape_len == 1 && byte != '[' && byte != 'O') {
            emit_key(0x1b);
            g_escape_len = 0;
            if (byte == 0x1b) {
                g_escape[0] = byte;
                g_escape_len = 1;
            } else {
                emit_key(byte);
            }
            continue;
        }
        if (g_escape_len >= sizeof(g_escape)) {
            for (size_t n = 0; n < g_escape_len; ++n) emit_key(g_escape[n]);
            g_escape_len = 0;
            /* Do not lose the byte that filled the buffer: treat it as a
             * fresh key (or a fresh escape introducer). */
            if (byte == 0x1b) {
                g_escape[0] = byte;
                g_escape_len = 1;
            } else {
                emit_key(byte);
            }
            continue;
        }
        g_escape[g_escape_len++] = byte;
        int prefix = 0;
        int complete = -1;
        for (size_t k = 0;
             k < sizeof(g_function_keys) / sizeof(g_function_keys[0]); ++k) {
            const char *sequence = g_function_keys[k].sequence;
            const size_t length = strlen(sequence);
            if (g_escape_len <= length &&
                memcmp(g_escape, sequence, g_escape_len) == 0) {
                if (g_escape_len == length) {
                    complete = (int)k;
                    break;
                }
                prefix = 1;
            }
        }
        if (complete >= 0) {
            emit_function_key(g_function_keys[complete].keycode);
            g_escape_len = 0;
        } else if (!prefix) {
            for (size_t n = 0; n < g_escape_len; ++n) emit_key(g_escape[n]);
            g_escape_len = 0;
        }
    }
}

static int close_box_contains(const Window *window, int x, int y) {
    if (!window_decorated(window)) return 0;
    int base_x = 0, base_y = 0;
    window_origin(window, &base_x, &base_y);
    const int border = window->border;
    const int left = base_x - border;
    const int width = window->width + 2 * border;
    const int top = base_y - border - TITLE_HEIGHT;
    const int size = 16;
    const int button_x = left + width - size - 4;
    const int button_y = top + (TITLE_HEIGHT - size) / 2;
    return x >= button_x && x < button_x + size && y >= button_y &&
           y < button_y + size;
}

static void handle_button_press(unsigned button) {
    Window *hit = window_at(g_mouse_x, g_mouse_y);
    if (button == 1 && hit != NULL &&
        close_box_contains(hit, g_mouse_x, g_mouse_y)) {
        /* The compositor's close box sends Ctrl+Q, the same close key the
         * terminal already handles. */
        if (hit->owner != NULL) {
            emit_key_event(hit->owner, hit->id, 0, wnk_keycode_for(17), 4);
        }
        return;
    }
    uint32_t child = hit != NULL ? hit->id : 0;
    if (hit != NULL && g_focus_window != hit->id) {
        uint32_t previous_top = top_level_id(g_focus_window);
        if (previous_top != WNK_X11_ROOT_ID) {
            mark_window_dirty(find_window(previous_top));
        }
        g_focus_window = hit->id;
        if (hit->owner != NULL) hit->owner->focus = hit->id;
        mark_window_dirty(hit);
        composite();
    }
    ButtonGrab *grab = NULL;
    Client *grab_client = find_button_grab(button, 0, &grab);
    if (grab_client != NULL) {
        g_grab_client = grab_client;
        g_grab = *grab;
        g_grab_button = button;
        if ((grab->event_mask & X11_ButtonPressMask) != 0) {
            send_pointer_event(grab_client, X11_ButtonPress, grab->window,
                               child, g_mouse_x, g_mouse_y, g_mouse_x,
                               g_mouse_y, button_state_mask(button),
                               button);
        }
        return;
    }
    if (hit != NULL && (hit->event_mask & X11_ButtonPressMask) != 0) {
        int origin_x = 0, origin_y = 0;
        window_origin(hit, &origin_x, &origin_y);
        send_pointer_event(hit->owner, X11_ButtonPress, hit->id, 0,
                           g_mouse_x, g_mouse_y, g_mouse_x - origin_x,
                           g_mouse_y - origin_y, button_state_mask(button),
                           button);
    }
}

static void handle_button_release(unsigned button) {
    Window *hit = window_at(g_mouse_x, g_mouse_y);
    uint32_t child = hit != NULL ? hit->id : 0;
    if (g_grab_client != NULL && g_grab_button == button) {
        if ((g_grab.event_mask & X11_ButtonReleaseMask) != 0) {
            send_pointer_event(g_grab_client, X11_ButtonRelease,
                               g_grab.window, child, g_mouse_x, g_mouse_y,
                               g_mouse_x, g_mouse_y,
                               button_state_mask(g_mouse_buttons), button);
        }
        g_grab_client = NULL;
        memset(&g_grab, 0, sizeof(g_grab));
        return;
    }
    if (hit != NULL && (hit->event_mask & X11_ButtonReleaseMask) != 0) {
        int origin_x = 0, origin_y = 0;
        window_origin(hit, &origin_x, &origin_y);
        send_pointer_event(hit->owner, X11_ButtonRelease, hit->id, 0,
                           g_mouse_x, g_mouse_y, g_mouse_x - origin_x,
                           g_mouse_y - origin_y,
                           button_state_mask(g_mouse_buttons), button);
    }
}

static void handle_mouse(void) {
    WnkMouseState state;
    if (syscall(SYS_MOUSE_STATE, &state) != 0) return;

    if (state.dx != 0 || state.dy != 0) {
        erase_cursor();
        g_mouse_x = clamp_coordinate(g_mouse_x + state.dx, g_fb_width);
        g_mouse_y = clamp_coordinate(g_mouse_y - state.dy, g_fb_height);
        mark_cursor_dirty();
        Window *hit = window_at(g_mouse_x, g_mouse_y);
        uint32_t child = hit != NULL ? hit->id : 0;
        if (g_grab_client != NULL &&
            (g_grab.event_mask &
             (X11_PointerMotionMask | X11_Button1MotionMask |
              X11_Button2MotionMask | X11_Button3MotionMask)) != 0) {
            send_pointer_event(g_grab_client, X11_MotionNotify,
                               g_grab.window, child, g_mouse_x, g_mouse_y,
                               g_mouse_x, g_mouse_y,
                               button_state_mask(g_mouse_buttons), 0);
        } else if (g_grab_client == NULL && hit != NULL &&
                   (hit->event_mask & X11_PointerMotionMask) != 0) {
            int origin_x = 0, origin_y = 0;
            window_origin(hit, &origin_x, &origin_y);
            send_pointer_event(hit->owner, X11_MotionNotify, hit->id, 0,
                               g_mouse_x, g_mouse_y, g_mouse_x - origin_x,
                               g_mouse_y - origin_y,
                               button_state_mask(g_mouse_buttons), 0);
        }
        /* The WM selects PointerMotionMask on root to drive menu hover
         * highlighting over override-redirect panel/menu windows. */
        if (g_grab_client == NULL) {
            Client *root = root_client();
            if (root != NULL &&
                (root->root_event_mask & X11_PointerMotionMask) != 0) {
                send_pointer_event(root, X11_MotionNotify, WNK_X11_ROOT_ID,
                                   child, g_mouse_x, g_mouse_y,
                                   g_mouse_x, g_mouse_y,
                                   button_state_mask(g_mouse_buttons), 0);
            }
        }
    }

    const uint32_t pressed = state.buttons & ~g_mouse_buttons;
    const uint32_t released = g_mouse_buttons & ~state.buttons;
    g_mouse_buttons = state.buttons;
    for (unsigned bit = 0; bit < 3; ++bit) {
        if ((pressed & (1u << bit)) != 0) handle_button_press(bit + 1);
        if ((released & (1u << bit)) != 0) handle_button_release(bit + 1);
    }
}

/* --- client lifecycle ---------------------------------------------------- */

static void release_client_resources(Client *client) {
    for (int i = 0; i < MAX_WINDOWS; ++i) {
        if (g_windows[i].used && g_windows[i].owner == client) {
            destroy_window(g_windows[i].id);
        }
    }
    for (int i = 0; i < MAX_GCS; ++i) {
        if (g_gcs[i].used && g_gcs[i].owner == client) {
            memset(&g_gcs[i], 0, sizeof(g_gcs[i]));
        }
    }
    for (int i = 0; i < MAX_PIXMAPS; ++i) {
        if (g_pixmaps[i].used && g_pixmaps[i].owner == client) {
            free(g_pixmaps[i].pixels);
            memset(&g_pixmaps[i], 0, sizeof(g_pixmaps[i]));
        }
    }
}

static void disconnect_client(Client *client) {
    if (!client->used) return;
    release_client_resources(client);
    if (g_grab_client == client) {
        g_grab_client = NULL;
        memset(&g_grab, 0, sizeof(g_grab));
    }
    if (g_client_count > 0) --g_client_count;
    /* Repaint and restore the text console before the socket closes: the
     * client reads the framebuffer as soon as it sees EOF, so closing first
     * would let it observe the last composited window pixels. */
    if (g_client_count == 0) restore_console();
    close(client->fd);
    memset(client, 0, sizeof(*client));
    client->fd = -1;
}

static void run_requests(Client *client) {
    while (client->used && client->in_len >= 4) {
        size_t length = (size_t)wnk_get16(client->in + 2) * 4;
        if (length < 4) {
            disconnect_client(client);
            return;
        }
        if (client->in_len < length) break;
        process_request(client, client->in, length);
        memmove(client->in, client->in + length, client->in_len - length);
        client->in_len -= length;
    }
    /* Defer composite to the main loop to coalesce drag/motion updates. */
}

/* --- setup and main loop ------------------------------------------------- */

static int send_setup(Client *client) {
    const char *vendor = WNK_X11_VENDOR;
    size_t vendor_length = strlen(vendor);
    size_t vendor_padded = (vendor_length + 3) & ~(size_t)3;
    size_t formats = 8;          /* one pixmap format */
    size_t depths = 8 + 24;      /* one depth, one visual */
    size_t screen = 40 + depths;
    size_t additional = vendor_padded + formats + screen;
    if (additional % 4 != 0) return 0;

    unsigned char *buffer = (unsigned char *)calloc(1, 40 + additional);
    if (buffer == NULL) return 0;

    buffer[0] = 1; /* success */
    wnk_put16(buffer + 2, WNK_X11_PROTOCOL_MAJOR);
    wnk_put16(buffer + 4, WNK_X11_PROTOCOL_MINOR);
    wnk_put16(buffer + 6, (unsigned)(additional / 4));
    wnk_put32(buffer + 8, 1); /* release number */
    wnk_put32(buffer + 12, client->base);
    wnk_put32(buffer + 16, client->mask);
    wnk_put32(buffer + 20, 256); /* motion buffer size */
    wnk_put16(buffer + 24, (unsigned)vendor_length);
    wnk_put16(buffer + 26, 65535); /* maximum request length (words) */
    buffer[28] = 1; /* number of screens */
    buffer[29] = 1; /* number of pixmap formats */
    buffer[30] = 0; /* image byte order: LSBFirst */
    buffer[31] = 0; /* bitmap bit order: LSBFirst */
    buffer[32] = 32; /* bitmap scanline unit */
    buffer[33] = 32; /* bitmap scanline pad */
    buffer[34] = 8;  /* min keycode */
    buffer[35] = 255; /* max keycode */

    unsigned char *cursor = buffer + 40;
    memcpy(cursor, vendor, vendor_length);
    cursor += vendor_padded;

    /* Pixmap format: depth 32, bpp 32, scanline pad 32. */
    cursor[0] = 32;
    cursor[1] = 32;
    cursor[2] = 32;
    cursor += formats;

    unsigned char *s = cursor;
    wnk_put32(s + 0, WNK_X11_ROOT_ID);
    wnk_put32(s + 4, 0x20); /* default colormap id */
    wnk_put32(s + 8, 0x00ffffffu);
    wnk_put32(s + 12, 0x00000000u);
    wnk_put32(s + 16, 0); /* current input masks */
    wnk_put16(s + 20, (unsigned)g_fb_width);
    wnk_put16(s + 22, (unsigned)g_fb_height);
    wnk_put16(s + 24, (unsigned)(g_fb_width * 25 / 96));  /* ~96 dpi */
    wnk_put16(s + 26, (unsigned)(g_fb_height * 25 / 96));
    wnk_put16(s + 28, 1);
    wnk_put16(s + 30, 1);
    wnk_put32(s + 32, 0x21); /* root visual id */
    s[36] = 0; /* backing stores */
    s[37] = 0; /* save unders */
    s[38] = 32; /* root depth */
    s[39] = 1; /* number of depths */

    unsigned char *d = s + 40;
    d[0] = 32; /* depth */
    wnk_put16(d + 2, 1); /* number of visuals */
    unsigned char *v = d + 8;
    wnk_put32(v + 0, 0x21); /* visual id */
    v[4] = 4;  /* TrueColor */
    v[5] = 8;  /* bits per rgb */
    wnk_put16(v + 6, 256); /* colormap entries */
    wnk_put32(v + 8, 0x00ff0000u);
    wnk_put32(v + 12, 0x0000ff00u);
    wnk_put32(v + 16, 0x000000ffu);

    int ok = 1;
    size_t total = 40 + additional;
    size_t offset = 0;
    while (offset < total) {
        ssize_t written = write(client->fd, buffer + offset, total - offset);
        if (written <= 0) { ok = 0; break; }
        offset += (size_t)written;
    }
    free(buffer);
    return ok;
}

static int read_setup_request(int fd) {
    unsigned char header[12];
    size_t offset = 0;
    while (offset < sizeof(header)) {
        ssize_t got = read(fd, header + offset, sizeof(header) - offset);
        if (got <= 0) return 0;
        offset += (size_t)got;
    }
    if (header[0] != 'l' && header[0] != 'B') return 0;
    unsigned name_length = wnk_get16(header + 6);
    unsigned data_length = wnk_get16(header + 8);
    size_t skip = (size_t)((name_length + 3) & ~3u) +
                  (size_t)((data_length + 3) & ~3u);
    unsigned char sink[256];
    while (skip != 0) {
        size_t chunk = skip < sizeof(sink) ? skip : sizeof(sink);
        ssize_t got = read(fd, sink, chunk);
        if (got <= 0) return 0;
        skip -= (size_t)got;
    }
    return 1;
}

static void restore_console(void) {
    g_cursor_drawn = 0;
    g_dirty_active = 0;
    if (g_graphics_active) {
        (void)ioctl(0, WNK_KDSETMODE, WNK_KD_TEXT);
        g_graphics_active = 0;
    }
    if (g_tty_raw) {
        (void)tcsetattr(0, TCSANOW, &g_saved_termios);
        g_tty_raw = 0;
    }
}

int main(void) {
    WnkFbInfo info;
    memset(&info, 0, sizeof(info));
    const long fb_result = syscall(SYS_FB_INFO, &info);
    if (fb_result != 0) {
        fprintf(stderr, "XSERVER-FAIL fb_info result=%ld errno=%d\n",
                fb_result, errno);
        return 1;
    }
    uintptr_t address = 0;
    long map_result = syscall(SYS_FB_MAP, &address);
    if (map_result <= 0 || address == 0) {
        fprintf(stderr, "XSERVER-FAIL fb_map result=%ld addr=%lu errno=%d\n",
               map_result, (unsigned long)address, errno);
        return 1;
    }
    g_fb = (uint32_t *)address;
    g_fb_width = (int)info.width;
    g_fb_height = (int)info.height;
    g_fb_stride = (int)info.stride;
    g_fb_format = info.pixel_format;
    /* Off-screen composition target: windows, decorations and the cursor are
     * assembled here and only the dirty rectangle is copied to the visible
     * framebuffer.  If allocation fails the server falls back to direct GOP
     * rendering without changing any drawing logic. */
    g_back = (uint32_t *)calloc((size_t)g_fb_height * (size_t)g_fb_stride,
                                sizeof(uint32_t));
    g_mouse_x = g_fb_width / 2;
    g_mouse_y = g_fb_height / 2;

    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        fprintf(stderr, "XSERVER-FAIL socket errno=%d\n", errno);
        return 1;
    }
    struct sockaddr_un address_un;
    socklen_t address_length =
        wnk_x11_address(&address_un, WNK_X11_SOCKET_NAME);
    if (bind(listener, (struct sockaddr *)&address_un, address_length) != 0) {
        const int bind_errno = errno;
        /* Several clients can spawn a server at once.  If somebody else
         * already owns the socket and is accepting connections, this process
         * is redundant: exit quietly instead of logging a failure and leaving
         * another client waiting for a server that never appears. */
        if (bind_errno == EADDRINUSE) {
            int probe = socket(AF_UNIX, SOCK_STREAM, 0);
            if (probe >= 0) {
                struct sockaddr_un probe_address;
                socklen_t probe_length =
                    wnk_x11_address(&probe_address, WNK_X11_SOCKET_NAME);
                if (connect(probe, (struct sockaddr *)&probe_address,
                            probe_length) == 0) {
                    close(probe);
                    close(listener);
                    return 0;
                }
                close(probe);
            }
        }
        fprintf(stderr, "XSERVER-FAIL bind errno=%d\n", bind_errno);
        close(listener);
        return 1;
    }
    if (listen(listener, MAX_CLIENTS) != 0) {
        fprintf(stderr, "XSERVER-FAIL listen errno=%d\n", errno);
        close(listener);
        return 1;
    }

    for (int i = 0; i < MAX_CLIENTS; ++i) g_clients[i].fd = -1;

    for (;;) {
        struct pollfd fds[MAX_CLIENTS + 2];
        int fd_index[MAX_CLIENTS + 2];
        int count = 0;
        fds[count].fd = listener;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        fd_index[count] = -1;
        ++count;

        /* Always poll stdin for keyboard so input is initialized/delivered
         * even before the first client maps (fixes missed early keypresses). */
        {
            fds[count].fd = 0;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            fd_index[count] = -2;
            ++count;
        }
        for (int i = 0; i < MAX_CLIENTS; ++i) {
            if (!g_clients[i].used) continue;
            fds[count].fd = g_clients[i].fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            fd_index[count] = i;
            ++count;
        }

        int ready = poll(fds, (nfds_t)count, 16);
        if (ready < 0) continue;
        handle_mouse();

        int keyboard_read = 0;
        int accepted = 0;
        for (int f = 0; f < count; ++f) {
            if ((fds[f].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                continue;
            }
            if (fd_index[f] == -1) {
                accepted = 1;
                continue;
            }
            if (fd_index[f] == -2) {
                keyboard_read = 1;
                read_keyboard();
                flush_all_clients();
                continue;
            }
            Client *client = &g_clients[fd_index[f]];
            if (!client->used) continue;
            if (client->in_len >= sizeof(client->in)) {
                disconnect_client(client);
                if (g_client_count > 0) composite();
                continue;
            }
            ssize_t got = read(client->fd, client->in + client->in_len,
                               sizeof(client->in) - client->in_len);
            if (got <= 0) {
                disconnect_client(client);
                if (g_client_count > 0) composite();
                continue;
            }
            client->in_len += (size_t)got;
            run_requests(client);
        }

        /* Flush a pending lone ESC once the key sequence window expires. */
        if (!keyboard_read && g_escape_len == 1) {
            emit_key(0x1b);
            g_escape_len = 0;
        }

        /* Compose once per loop iteration after input/requests were handled. */
        composite();
        flush_all_clients();

        /* Poll reports the listener readable while connections are pending.
         * Accept exactly one per iteration: the listener is blocking, so an
         * inner "accept until EAGAIN" loop would hang on the empty queue. */
        if (accepted) {
            int slot = -1;
            for (int i = 0; i < MAX_CLIENTS; ++i) {
                if (!g_clients[i].used) { slot = i; break; }
            }
            int fd = accept(listener, NULL, NULL);
            if (fd >= 0) {
                if (slot < 0) {
                    /* Capacity reached: reject this connection promptly so
                     * the client fails cleanly instead of waiting forever or
                     * spawning another server on an occupied socket. */
                    close(fd);
                } else if (!read_setup_request(fd)) {
                    close(fd);
                } else {
                    Client *client = &g_clients[slot];
                    memset(client, 0, sizeof(*client));
                    client->fd = fd;
                    client->used = 1;
                    client->base = WNK_X11_RESOURCE_BASE |
                                   ((uint32_t)(slot + 1) << 25);
                    client->mask = WNK_X11_RESOURCE_MASK;
                    client->focus = WNK_X11_ROOT_ID;
                    if (!send_setup(client)) {
                        close(fd);
                        memset(client, 0, sizeof(*client));
                        client->fd = -1;
                    } else {
                        ++g_client_count;
                        g_had_client = 1;
                        if (g_client_count == 1) {
                            if (!g_graphics_active) {
                                if (ioctl(0, WNK_KDSETMODE,
                                          WNK_KD_GRAPHICS) == 0) {
                                    g_graphics_active = 1;
                                }
                            }
                            if (!g_tty_raw &&
                                tcgetattr(0, &g_saved_termios) == 0) {
                                struct termios raw = g_saved_termios;
                                raw.c_lflag &=
                                    ~(tcflag_t)(ICANON | ECHO | ISIG);
                                raw.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
                                raw.c_cc[VMIN] = 1;
                                raw.c_cc[VTIME] = 0;
                                if (tcsetattr(0, TCSANOW, &raw) == 0) {
                                    g_tty_raw = 1;
                                }
                            }
                            /* First client of a session: paint the whole
                             * desktop once, then switch to dirty rects. */
                            mark_all_dirty();
                        }
                        composite();
                    }
                }
                }
            }

        /* Publish pending cursor/window damage once per poll iteration.  When
         * requests already composited (XSync needs that before its reply),
         * this is a cheap no-op. */
        composite();

        /* Exit only after we've actually served a session. Exiting when no
         * client has connected yet would kill the server before a freshly
         * spawned client (e.g. tinywm auto-starting xserver) can connect. */
        if (g_had_client && g_client_count == 0) {
            restore_console();
            close(listener);
            return 0;
        }
    }
}
