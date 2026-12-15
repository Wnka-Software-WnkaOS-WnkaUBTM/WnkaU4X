/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// EDID parser for the blob captured by the bootloader from the UEFI EDID
// protocol (BootInfo v5).  If no EDID is available the GOP framebuffer from
// BootInfo remains the display source; this driver never probes video
// hardware directly.
namespace edid {

struct Info {
    bool present = false;
    u8 version = 0;
    u8 revision = 0;
    char manufacturer[4] = {};
    u16 product_code = 0;
    u32 serial = 0;
    u16 year = 0;
    u8 week = 0;
    u8 width_cm = 0;
    u8 height_cm = 0;
    u32 preferred_width = 0;
    u32 preferred_height = 0;
    u32 preferred_clock_khz = 0;
    u8 extensions = 0;
    char monitor_name[32] = {};
};

void detect();
const Info& info();
void print();

} // namespace edid