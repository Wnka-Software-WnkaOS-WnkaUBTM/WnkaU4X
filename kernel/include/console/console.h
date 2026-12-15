/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "boot/bootinfo.h"
#include <cstdarg>

namespace console {

bool init(const wnk::FramebufferInfo& fb);

// Allocates the shadow framebuffer in system RAM (requires phys::init).
// Until then all drawing is direct to the framebuffer.
void enable_shadow();
// Pushes dirty shadow rows to the real framebuffer.
void flush();
// In batched mode printf/puts only mark the shadow dirty; the caller flushes
// before blocking.  The shell enables this so a scrolling screen costs one
// framebuffer blit instead of one per line.  Off by default (boot logs are
// shown immediately, which keeps early hangs diagnosable).
void set_batched(bool enabled);
bool ready();

void clear();
void set_color(u32 fg, u32 bg);
// Restores the default light-gray-on-black palette (also used by SGR 0).
void reset_colors();
void putc(char c);
void puts(const char* s);
// Length-bounded output.  Unlike puts(), this never reads past `length`, so
// user buffers that are not NUL-terminated are safe.
void write(const char* s, usize len);
void vprintf(const char* fmt, va_list ap);
void printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

u32 columns();
u32 rows();

// Raw framebuffer access used by the graphics library.  The returned buffer
// is the shadow (cached RAM) when one exists, otherwise the real
// framebuffer.  Pixels are stored in the framebuffer's native order; use
// rgb_order() to decide whether 0x00RRGGBB needs byte swapping.
u32* draw_buffer();
u32 width();
u32 height();
u32 stride();
bool rgb_order();
// Marks rows [top, bottom] as changed so the next flush copies them out.
void invalidate(u32 top, u32 bottom);

// Video-mode ownership for full-screen graphics clients. While graphics mode
// is active, console output still updates the shadow buffer but never reaches
// the real framebuffer; leave_graphics()/release_graphics() clear and repaint a
// fresh text screen. Ownership is tied to the task that called
// enter_graphics(), so an exiting forked child (for example a terminal window)
// cannot steal the display from a server that is still running.
bool enter_graphics(u64 owner);
bool leave_graphics(u64 owner);
bool release_graphics(u64 owner);
bool graphics_active();

// Rectangular present path for the future graphics client. Copies only [x,x+w)
// of rows [y,y+h) from `src` (native framebuffer pixel order, `src_stride` in
// pixels) into the shadow and the real framebuffer. Does not disturb the
// existing row-based invalidate/flush API. Returns false on invalid bounds.
bool present_rect(u32 x, u32 y, u32 w, u32 h, const u32* src, u32 src_stride);

} // namespace console
