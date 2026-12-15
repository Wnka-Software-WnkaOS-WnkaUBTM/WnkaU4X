/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "boot/bootinfo.h"

// The GOP framebuffer is owned by the console until a graphics client takes
// over.  This module publishes the raw geometry/physical address so LSSFWO can
// hand a real framebuffer to ring 3 without going through the old compositor.
namespace gfx::framebuffer {

struct Info {
    u64 phys_base;
    u32 width;
    u32 height;
    u32 stride;      // pixels per scan line
    u32 pixel_format;
    u64 size_bytes;
};

bool available();
Info info();

} // namespace gfx::framebuffer
