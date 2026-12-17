/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "sys/input.h"
#include "arch/arch.h"
#include "core/diskops.h"
#include "core/log.h"
#include "drivers/mouse.h"

namespace {

input::Event g_queue[input::QUEUE_SIZE];
usize g_head = 0;
usize g_tail = 0;
usize g_gamepad_events = 0;

// HID keyboard usage id -> PS/2 set-1 scancode (Boot Protocol subset).
u8 usage_to_scancode(u8 usage) {
    static const u8 letters[26] = {
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24,
        0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14,
        0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
    };
    if (usage >= 0x04 && usage <= 0x1D) return letters[usage - 0x04];
    if (usage >= 0x1E && usage <= 0x27) {
        return static_cast<u8>(0x02 + (usage - 0x1E));
    }
    switch (usage) {
        case 0x28: return 0x1C; // Enter
        case 0x29: return 0x01; // Escape
        case 0x2A: return 0x0E; // Backspace
        case 0x2B: return 0x0F; // Tab
        case 0x2C: return 0x39; // Space
        case 0x2D: return 0x0C; // -
        case 0x2E: return 0x0D; // =
        case 0x2F: return 0x1A; // [
        case 0x30: return 0x1B; // ]
        case 0x31: return 0x2B; // backslash
        case 0x32: return 0x2B; // Non-US #/~ (maps to backslash on US set-1)
        case 0x33: return 0x27; // ;
        case 0x34: return 0x28; // '
        case 0x35: return 0x29; // `
        case 0x36: return 0x33; // ,
        case 0x37: return 0x34; // .
        case 0x38: return 0x35; // /
        case 0x64: return 0x56; // Non-US \| (key near right shift / left shift on 102-key)
        case 0x39: return 0x3A; // CapsLock
        case 0x3A: return 0x3B; // F1
        case 0x3B: return 0x3C; // F2
        case 0x3C: return 0x3D; // F3
        case 0x3D: return 0x3E; // F4
        case 0x3E: return 0x3F; // F5
        case 0x3F: return 0x40; // F6
        case 0x40: return 0x41; // F7
        case 0x41: return 0x42; // F8
        case 0x42: return 0x43; // F9
        case 0x43: return 0x44; // F10
        case 0x44: return 0x45; // F11
        case 0x45: return 0x46; // F12
        case 0x4F: return 0x4B; // Left
        case 0x50: return 0x50; // Right (approximated)
        case 0x51: return 0x48; // Down
        case 0x52: return 0x4D; // Up (approximated)
        default: return 0;
    }
}

} // namespace

namespace input {

void init() {
    g_head = 0;
    g_tail = 0;
    g_gamepad_events = 0;
    for (auto& event : g_queue) event = Event{};
}

bool publish(const Event& event) {
    const usize next = (g_head + 1) % QUEUE_SIZE;
    if (next == g_tail) return false; // full: drop, never block an IRQ
    g_queue[g_head] = event;
    g_head = next;
    return true;
}

bool poll(Event& event) {
    if (g_head == g_tail) return false;
    event = g_queue[g_tail];
    g_tail = (g_tail + 1) % QUEUE_SIZE;
    return true;
}

usize available() {
    return g_head >= g_tail ? g_head - g_tail
                            : QUEUE_SIZE - g_tail + g_head;
}

void clear() {
    g_head = 0;
    g_tail = 0;
}

u8 keyboard_usage_to_scancode(u8 usage) { return usage_to_scancode(usage); }

u8 modifier_to_scancode(u8 modifier_bit) {
    // HID modifier bitmap: LCtrl, LShift, LAlt, LGUI, RCtrl, RShift, RAlt.
    switch (modifier_bit) {
        case 0: return 0x1D;
        case 1: return 0x2A;
        case 2: return 0x38;
        case 4: return 0x1D;
        case 5: return 0x36;
        case 6: return 0x38;
        default: return 0; // GUI keys have no Boot Protocol mapping
    }
}

void dispatch() {
    Event event;
    while (poll(event)) {
        switch (event.type) {
            case Type::Key: {
                // Deferred shutdown hotkey during long disk operations.
                if (event.down && event.encoding == Encoding::HIDUsage &&
                    diskops::active()) {
                    const bool ctrl = (event.modifiers & 0x11u) != 0;
                    if (ctrl && (event.code == 0x13u || event.code == 0x15u)) {
                        const bool reboot = (event.code == 0x15u);
                        if (!diskops::shutdown_requested()) {
                            diskops::request_shutdown(reboot);
                            log::printf("\n[%s] requested - waiting for disk operation to finish...\n",
                                        reboot ? "reboot" : "shutdown");
                        }
                        break; // don't inject hotkey as normal key
                    }
                }
                u8 scancode = 0;
                if (event.encoding == Encoding::HIDUsage) {
                    scancode = usage_to_scancode(event.code);
                    if (scancode == 0) scancode = modifier_to_scancode(event.code);
                    if (scancode != 0 && !event.down) scancode |= 0x80;
                } else {
                    scancode = event.code; // PS/2 set-1 already has release bit
                }
                if (scancode != 0) keyboard::inject(scancode);
                break;
            }
            case Type::Pointer:
                mouse::inject(event.buttons, event.dx, event.dy);
                break;
            case Type::Gamepad:
                ++g_gamepad_events; // no consumer yet
                break;
        }
    }
}

bool selftest() {
    init();
    Event first;
    first.type = Type::Key;
    first.encoding = Encoding::HIDUsage;
    first.code = 0x04; // 'a'
    first.down = true;
    Event second = first;
    second.down = false;
    const bool ok = publish(first) && publish(second) && available() == 2 &&
                    keyboard_usage_to_scancode(0x04) == 0x1E &&
                    modifier_to_scancode(1) == 0x2A;
    // Do not dispatch here: the test must not inject synthetic keypresses.
    clear();
    log::printf("[input] queue %s, 'a'->0x%02x shift->0x%02x\n",
                ok ? "ok" : "FAILED", keyboard_usage_to_scancode(0x04),
                modifier_to_scancode(1));
    return ok;
}

} // namespace input