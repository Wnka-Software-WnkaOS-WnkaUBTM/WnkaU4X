/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Unified kernel input event format. USB HID, PS/2 and future gamepads all
// publish through this queue; none of them touches another driver's internals.
namespace input {

enum class Type : u8 { Key, Pointer, Gamepad };
enum class Encoding : u8 { HIDUsage, PS2Set1 };

struct Event {
    Type type = Type::Key;
    Encoding encoding = Encoding::HIDUsage;
    u8 code = 0;        // HID usage id or PS/2 set-1 scancode
    bool down = true;
    u8 modifiers = 0;   // bit0 LCtrl .. bit7 RGUI
    i8 dx = 0;
    i8 dy = 0;
    u8 buttons = 0;
    u64 timestamp = 0;
};

constexpr usize QUEUE_SIZE = 64;

void init();
bool publish(const Event& event);
bool poll(Event& event);
usize available();
void clear();

// Drains the queue and forwards events to the existing keyboard/mouse input
// APIs. This is the only place where HID events reach the legacy input path.
void dispatch();

// Convert a HID keyboard usage id to a PS/2 set-1 scancode. Returns 0 for
// usages without a Boot Protocol mapping.
u8 keyboard_usage_to_scancode(u8 usage);
u8 modifier_to_scancode(u8 modifier_bit);

bool selftest();

} // namespace input