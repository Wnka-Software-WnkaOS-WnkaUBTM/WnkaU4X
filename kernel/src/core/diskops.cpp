/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/diskops.h"

#include "drivers/usb_hid.h"
#include "sys/input.h"

namespace diskops {

namespace {
State g_state;
}

void begin(const char* name, u64 total) {
    g_state.active = true;
    g_state.name = name;
    g_state.percent = 0;
    g_state.done = 0;
    g_state.total = total;
    // keep shutdown_pending flags as-is (may have been requested earlier)
}

void progress(u64 done, u64 total) {
    g_state.done = done;
    g_state.total = total;
    if (total == 0) {
        g_state.percent = 100;
    } else {
        u64 p = (done * 100u) / total;
        if (p > 100) p = 100;
        g_state.percent = static_cast<u32>(p);
    }
    // Pump USB HID so deferred shutdown hotkeys (Ctrl+P/Ctrl+R) can be detected
    // during long synchronous disk operations (e.g. mkfs).
    static u32 last_poll_percent = 0xFFFFFFFFu;
    if (g_state.percent != last_poll_percent) {
        last_poll_percent = g_state.percent;
        usb::hid::poll_input();
    }
}

void end() {
    g_state.active = false;
    g_state.name = nullptr;
    g_state.percent = 100;
    g_state.done = g_state.total;
}

bool active() { return g_state.active; }

State snapshot() { return g_state; }

void request_shutdown(bool reboot) {
    g_state.shutdown_pending = true;
    g_state.shutdown_reboot = reboot;
}

bool shutdown_requested() { return g_state.shutdown_pending; }
bool shutdown_is_reboot() { return g_state.shutdown_reboot; }
void clear_shutdown_request() {
    g_state.shutdown_pending = false;
    g_state.shutdown_reboot = false;
}

void poll_shutdown_hotkey() {
    input::Event ev;
    while (input::poll(ev)) {
        if (ev.type != input::Type::Key || !ev.down) continue;
        if (ev.encoding != input::Encoding::HIDUsage) continue;
        const bool ctrl = (ev.modifiers & 0x11u) != 0; // LCtrl or RCtrl
        if (!ctrl) continue;
        // HID usage: 0x13 = P, 0x15 = R
        if (ev.code == 0x13u) {
            request_shutdown(false);
        } else if (ev.code == 0x15u) {
            request_shutdown(true);
        }
    }
}

} // namespace diskops
