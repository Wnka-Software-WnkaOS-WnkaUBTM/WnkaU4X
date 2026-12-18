/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* wnka-term: small st-style terminal for the WnkaOS X11 layer.
 *
 * The client owns a kernel pty master, runs WnShellUX 0.01 (the native WnkaU4X
 * shell) on the slave side and renders a VT100/ANSI screen into an X11 window
 * with the built-in 8x16 VGA font.  Key presses are translated to bytes with
 * XLookupString and written back to the pty, so the shell's own line discipline
 * handles echo/editing.
 *
 * It is deliberately close to st's structure: a cell grid, a small escape
 * sequence state machine and a select/poll loop over the pty and X socket. */
#include <X11/Xlib.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef TIOCGPTN
#define TIOCGPTN 0x80045430UL
#endif
#ifndef TIOCSPTLCK
#define TIOCSPTLCK 0x40045431UL
#endif
#ifndef TIOCSWINSZ
#define TIOCSWINSZ 0x5414UL
#endif
/* WnkaOS-only syscall: run the in-kernel WnShellUX session on the PTY. */
#ifndef SYS_WNKA_SHELL
#define SYS_WNKA_SHELL 1104
#endif

#define COLS 80
#define ROWS 24
#define CELL_W 8
#define CELL_H 16

typedef struct {
    uint8_t ch;
    uint8_t fg;
    uint8_t bg;
} Cell;

static const uint32_t g_palette[16] = {
    0x000000, 0xaa0000, 0x00aa00, 0xaa5500,
    0x0000aa, 0xaa00aa, 0x00aaaa, 0xaaaaaa,
    0x555555, 0xff5555, 0x55ff55, 0xffff55,
    0x5555ff, 0xff55ff, 0x55ffff, 0xffffff,
};

static Cell g_grid[ROWS][COLS];
static int g_row;
static int g_col;
static int g_saved_row;
static int g_saved_col;
static uint8_t g_fg = 7;
static uint8_t g_bg = 0;
static int g_top;
static int g_bottom = ROWS - 1;
static int g_dirty = 1;
static unsigned char g_row_dirty[ROWS];
static int g_full_redraw = 1;
static int g_prev_cursor_row = -1;
static int g_prev_cursor_col = -1;

static uint32_t g_utf8;
static int g_utf8_left;

enum { ST_NORMAL, ST_ESC, ST_CSI, ST_OSC, ST_CHARSET };
static int g_state;
static int g_param[8];
static int g_param_count;
static int g_param_value;
static int g_private;

static void clear_cell(int row, int col) {
    g_grid[row][col].ch = ' ';
    g_grid[row][col].fg = g_fg;
    g_grid[row][col].bg = g_bg;
}

static void mark_row_dirty(int row) {
    if (row >= 0 && row < ROWS) g_row_dirty[row] = 1;
    g_dirty = 1;
}

static void mark_all_dirty(void) {
    for (int row = 0; row < ROWS; ++row) g_row_dirty[row] = 1;
    g_full_redraw = 1;
    g_dirty = 1;
}

static void clear_row(int row, int from, int to) {
    if (from < 0) from = 0;
    if (to > COLS) to = COLS;
    for (int col = from; col < to; ++col) clear_cell(row, col);
    mark_row_dirty(row);
}

static inline void copy_cells(Cell *dst, const Cell *src) {
    /* 80 cells * 2 bytes = 160 bytes. SSE2 is baseline on x86-64. */
    const char *s = (const char *)src;
    char *d = (char *)dst;
    __asm__ volatile(
        "movdqu   0(%1), %%xmm0\n\t"
        "movdqu  16(%1), %%xmm1\n\t"
        "movdqu  32(%1), %%xmm2\n\t"
        "movdqu  48(%1), %%xmm3\n\t"
        "movdqu  64(%1), %%xmm4\n\t"
        "movdqu  80(%1), %%xmm5\n\t"
        "movdqu  96(%1), %%xmm6\n\t"
        "movdqu 112(%1), %%xmm7\n\t"
        "movdqu %%xmm0,   0(%0)\n\t"
        "movdqu %%xmm1,  16(%0)\n\t"
        "movdqu %%xmm2,  32(%0)\n\t"
        "movdqu %%xmm3,  48(%0)\n\t"
        "movdqu %%xmm4,  64(%0)\n\t"
        "movdqu %%xmm5,  80(%0)\n\t"
        "movdqu %%xmm6,  96(%0)\n\t"
        "movdqu %%xmm7, 112(%0)\n\t"
        "movdqu 128(%1), %%xmm0\n\t"
        "movdqu 144(%1), %%xmm1\n\t"
        "movdqu %%xmm0, 128(%0)\n\t"
        "movdqu %%xmm1, 144(%0)\n\t"
        :
        : "r"(d), "r"(s)
        : "memory", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7");
}

static void scroll_up(int top, int bottom, int count) {
    if (count <= 0) return;
    if (count > bottom - top + 1) count = bottom - top + 1;
    for (int row = top; row <= bottom - count; ++row) {
        copy_cells(g_grid[row], g_grid[row + count]);
        mark_row_dirty(row);
    }
    for (int row = bottom - count + 1; row <= bottom; ++row) {
        clear_row(row, 0, COLS);
    }
    g_dirty = 1;
}

static void scroll_down(int top, int bottom, int count) {
    if (count <= 0) return;
    if (count > bottom - top + 1) count = bottom - top + 1;
    for (int row = bottom; row >= top + count; --row) {
        copy_cells(g_grid[row], g_grid[row - count]);
        mark_row_dirty(row);
    }
    for (int row = top; row < top + count; ++row) {
        clear_row(row, 0, COLS);
    }
    g_dirty = 1;
}

static void line_feed(void) {
    if (g_row == g_bottom) {
        scroll_up(g_top, g_bottom, 1);
    } else if (g_row < ROWS - 1) {
        ++g_row;
    }
}

static int cp866_for(uint32_t cp) {
    if (cp < 0x80) return (int)cp;
    if (cp == 0x401) return 0xf0; /* Ё */
    if (cp == 0x451) return 0xf1; /* ё */
    if (cp >= 0x410 && cp <= 0x42f) return 0x80 + (int)(cp - 0x410);
    if (cp >= 0x430 && cp <= 0x43f) return 0xa0 + (int)(cp - 0x430);
    if (cp >= 0x440 && cp <= 0x44f) return 0xe0 + (int)(cp - 0x440);
    return '?';
}

static void put_char(uint32_t cp) {
    if (g_col >= COLS) {
        g_col = 0;
        line_feed();
    }
    g_grid[g_row][g_col].ch = (uint8_t)cp866_for(cp);
    g_grid[g_row][g_col].fg = g_fg;
    g_grid[g_row][g_col].bg = g_bg;
    mark_row_dirty(g_row);
    ++g_col;
    g_dirty = 1;
}

static void erase_display(int mode) {
    if (mode == 0) {
        clear_row(g_row, g_col, COLS);
        for (int row = g_row + 1; row < ROWS; ++row) clear_row(row, 0, COLS);
    } else if (mode == 1) {
        for (int row = 0; row < g_row; ++row) clear_row(row, 0, COLS);
        clear_row(g_row, 0, g_col + 1);
    } else {
        for (int row = 0; row < ROWS; ++row) clear_row(row, 0, COLS);
    }
    g_dirty = 1;
}

static void erase_line(int mode) {
    if (mode == 0) clear_row(g_row, g_col, COLS);
    else if (mode == 1) clear_row(g_row, 0, g_col + 1);
    else clear_row(g_row, 0, COLS);
    g_dirty = 1;
}

static void sgr(void) {
    if (g_param_count == 0) {
        g_fg = 7;
        g_bg = 0;
        return;
    }
    for (int i = 0; i < g_param_count; ++i) {
        int value = g_param[i];
        if (value == 0) {
            g_fg = 7;
            g_bg = 0;
        } else if (value == 1) {
            if (g_fg < 8) g_fg = (uint8_t)(g_fg + 8);
        } else if (value == 22) {
            if (g_fg >= 8) g_fg = (uint8_t)(g_fg - 8);
        } else if (value >= 30 && value <= 37) {
            g_fg = (uint8_t)(value - 30);
        } else if (value >= 40 && value <= 47) {
            g_bg = (uint8_t)(value - 40);
        } else if (value >= 90 && value <= 97) {
            g_fg = (uint8_t)(value - 90 + 8);
        } else if (value >= 100 && value <= 107) {
            g_bg = (uint8_t)(value - 100 + 8);
        } else if (value == 39) {
            g_fg = 7;
        } else if (value == 49) {
            g_bg = 0;
        }
    }
}

static void set_param(int index, int value) {
    if (index >= 0 && index < 8) g_param[index] = value;
}

static void csi_dispatch(unsigned char final) {
    int first = g_param_count > 0 ? g_param[0] : 1;
    if (first == 0 && final != 'm') first = 1;
    switch (final) {
        case 'A':
            g_row -= first;
            if (g_row < g_top) g_row = g_top;
            break;
        case 'B':
            g_row += first;
            if (g_row > g_bottom) g_row = g_bottom;
            break;
        case 'C':
            g_col += first;
            if (g_col >= COLS) g_col = COLS - 1;
            break;
        case 'D':
            g_col -= first;
            if (g_col < 0) g_col = 0;
            break;
        case 'E':
            g_row += first;
            if (g_row > g_bottom) g_row = g_bottom;
            g_col = 0;
            break;
        case 'F':
            g_row -= first;
            if (g_row < g_top) g_row = g_top;
            g_col = 0;
            break;
        case 'G':
            g_col = first - 1;
            if (g_col < 0) g_col = 0;
            if (g_col >= COLS) g_col = COLS - 1;
            break;
        case 'd':
            g_row = first - 1;
            if (g_row < 0) g_row = 0;
            if (g_row >= ROWS) g_row = ROWS - 1;
            break;
        case 'H':
        case 'f': {
            int row = g_param_count > 0 && g_param[0] > 0 ? g_param[0] : 1;
            int col = g_param_count > 1 && g_param[1] > 0 ? g_param[1] : 1;
            g_row = row - 1;
            g_col = col - 1;
            if (g_row < 0) g_row = 0;
            if (g_row >= ROWS) g_row = ROWS - 1;
            if (g_col < 0) g_col = 0;
            if (g_col >= COLS) g_col = COLS - 1;
            break;
        }
        case 'J':
            erase_display(g_param_count > 0 ? g_param[0] : 0);
            break;
        case 'K':
            erase_line(g_param_count > 0 ? g_param[0] : 0);
            break;
        case 'L':
            scroll_down(g_row, g_bottom, first);
            break;
        case 'M':
            scroll_up(g_row, g_bottom, first);
            break;
        case 'P': {
            int count = first;
            if (count > COLS - g_col) count = COLS - g_col;
            for (int col = g_col; col < COLS - count; ++col) {
                g_grid[g_row][col] = g_grid[g_row][col + count];
            }
            clear_row(g_row, COLS - count, COLS);
            g_dirty = 1;
            break;
        }
        case '@': {
            int count = first;
            if (count > COLS - g_col) count = COLS - g_col;
            for (int col = COLS - 1; col >= g_col + count; --col) {
                g_grid[g_row][col] = g_grid[g_row][col - count];
            }
            clear_row(g_row, g_col, g_col + count);
            g_dirty = 1;
            break;
        }
        case 'S':
            scroll_up(g_top, g_bottom, first);
            break;
        case 'T':
            scroll_down(g_top, g_bottom, first);
            break;
        case 'r': {
            int top = g_param_count > 0 && g_param[0] > 0 ? g_param[0] : 1;
            int bottom =
                g_param_count > 1 && g_param[1] > 0 ? g_param[1] : ROWS;
            if (top < 1) top = 1;
            if (bottom > ROWS) bottom = ROWS;
            if (top < bottom) {
                g_top = top - 1;
                g_bottom = bottom - 1;
                g_row = 0;
                g_col = 0;
            }
            break;
        }
        case 's':
            g_saved_row = g_row;
            g_saved_col = g_col;
            break;
        case 'u':
            g_row = g_saved_row;
            g_col = g_saved_col;
            break;
        case 'm':
            sgr();
            break;
        default:
            break;
    }
    (void)g_private;
}

static void handle_cp(uint32_t cp) {
    if (g_state == ST_OSC) {
        if (cp == 0x07) g_state = ST_NORMAL;
        return;
    }
    if (g_state == ST_ESC) {
        if (cp == '[') {
            g_state = ST_CSI;
            g_param_count = 0;
            g_param_value = 0;
            g_private = 0;
        } else if (cp == ']') {
            g_state = ST_OSC;
        } else if (cp == '(' || cp == ')' || cp == '*' || cp == '+') {
            g_state = ST_CHARSET;
        } else {
            g_state = ST_NORMAL;
            if (cp == '7') {
                g_saved_row = g_row;
                g_saved_col = g_col;
            } else if (cp == '8') {
                g_row = g_saved_row;
                g_col = g_saved_col;
            } else if (cp == 'D') {
                line_feed();
            } else if (cp == 'M') {
                if (g_row == g_top) scroll_down(g_top, g_bottom, 1);
                else if (g_row > 0) --g_row;
            } else if (cp == 'E') {
                g_col = 0;
                line_feed();
            } else if (cp == 'c') {
                for (int row = 0; row < ROWS; ++row) clear_row(row, 0, COLS);
                g_row = g_col = 0;
                g_top = 0;
                g_bottom = ROWS - 1;
                g_dirty = 1;
            }
        }
        return;
    }
    if (g_state == ST_CHARSET) {
        g_state = ST_NORMAL;
        return;
    }
    if (g_state == ST_CSI) {
        if (cp >= '0' && cp <= '9') {
            g_param_value = g_param_value * 10 + (int)(cp - '0');
            return;
        }
        if (cp == ';') {
            set_param(g_param_count++, g_param_value);
            g_param_value = 0;
            return;
        }
        if (cp == '?') {
            g_private = 1;
            return;
        }
        if (cp >= 0x40 && cp <= 0x7e) {
            set_param(g_param_count++, g_param_value);
            g_param_value = 0;
            csi_dispatch((unsigned char)cp);
            g_state = ST_NORMAL;
            return;
        }
        /* Intermediate bytes are ignored. */
        return;
    }

    if (cp == 0x1b) {
        g_state = ST_ESC;
    } else if (cp == '\n') {
        line_feed();
        g_dirty = 1;
    } else if (cp == '\r') {
        g_col = 0;
    } else if (cp == '\b') {
        if (g_col > 0) --g_col;
    } else if (cp == '\t') {
        int next = (g_col / 8 + 1) * 8;
        if (next >= COLS) next = COLS - 1;
        g_col = next;
    } else if (cp == 0x07) {
        /* bell */
    } else if (cp >= 0x20 && cp != 0x7f) {
        put_char(cp);
    }
}

static void feed(unsigned char byte) {
    if (g_utf8_left > 0) {
        if ((byte & 0xc0) == 0x80) {
            g_utf8 = (g_utf8 << 6) | (uint32_t)(byte & 0x3f);
            if (--g_utf8_left == 0) handle_cp(g_utf8);
            return;
        }
        g_utf8_left = 0;
        handle_cp('?');
    }
    if (byte < 0x80) {
        handle_cp(byte);
    } else if ((byte & 0xe0) == 0xc0) {
        g_utf8 = (uint32_t)(byte & 0x1f);
        g_utf8_left = 1;
    } else if ((byte & 0xf0) == 0xe0) {
        g_utf8 = (uint32_t)(byte & 0x0f);
        g_utf8_left = 2;
    } else if ((byte & 0xf8) == 0xf0) {
        g_utf8 = (uint32_t)(byte & 0x07);
        g_utf8_left = 3;
    } else {
        handle_cp('?');
    }
}

static void render_row(Display *dpy, Window window, GC gc, int row) {
    int col = 0;
    while (col < COLS) {
        uint8_t bg = g_grid[row][col].bg;
        int start = col;
        while (col < COLS && g_grid[row][col].bg == bg) ++col;
        (void)XSetForeground(dpy, gc, g_palette[bg]);
        (void)XFillRectangle(dpy, window, gc, start * CELL_W,
                             row * CELL_H, (unsigned)(col - start) * CELL_W,
                             CELL_H);
    }
    col = 0;
    while (col < COLS) {
        uint8_t fg = g_grid[row][col].fg;
        int start = col;
        char text[COLS];
        int length = 0;
        while (col < COLS && g_grid[row][col].fg == fg) {
            text[length++] = (char)g_grid[row][col].ch;
            ++col;
        }
        (void)XSetForeground(dpy, gc, g_palette[fg]);
        (void)XWnkDrawText8(dpy, window, gc, start * CELL_W, row * CELL_H,
                            text, length);
    }
}

static void render(Display *dpy, Window window, GC gc) {
    /* Redraw previous cursor row (cursor moved) and any dirty rows. */
    if (g_prev_cursor_row >= 0 && g_prev_cursor_row < ROWS)
        mark_row_dirty(g_prev_cursor_row);
    if (g_row >= 0 && g_row < ROWS)
        mark_row_dirty(g_row);

    int painted = 0;
    for (int row = 0; row < ROWS; ++row) {
        if (!g_full_redraw && !g_row_dirty[row]) continue;
        render_row(dpy, window, gc, row);
        g_row_dirty[row] = 0;
        painted = 1;
    }
    /* Block cursor, drawn in the foreground colour. */
    if (g_row >= 0 && g_row < ROWS && g_col >= 0 && g_col < COLS) {
        (void)XSetForeground(dpy, gc, g_palette[g_fg]);
        (void)XFillRectangle(dpy, window, gc, g_col * CELL_W, g_row * CELL_H,
                             CELL_W, CELL_H);
        uint8_t ch = g_grid[g_row][g_col].ch;
        if (ch != ' ') {
            char text = (char)ch;
            (void)XSetForeground(dpy, gc, g_palette[g_grid[g_row][g_col].bg]);
            (void)XWnkDrawText8(dpy, window, gc, g_col * CELL_W,
                                g_row * CELL_H, &text, 1);
        }
        painted = 1;
    }
    if (painted) (void)XFlush(dpy);
    g_prev_cursor_row = g_row;
    g_prev_cursor_col = g_col;
    g_full_redraw = 0;
    g_dirty = 0;
}

static int open_pty(char *slave_path, size_t capacity) {
    int master = open("/dev/ptmx", O_RDWR | O_NONBLOCK);
    if (master < 0) return -1;
    unsigned int number = 0;
    int unlock = 0;
    if (ioctl(master, TIOCGPTN, &number) != 0 ||
        ioctl(master, TIOCSPTLCK, &unlock) != 0) {
        close(master);
        return -1;
    }
    snprintf(slave_path, capacity, "/dev/pts/%u", number);
    struct winsize size;
    memset(&size, 0, sizeof(size));
    size.ws_row = ROWS;
    size.ws_col = COLS;
    size.ws_xpixel = COLS * CELL_W;
    size.ws_ypixel = ROWS * CELL_H;
    (void)ioctl(master, TIOCSWINSZ, &size);
    return master;
}

static pid_t spawn_shell(Display *dpy, const char *slave_path, int master) {
    pid_t child = fork();
    if (child != 0) return child;
    /* The in-kernel shell never reads X events.  Holding a duplicate of the
     * terminal's X socket here keeps the server from seeing EOF when the
     * window closes, leaving a zombie terminal behind. */
    close(XConnectionNumber(dpy));
    close(master);
    int slave = open(slave_path, O_RDWR);
    if (slave < 0) _exit(126);
    (void)ioctl(slave, 0x540e /* TIOCSCTTY */, 0);
    if (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0) {
        _exit(127);
    }
    if (slave > 2) close(slave);
    /* Run the real WnkaU4X shell from kernel/src/core/shell.cpp with its
     * input/output bound to this PTY slave.  No BusyBox ash, no second ELF. */
    (void)syscall(SYS_WNKA_SHELL, 0, 1);
    _exit(127);
}

int main(void) {
    for (int row = 0; row < ROWS; ++row) clear_row(row, 0, COLS);

    printf("WNKA-TERM-READY\n");
    fflush(stdout);

    Display *dpy = XOpenDisplay(0);
    if (dpy == NULL) {
        printf("WNKA-TERM-FAIL display\n");
        return 1;
    }
    const int width = COLS * CELL_W;
    const int height = ROWS * CELL_H;
    Window root = DefaultRootWindow(dpy);
    int window_x = 620;
    int window_y = 380;
    const char *env_x = getenv("WNKA_TERM_X");
    const char *env_y = getenv("WNKA_TERM_Y");
    if (env_x != NULL && env_x[0] != '\0') window_x = atoi(env_x);
    if (env_y != NULL && env_y[0] != '\0') window_y = atoi(env_y);
    const char *title = getenv("WNKA_TERM_TITLE");
    if (title == NULL || title[0] == '\0') title = "TERMINAL";
    Window window = XCreateSimpleWindow(dpy, root, window_x, window_y,
                                        (unsigned)width, (unsigned)height, 1,
                                        0x404040, 0x000000);
    if (window == None) {
        printf("WNKA-TERM-FAIL window\n");
        return 1;
    }
    (void)XWnkSetWindowTitle(dpy, window, title);
    printf("WNKA-TERM-WINDOW x=%d y=%d title=%s\n", window_x, window_y,
           title);
    fflush(stdout);
    (void)XSelectInput(dpy, window, ExposureMask | KeyPressMask);
    if (!XMapWindow(dpy, window)) {
        printf("WNKA-TERM-FAIL map\n");
        return 1;
    }
    GC gc = XCreateGC(dpy, window, 0, NULL);
    if (gc == None) {
        printf("WNKA-TERM-FAIL gc\n");
        return 1;
    }

    char slave_path[32];
    int master = open_pty(slave_path, sizeof(slave_path));
    if (master < 0) {
        printf("WNKA-TERM-FAIL pty errno=%d\n", errno);
        return 1;
    }
    pid_t child = spawn_shell(dpy, slave_path, master);
    if (child < 0) {
        printf("WNKA-TERM-FAIL fork errno=%d\n", errno);
        return 1;
    }
    printf("WNKA-TERM-SHELL pty=%s pid=%d\n", slave_path, (int)child);
    fflush(stdout);

    int running = 1;
    int child_exited = 0;
    KeyCode quit_key = XKeysymToKeycode(dpy, XStringToKeysym("q"));
    while (running) {
        struct pollfd fds[2];
        fds[0].fd = XConnectionNumber(dpy);
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = master;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        if (g_dirty) render(dpy, window, gc);

        int ready = poll(fds, 2, 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int status = 0;
        pid_t reaped = waitpid(child, &status, WNOHANG);
        if (reaped == child) {
            child_exited = 1;
            /* Keep draining the master below: the child may have left output
             * in the PTY that has not been rendered yet. */
        }

        if ((fds[0].revents & POLLIN) != 0) {
            while (XPending(dpy) > 0) {
                XEvent event;
                XNextEvent(dpy, &event);
                if (event.type == Expose) {
                    mark_all_dirty();
                } else if (event.type == KeyPress) {
                    char buffer[8];
                    KeySym symbol = 0;
                    int length = XLookupString(&event.xkey, buffer,
                                               (int)sizeof(buffer), &symbol,
                                               NULL);
                    if ((event.xkey.state & ControlMask) != 0 &&
                        event.xkey.keycode == quit_key) {
                        running = 0;
                        break;
                    }
                    if (length > 0) {
                        (void)write(master, buffer, (size_t)length);
                    } else if (symbol == XK_Escape) {
                        const char escape = 0x1b;
                        (void)write(master, &escape, 1);
                    }
                }
            }
        }

        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            for (;;) {
                unsigned char buffer[256];
                ssize_t got = read(master, buffer, sizeof(buffer));
                if (got > 0) {
                    for (ssize_t i = 0; i < got; ++i) feed(buffer[i]);
                    g_dirty = 1;
                    continue;
                }
                if (got == 0) {
                    child_exited = 1;
                    running = 0;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    /* Master drained; a reaped child's output is complete. */
                    if (child_exited) running = 0;
                } else if (errno != EINTR) {
                    child_exited = 1;
                    running = 0;
                }
                break;
            }
        }
    }

    if (!child_exited) {
        int status = 0;
        (void)waitpid(child, &status, WNOHANG);
    }
    close(master);
    XCloseDisplay(dpy);
    printf("WNKA-TERM-EXIT\n");
    fflush(stdout);
    return 0;
}
