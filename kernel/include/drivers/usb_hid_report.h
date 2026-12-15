/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// HID Report Descriptor parser, deliberately separate from Boot Protocol
// decoding. Only short items are interpreted; malformed descriptors are
// rejected with bounds checks instead of reading past the buffer.
namespace hid_report {

struct Info {
    u16 usage_page = 0;
    u16 usage = 0;
    u8 report_size = 0;
    u8 report_count = 0;
    bool has_input = false;
    bool has_keyboard_page = false;
    bool has_mouse_page = false;
    bool has_gamepad_page = false;
    bool valid = false;
};

bool parse(const u8* data, u16 length, Info& out);
const char* device_kind(const Info& info);

bool selftest();

} // namespace hid_report