/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "drivers/usb.h"

// USB HID Boot Protocol (keyboard report = 8 bytes, mouse = 4 bytes).
namespace usb {
namespace hid {

struct Report {
    u8 bytes[8] = {};
    u16 length = 0;
    u8 protocol = 0; // 1 = boot keyboard, 2 = boot mouse
    // Owned by the USB core; re-submitted after every completed report.
    void* transfer = nullptr;
    bool completed = false;
    void* device = nullptr;      // owning device, for canonical lookup
};

// Configures boot protocol, SET_IDLE and the interrupt IN endpoint.
bool init(Controller& controller, Device& device, Report& report);

// Releases every armed HID transfer. Called before a port rescan so stale
// interrupt queues do not outlive the device addresses they belong to.
void reset();

// Polls the interrupt endpoint. Returns true when a fresh report arrived.
bool poll(Controller& controller, Device& device, Report& report);

// Enumerate on first use and deliver pending reports to the input subsystem.
// Safe to call from the login/shell wait loops.
void poll_input();

// Decodes a boot keyboard report into a PS/2-like set-1 scancode and feeds
// the existing keyboard input path. Returns true if a key was released.
bool inject_keyboard(const Report& report);

// Decodes a boot mouse report into the existing PS/2 mouse path.
void inject_mouse(const Report& report);

} // namespace hid
} // namespace usb