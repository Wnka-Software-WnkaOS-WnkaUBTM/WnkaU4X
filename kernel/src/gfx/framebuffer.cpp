/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "gfx/framebuffer.h"
#include "boot/kernel.h"

namespace gfx::framebuffer {

bool available() {
    const auto& bi = kernel::bootinfo();
    return (bi.flags & wnk::FLAG_FB_VALID) != 0 &&
           bi.framebuffer.base_address != 0 &&
           bi.framebuffer.width != 0 && bi.framebuffer.height != 0 &&
           bi.framebuffer.pixels_per_scan_line != 0;
}

Info info() {
    Info result{};
    if (!available()) return result;

    const auto& fb = kernel::bootinfo().framebuffer;
    result.phys_base = fb.base_address;
    result.width = static_cast<u32>(fb.width);
    result.height = static_cast<u32>(fb.height);
    result.stride = static_cast<u32>(fb.pixels_per_scan_line);
    result.pixel_format = fb.pixel_format;
    result.size_bytes = result.stride * result.height * 4ull;
    return result;
}

} // namespace gfx::framebuffer
