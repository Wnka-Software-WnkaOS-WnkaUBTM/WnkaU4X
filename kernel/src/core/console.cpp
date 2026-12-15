/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "console/console.h"
#include "arch/fastcopy.h"
#include "arch/sse.h"
#include "core/format.h"
#include "console/font8x16.h"
#include "core/string.h"
#include "mm/mm.h"

namespace console {

namespace {

// Classic terminal look: light gray text on a pure black background.
constexpr u32 DEFAULT_FG = 0x00C0C0C0;
constexpr u32 DEFAULT_BG = 0x00000000;
constexpr u32 GLYPH_W = 8;
constexpr u32 GLYPH_H = 16;

const wnk::FramebufferInfo* g_info = nullptr;
u32* g_fb = nullptr;
usize g_pitch_bytes = 0;
u32 g_cols = 0;
u32 g_rows = 0;
u32 g_col = 0;
u32 g_row = 0;
u32 g_fg = DEFAULT_FG;
u32 g_bg = DEFAULT_BG;
bool g_ready = false;
bool g_batched = false;
u32 g_graphics_refs = 0;
u64 g_graphics_owner = 0;

// Minimal ANSI output parser (CSI sequences only).  Used by the full-screen
// editor and by the `color` command.
// Supported: ESC [ row ; col H/f, ESC [ 2 J, ESC [ 2 K, and SGR ESC [ ... m
// (reset, 30-37/40-47, 90-97/100-107, bold=1, reverse=7).
constexpr usize ANSI_PARAM_MAX = 8;
u8 g_ansi_state = 0; // 0 = text, 1 = after ESC, 2 = inside CSI
bool g_ansi_private = false; // ESC [ ? ... h/l (DEC private mode)
u32 g_ansi_param[ANSI_PARAM_MAX] = {};
u8 g_ansi_param_count = 1;
u8 g_ansi_index = 0;

const u32 ANSI_PALETTE[8] = {
    0x00000000, 0x00AA0000, 0x0000AA00, 0x00AA5500,
    0x000000AA, 0x00AA00AA, 0x00AAAAAA, 0x00AAAAAA,
};
const u32 ANSI_BRIGHT[8] = {
    0x00555555, 0x00FF5555, 0x0000FF00, 0x00FFFF55,
    0x000055FF, 0x00FF00FF, 0x0000FFFF, 0x00FFFFFF,
};

void apply_sgr() {
    for (u8 i = 0; i < g_ansi_param_count; ++i) {
        const u32 p = g_ansi_param[i];
        if (p == 0) {
            g_fg = DEFAULT_FG;
            g_bg = DEFAULT_BG;
        } else if (p == 1) {
            // Bold: brighten the current foreground colour.
            for (u32 c = 0; c < 8; ++c) {
                if (g_fg == ANSI_PALETTE[c]) {
                    g_fg = ANSI_BRIGHT[c];
                    break;
                }
            }
        } else if (p == 7) {
            const u32 swap = g_fg;
            g_fg = g_bg;
            g_bg = swap;
        } else if (p >= 30 && p <= 37) {
            g_fg = ANSI_PALETTE[p - 30];
        } else if (p >= 40 && p <= 47) {
            g_bg = ANSI_PALETTE[p - 40];
        } else if (p >= 90 && p <= 97) {
            g_fg = ANSI_BRIGHT[p - 90];
        } else if (p >= 100 && p <= 107) {
            g_bg = ANSI_BRIGHT[p - 100];
        }
    }
}

// Shadow framebuffer in cached system RAM. All rendering goes here first;
// only rows touched since the last flush are copied to the (slow, MMIO)
// real framebuffer. Without a shadow (early boot), drawing is direct.
u32* g_shadow = nullptr;

// Per-row dirty map instead of one bounding range: console scrolling damages
// small areas in different places (cursor + window), and a bounding box
// would force many untouched rows to be copied to the framebuffer.
constexpr u32 DIRTY_MAX_ROWS = 4096;
u8 g_dirty_rows[DIRTY_MAX_ROWS / 8];
bool g_dirty = false;

// Row pointer for drawing: shadow when present, framebuffer otherwise.
u32* draw_row(u32 y) {
    if (g_shadow != nullptr) {
        return reinterpret_cast<u32*>(reinterpret_cast<u8*>(g_shadow) +
                                      y * g_pitch_bytes);
    }
    return reinterpret_cast<u32*>(reinterpret_cast<u8*>(g_fb) +
                                  y * g_pitch_bytes);
}

void mark_dirty(u32 y0, u32 y1) {
    if (g_shadow == nullptr) return;
    const u32 last = g_info->height - 1;
    if (y0 > last) return;
    if (y1 > last) y1 = last;
    if (y1 >= DIRTY_MAX_ROWS) y1 = DIRTY_MAX_ROWS - 1;
    for (u32 y = y0; y <= y1; ++y) {
        g_dirty_rows[y >> 3] |= static_cast<u8>(1u << (y & 7));
    }
    g_dirty = true;
}

bool row_dirty(u32 y) {
    return (g_dirty_rows[y >> 3] & static_cast<u8>(1u << (y & 7))) != 0;
}

// Graphics clients draw straight into the real framebuffer. Marking every row
// dirty keeps the shadow terminal intact while suppressing its blits; the
// leave path can then restore the whole screen from that shadow.
void mark_all_rows_dirty() {
    if (g_info == nullptr) return;
    const u32 height = g_info->height < DIRTY_MAX_ROWS ? g_info->height
                                                       : DIRTY_MAX_ROWS;
    for (u32 y = 0; y < height; ++y) {
        g_dirty_rows[y >> 3] |= static_cast<u8>(1u << (y & 7));
    }
    g_dirty = true;
}

// Copies rows [y0, y0+count) from the shadow to the framebuffer. Unrolled
// 32-byte stores (4× u64): fewer transactions over the MMIO/WC bus is the
// main speed factor for scrolling on real hardware.
void blit_rows(u32 y0, u32 count) {
    const u32 w = g_info->width;
    for (u32 i = 0; i < count; ++i) {
        const u32* src = reinterpret_cast<u32*>(reinterpret_cast<u8*>(g_shadow) +
                                                (y0 + i) * g_pitch_bytes);
        u32* dst = reinterpret_cast<u32*>(reinterpret_cast<u8*>(g_fb) +
                                          (y0 + i) * g_pitch_bytes);
        if (sse::enabled()) {
            // Software fallback: copy u64 pairs
            const u64* src64 = reinterpret_cast<const u64*>(src);
            u64* dst64 = reinterpret_cast<u64*>(dst);
            usize words = (w + 1) / 2;
            for (usize j = 0; j < words; ++j) {
                dst64[j] = src64[j];
            }
            continue;
        }
        u32 x = 0;
        auto* src64 = reinterpret_cast<const u64*>(src);
        auto* dst64 = reinterpret_cast<u64*>(dst);
        for (; x + 8 <= w; x += 8) {
            dst64[x / 2 + 0] = src64[x / 2 + 0];
            dst64[x / 2 + 1] = src64[x / 2 + 1];
            dst64[x / 2 + 2] = src64[x / 2 + 2];
            dst64[x / 2 + 3] = src64[x / 2 + 3];
        }
        for (; x + 2 <= w; x += 2) dst64[x / 2] = src64[x / 2];
        for (; x < w; ++x) dst[x] = src[x];
    }
}

void shadow_flush() {
    // A graphics client owns the visible framebuffer. Keep accumulating the
    // terminal image in the shadow, but do not overwrite what it drew.
    if (g_shadow == nullptr || !g_dirty || g_graphics_refs != 0) return;

    // Coalesce consecutive dirty rows into runs so scrolling and small
    // rectangles each cost one contiguous blit.
    u32 y = 0;
    const u32 height = g_info->height < DIRTY_MAX_ROWS ? g_info->height
                                                       : DIRTY_MAX_ROWS;
    while (y < height) {
        if (!row_dirty(y)) {
            ++y;
            continue;
        }
        const u32 start = y;
        while (y < height && row_dirty(y)) ++y;
        blit_rows(start, y - start);
    }
    memset(g_dirty_rows, 0, sizeof(g_dirty_rows));
    g_dirty = false;
}

u32 pack(u32 rgb) {    // 0x00RRGGBB -> GOP byte order.
    if (g_info != nullptr && g_info->pixel_format == wnk::PIXEL_RGB) {
        return ((rgb & 0x000000FFu) << 16) |
               ((rgb & 0x0000FF00u)) |
               ((rgb & 0x00FF0000u) >> 16);
    }
    return rgb;
}

// Fast row write: fill w pixels with the packed color. Writes u64 pairs so
// write-combined MMIO coalesces bursts instead of one MMIO write per pixel.
void fill_row(u32* row, u32 w, u32 px) {
    // Software fallback: write u64 pairs
    const u64 pair = (static_cast<u64>(px) << 32) | px;
    u32 i = 0;
    auto* row64 = reinterpret_cast<u64*>(row);
    for (; i + 2 <= w; i += 2) {
        row64[i / 2] = pair; // requires pitch and x even; see callers
    }
    if (i < w) {
        row[i] = px;
    }
    if (i + 1 < w) {
        row[i + 1] = px;
    }
    for (; i < w; ++i) row[i] = px;
}

void fill_rect(u32 x, u32 y, u32 w, u32 h, u32 rgb) {
    if (g_fb == nullptr || g_info == nullptr) return;
    if (x >= g_info->width || y >= g_info->height) return;
    if (w > g_info->width - x) w = g_info->width - x;
    if (h > g_info->height - y) h = g_info->height - y;

    // Alignment gate: u64 stores are only safe when both the row start and
    // the column are 8-byte aligned. Fall back to u32 writes otherwise.
    const u32 px = pack(rgb);
    const bool aligned = (g_pitch_bytes % 8 == 0) && (x % 2 == 0);
    for (u32 yy = 0; yy < h; ++yy) {
        auto* row = draw_row(y + yy) + x;
        if (aligned) fill_row(row, w, px);
        else for (u32 i = 0; i < w; ++i) row[i] = px;
    }
    mark_dirty(y, y + h - 1);
}

void draw_glyph(char c, u32 col, u32 row, u32 fg, u32 bg) {
    if (g_fb == nullptr || g_info == nullptr) return;
    u8 ch = static_cast<u8>(c);
    if (ch < 32 || ch > 126) ch = '?';

    // Precompute packed colors once per glyph instead of per pixel.
    const u32 pfg = pack(fg);
    const u32 pbg = pack(bg);
    const u64 pfg2 = (static_cast<u64>(pfg) << 32) | pfg;
    const u64 pbg2 = (static_cast<u64>(pbg) << 32) | pbg;

    const u8* glyph = kFont8x16[ch - 32];
    const u32 x0 = col * GLYPH_W;
    auto* base = reinterpret_cast<u8*>(draw_row(row * GLYPH_H)) + x0 * 4;
    const bool aligned = (g_pitch_bytes % 8 == 0) && (x0 % 2 == 0);

    for (u32 y = 0; y < GLYPH_H; ++y) {
        u8 bits = glyph[y];
        auto* line = reinterpret_cast<u32*>(base + y * g_pitch_bytes);
        if (bits == 0) {
            // Solid background row: four u64 stores (8 pixels).
            if (aligned) {
                reinterpret_cast<u64*>(line)[0] = pbg2;
                reinterpret_cast<u64*>(line)[1] = pbg2;
                reinterpret_cast<u64*>(line)[2] = pbg2;
                reinterpret_cast<u64*>(line)[3] = pbg2;
            } else {
                for (u32 i = 0; i < GLYPH_W; ++i) line[i] = pbg;
            }
            continue;
        }
        if (bits == 0xFF) {
            if (aligned) {
                reinterpret_cast<u64*>(line)[0] = pfg2;
                reinterpret_cast<u64*>(line)[1] = pfg2;
                reinterpret_cast<u64*>(line)[2] = pfg2;
                reinterpret_cast<u64*>(line)[3] = pfg2;
            } else {
                for (u32 i = 0; i < GLYPH_W; ++i) line[i] = pfg;
            }
            continue;
        }
        for (u32 x = 0; x < GLYPH_W; ++x) {
            line[x] = (bits & (0x80u >> x)) != 0 ? pfg : pbg;
        }
    }
    mark_dirty(row * GLYPH_H, (row + 1) * GLYPH_H - 1);
}

void scroll() {
    if (g_rows == 0) return;
    usize line = static_cast<usize>(g_pitch_bytes) * GLYPH_H;
    usize move_bytes = line * (g_rows - 1);
    u32* dst = draw_row(0);
    u32* src = reinterpret_cast<u32*>(reinterpret_cast<u8*>(draw_row(0)) +
                                      line); // first pixel row of text row 1
    // memmove on cached shadow RAM is fast; on direct framebuffer it stays
    // the old (slow) path.
    memmove(dst, src, move_bytes);
    fill_rect(0, (g_rows - 1) * GLYPH_H, static_cast<u32>(g_info->width), GLYPH_H, g_bg);
    mark_dirty(0, g_rows * GLYPH_H - 1);
}

void newline() {
    g_col = 0;
    ++g_row;
    if (g_row >= g_rows) {
        scroll();
        g_row = g_rows - 1;
    }
}

} // namespace

void enable_shadow() {
    if (!g_ready || g_shadow != nullptr) return;
    const usize bytes = g_pitch_bytes * g_info->height;
    const usize pages = (bytes + 0xFFF) / 0x1000;
    const u64 phys = phys::alloc_pages(pages);
    if (phys == 0) return;
    // Kernel page tables are identity-mapped: the physical address is the
    // virtual address. Cached (default WB) attributes: shadow RAM.
    g_shadow = reinterpret_cast<u32*>(phys);
    memset(g_shadow, 0, bytes);
    // Prime the shadow with the current framebuffer content.
    memcpy(g_shadow, g_fb, bytes);
    mark_dirty(0, g_info->height - 1);
    shadow_flush();
}

bool init(const wnk::FramebufferInfo& fb) {
    if (fb.base_address == 0 || fb.width == 0 || fb.height == 0 ||
        fb.pixels_per_scan_line == 0) {
        return false;
    }

    g_info = &fb;
    g_fb = reinterpret_cast<u32*>(fb.base_address);
    g_pitch_bytes = static_cast<usize>(fb.pixels_per_scan_line) * 4;
    g_cols = static_cast<u32>(fb.width / GLYPH_W);
    g_rows = static_cast<u32>(fb.height / GLYPH_H);
    g_col = 0;
    g_row = 0;
    g_fg = DEFAULT_FG;
    g_bg = DEFAULT_BG;
    g_ready = (g_cols > 0 && g_rows > 0);

    if (g_ready) clear();
    return g_ready;
}

bool ready() { return g_ready; }

void clear() {
    if (!g_ready) return;
    fill_rect(0, 0, static_cast<u32>(g_info->width), static_cast<u32>(g_info->height), g_bg);
    g_col = 0;
    g_row = 0;
}

void set_color(u32 fg, u32 bg) {
    g_fg = fg;
    g_bg = bg;
}

void reset_colors() {
    g_fg = DEFAULT_FG;
    g_bg = DEFAULT_BG;
}

bool handle_ansi(char c) {
    if (g_ansi_state == 0) {
        if (static_cast<u8>(c) == 0x1B) {
            g_ansi_state = 1;
            return true;
        }
        return false;
    }
    if (g_ansi_state == 1) {
        if (c == '[') {
            g_ansi_state = 2;
            g_ansi_private = false;
            for (usize i = 0; i < ANSI_PARAM_MAX; ++i) g_ansi_param[i] = 0;
            g_ansi_param_count = 1;
            g_ansi_index = 0;
        } else {
            g_ansi_state = 0;
        }
        return true;
    }

    // BusyBox vi wraps itself in the alternate screen with ESC [ ? 1049 h/l.
    // Consume the private-mode marker instead of printing "?1049h" as text.
    if (c == '?') {
        g_ansi_private = true;
        return true;
    }

    // CSI state: collect numeric parameters separated by ';'.
    if (c >= '0' && c <= '9') {
        if (g_ansi_index < ANSI_PARAM_MAX) {
            g_ansi_param[g_ansi_index] =
                g_ansi_param[g_ansi_index] * 10 + static_cast<u32>(c - '0');
        }
        return true;
    }
    if (c == ';') {
        if (g_ansi_param_count < ANSI_PARAM_MAX) ++g_ansi_param_count;
        if (static_cast<usize>(g_ansi_index) + 1 < ANSI_PARAM_MAX) ++g_ansi_index;
        return true;
    }
    if (c >= 0x40 && c <= 0x7E) {
        // Final byte.
        const bool private_mode = g_ansi_private;
        g_ansi_state = 0;
        g_ansi_private = false;
        if (private_mode && (c == 'h' || c == 'l')) {
            return true; // alternate screen / cursor visibility: no local effect
        }
        if (c == 'H' || c == 'f') {
            u32 row = g_ansi_param[0] != 0 ? g_ansi_param[0] - 1 : 0;
            u32 col = g_ansi_param[1] != 0 ? g_ansi_param[1] - 1 : 0;
            if (row >= g_rows) row = g_rows - 1;
            if (col >= g_cols) col = g_cols - 1;
            g_row = row;
            g_col = col;
        } else if (c == 'J') {
            // vi clears with ESC [ J (0) at startup and ESC [ 2 J on redraw.
            clear();
        } else if (c == 'K') {
            fill_rect(0, g_row * GLYPH_H, static_cast<u32>(g_info->width),
                      GLYPH_H, g_bg);
            mark_dirty(g_row * GLYPH_H, (g_row + 1) * GLYPH_H - 1);
            if (g_ansi_param[0] == 2) g_col = 0;
        }
        else if (c == 'm') {
            apply_sgr();
        }
        return true;
    }
    g_ansi_state = 0;
    return true;
}

char putc_noflush(char c) {
    if (!g_ready) return c;
    if (handle_ansi(c)) return c;

    switch (c) {
        case '\n':
            newline();
            return c;
        case '\r':
            // Clear to the end of the row: overwriting a longer earlier line
            // (progress "\r" prints) would otherwise leave glyph residue.
            g_col = 0;
            fill_rect(0, g_row * GLYPH_H, static_cast<u32>(g_info->width),
                      GLYPH_H, g_bg);
            return c;
        case '\b':
            if (g_col > 0) {
                --g_col;
            } else if (g_row > 0) {
                --g_row;
                g_col = g_cols - 1;
            } else {
                return c;
            }
            draw_glyph(' ', g_col, g_row, g_fg, g_bg);
            return c;
        case '\t': {
            u32 next = (g_col + 8) & ~7u;
            while (g_col < next) putc_noflush(' ');
            return c;
        }
        default:
            break;
    }

    draw_glyph(c, g_col, g_row, g_fg, g_bg);
    ++g_col;
    if (g_col >= g_cols) newline();
    return c;
}

void out_byte(void* ctx, char c) {
    (void)ctx;
    putc_noflush(c);
}

void putc(char c) {
    putc_noflush(c);
    shadow_flush();
}

void puts(const char* s) {
    if (s == nullptr) return;
    while (*s != '\0') putc_noflush(*s++);
    // In batched mode the shell flushes before it blocks for input, so a
    // scrolling screenful costs one blit instead of one per printed line.
    if (!g_batched) shadow_flush();
}

void write(const char* s, usize len) {
    if (s == nullptr || len == 0) return;
    for (usize i = 0; i < len; ++i) putc_noflush(s[i]);
    if (!g_batched) shadow_flush();
}

void vprintf(const char* fmt, va_list ap) {
    if (!g_ready) return;
    format_v(out_byte, nullptr, fmt, ap);
    if (!g_batched) shadow_flush();
}

void printf(const char* fmt, ...) {
    if (!g_ready) return;
    va_list ap;
    va_start(ap, fmt);
    format_v(out_byte, nullptr, fmt, ap);
    va_end(ap);
    if (!g_batched) shadow_flush();
}

u32 columns() { return g_cols; }
u32 rows() { return g_rows; }

u32* draw_buffer() {
    if (g_fb == nullptr || g_info == nullptr) return nullptr;
    return draw_row(0);
}

u32 width() { return g_info != nullptr ? g_info->width : 0; }
u32 height() { return g_info != nullptr ? g_info->height : 0; }

u32 stride() {
    if (g_info == nullptr) return 0;
    return g_info->pixels_per_scan_line;
}

bool rgb_order() {
    return g_info != nullptr && g_info->pixel_format == wnk::PIXEL_RGB;
}

void invalidate(u32 top, u32 bottom) {
    if (g_info == nullptr) return;
    mark_dirty(top, bottom);
}

void flush() { shadow_flush(); }

bool enter_graphics(u64 owner) {
    // Without a shadow there is no way to keep a terminal image while a
    // graphics client owns the visible framebuffer.
    if (!g_ready || g_fb == nullptr || g_shadow == nullptr) return false;
    if (g_graphics_refs == 0) {
        g_graphics_owner = owner;
        mark_all_rows_dirty();
    }
    ++g_graphics_refs;
    return true;
}

bool leave_graphics(u64 owner) {
    if (g_graphics_refs == 0 || owner != g_graphics_owner) return false;
    if (--g_graphics_refs != 0) return true;
    g_graphics_owner = 0;
    // The client drew straight into the real framebuffer, so the cached
    // terminal image is no longer what was visible.  A fresh empty screen is
    // clearer than repainting stale shell output over the closed window.
    clear();
    shadow_flush();
    return true;
}

bool release_graphics(u64 owner) {
    if (g_graphics_refs == 0 || owner != g_graphics_owner) return false;
    g_graphics_refs = 0;
    g_graphics_owner = 0;
    // Same forced handoff for fault/Ctrl+C exits, where the client never had
    // a chance to call XCloseDisplay().
    clear();
    shadow_flush();
    return true;
}

bool graphics_active() { return g_graphics_refs != 0; }

bool present_rect(u32 x, u32 y, u32 w, u32 h, const u32* src, u32 src_stride) {
    if (!g_ready || g_fb == nullptr || src == nullptr || w == 0 || h == 0 ||
        src_stride < w) {
        return false;
    }
    if (x >= g_info->width || y >= g_info->height) return false;
    if (w > g_info->width - x || h > g_info->height - y) return false;

    const usize dst_stride_pixels = g_pitch_bytes / 4;
    for (u32 row = 0; row < h; ++row) {
        const u32* source = src + static_cast<usize>(row) * src_stride;
        u32* shadow_row = g_shadow == nullptr ? nullptr :
            g_shadow + static_cast<usize>(y + row) * dst_stride_pixels;
        u32* fb_row = g_fb + static_cast<usize>(y + row) * dst_stride_pixels;
        if (shadow_row != nullptr) {
            memcpy(shadow_row + x, source, w * 4);
        }
        // Even the present path belongs to the console: keep it out of MMIO
        // while a full-screen client owns the framebuffer.
        if (g_graphics_refs == 0) {
            memcpy(fb_row + x, source, w * 4);
        }
    }
    return true;
}

void set_batched(bool enabled) {
    g_batched = enabled;
    if (!enabled) shadow_flush();
}

} // namespace console
