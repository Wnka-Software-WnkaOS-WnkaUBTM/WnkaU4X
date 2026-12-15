/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/bootsplash.h"

#include "boot/bootinfo.h"
#include "boot/kernel.h"
#include "console/console.h"
#include "core/config.h"
#include "core/log.h"
#include "core/string.h"
#include "fs/vfs.h"

namespace bootsplash {
namespace {

bool g_active = false;

void draw_bgra(const u8* pixels, u32 w, u32 h) {
    const wnk::BootInfo& bi = kernel::bootinfo();
    if ((bi.flags & wnk::FLAG_FB_VALID) == 0) return;
    const wnk::FramebufferInfo& fb = bi.framebuffer;
    if (fb.base_address == 0 || fb.width == 0 || fb.height == 0) return;

    const u32 fb_w = static_cast<u32>(fb.width);
    const u32 fb_h = static_cast<u32>(fb.height);
    const u32 fb_pitch = static_cast<u32>(fb.pixels_per_scan_line);
    volatile u32* dst = reinterpret_cast<volatile u32*>(static_cast<usize>(fb.base_address));

    // Clear to black.
    for (u32 y = 0; y < fb_h; ++y) {
        for (u32 x = 0; x < fb_w; ++x) {
            dst[y * fb_pitch + x] = 0x00000000u;
        }
    }

    const u32 iw = w;
    const u32 ih = h;
    const u32 ox = fb_w > iw ? (fb_w - iw) / 2 : 0;
    const u32 oy = fb_h > ih ? (fb_h - ih) / 2 : 0;
    const u32 dw = iw < fb_w ? iw : fb_w;
    const u32 dh = ih < fb_h ? ih : fb_h;
    const u32 sx0 = iw > fb_w ? (iw - fb_w) / 2 : 0;
    const u32 sy0 = ih > fb_h ? (ih - fb_h) / 2 : 0;

    for (u32 y = 0; y < dh; ++y) {
        const u32 sy = sy0 + y;
        for (u32 x = 0; x < dw; ++x) {
            const u32 sx = sx0 + x;
            const u8* p = pixels + (static_cast<usize>(sy) * iw + sx) * 4;
            const u32 b = p[0];
            const u32 g = p[1];
            const u32 r = p[2];
            dst[(oy + y) * fb_pitch + (ox + x)] = (r << 16) | (g << 8) | b;
        }
    }
}

} // namespace

void show() {
    // Config: /cfg/sys/bootsp.cfg btsp_screen=1/0
    if (!config::read_bool("/cfg/sys/bootsp.cfg", "btsp_screen", true)) {
        return;
    }

    // Load preconverted BGRA (from VFS). Prefer cfg path, then root.
    const char* paths[] = {
        "/cfg/sys/bootsplash.bgra",
        "/bootsplash.bgra",
        "/boot/bootsplash.bgra",
    };
    vfs::Node* node = nullptr;
    for (const char* p : paths) {
        node = vfs::resolve(p);
        if (node != nullptr && node->type == vfs::NodeType::File &&
            node->data != nullptr && node->size >= 12) {
            break;
        }
        node = nullptr;
    }
    if (node == nullptr) {
        log::printf("[bootsp] bootsplash.bgra not found (btsp_screen enabled)\n");
        return;
    }

    const u8* data = reinterpret_cast<const u8*>(node->data);
    u32 magic = 0, w = 0, h = 0;
    memcpy(&magic, data + 0, 4);
    memcpy(&w, data + 4, 4);
    memcpy(&h, data + 8, 4);
    const u32 expected_magic = 0x31505342u; /* 'BSP1' */
    if (magic != expected_magic || w == 0 || h == 0) {
        log::printf("[bootsp] bad bootsplash.bgra header\n");
        return;
    }
    const usize need = static_cast<usize>(12) + static_cast<usize>(w) * static_cast<usize>(h) * 4;
    if (node->size < need) {
        log::printf("[bootsp] truncated bootsplash.bgra\n");
        return;
    }

    log::printf("[bootsp] showing bootsplash %ux%u\n",
                static_cast<unsigned>(w), static_cast<unsigned>(h));
    // Draw splash before hiding console output.
    draw_bgra(data + 12, w, h);
    g_active = true;
    log::console_output(false);
}

void finish() {
    if (!g_active) return;
    g_active = false;
    log::console_output(true);
    console::clear();
}

} // namespace bootsplash
