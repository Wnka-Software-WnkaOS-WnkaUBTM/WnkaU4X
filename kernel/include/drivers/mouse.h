/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// PS/2 auxiliary device (mouse) driver.
//
// Packets are decoded in the IRQ12 handler.  Relative motion accumulates
// until read() is called; `x`/`y` in the snapshot are the accumulated deltas
// since the previous read.  dy is positive when the mouse moves up.
namespace mouse {

struct State {
    i32 dx = 0;
    i32 dy = 0;
    u8 buttons = 0; // bit 0 left, bit 1 right, bit 2 middle
};

void init();
bool present();
void on_irq();
// Feeds a PS/2-style packet from the USB HID boot-mouse driver.
void inject(u8 flags, i8 dx, i8 dy);

// Returns and clears the accumulated motion.  Buttons reflect the last
// packet.  Safe to call from normal kernel context.
State read();

u32 packets();

} // namespace mouse
