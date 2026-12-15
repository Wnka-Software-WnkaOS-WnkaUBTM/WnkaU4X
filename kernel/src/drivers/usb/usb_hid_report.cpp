/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb_hid_report.h"
#include "core/log.h"

namespace {

u32 item_data(const u8* data, u16 length, u16 pos, u8 size, u32& value) {
    if (static_cast<u16>(pos + size) > length) return 0;
    value = 0;
    for (u8 i = 0; i < size; ++i) {
        value |= static_cast<u32>(data[pos + i]) << (i * 8);
    }
    return size;
}

} // namespace

namespace hid_report {

bool parse(const u8* data, u16 length, Info& out) {
    out = Info{};
    if (data == nullptr || length == 0) return false;

    u8 pending_usage = 0;
    u16 pos = 0;
    u16 items = 0;
    while (pos < length && items < 512) {
        const u8 prefix = data[pos++];
        if (prefix == 0xFE) { // long item: 1 byte size + tag + data
            if (pos + 2 > length) return false;
            const u8 size = data[pos++];
            if (static_cast<u16>(pos + 1 + size) > length) return false;
            pos = static_cast<u16>(pos + 1 + size);
            ++items;
            continue;
        }
        const u8 size = static_cast<u8>(prefix & 3u); // 0,1,2,4
        const u8 type = static_cast<u8>((prefix >> 2) & 3u);
        const u8 tag = static_cast<u8>(prefix >> 4);
        u32 value = 0;
        if (size == 3 || item_data(data, length, pos, size, value) == 0) {
            return false; // 3 is reserved; truncated item is invalid
        }
        pos = static_cast<u16>(pos + size);
        ++items;

        if (type == 1) { // global item
            switch (tag) {
                case 0x00: out.usage_page = static_cast<u16>(value); break;
                case 0x07: out.report_size = static_cast<u8>(value); break;
                case 0x08: out.report_count = static_cast<u8>(value); break;
                default: break;
            }
        } else if (type == 2) { // local item, tag 0 = Usage
            if (tag == 0x00) pending_usage = static_cast<u8>(value);
        } else if (type == 0) { // main item
            switch (tag) {
                case 0x08: // Input
                    out.has_input = true;
                    if (out.usage_page == 0x01 && pending_usage == 0x06) {
                        out.has_keyboard_page = true;
                    } else if (out.usage_page == 0x01 && pending_usage == 0x02) {
                        out.has_mouse_page = true;
                    } else if (out.usage_page == 0x01 && pending_usage == 0x04) {
                        out.has_gamepad_page = true;
                    }
                    break;
                case 0x09: // Output
                case 0x0B: // Feature
                    break;
                default: break;
            }
        }
    }
    out.usage = pending_usage;
    out.valid = out.has_input;
    return out.valid;
}

const char* device_kind(const Info& info) {
    if (info.has_keyboard_page) return "keyboard";
    if (info.has_mouse_page) return "mouse";
    if (info.has_gamepad_page) return "gamepad";
    return "unknown";
}

bool selftest() {
    // Minimal keyboard report descriptor: UsagePage(1), Usage(6),
    // ReportSize(8), ReportCount(8), Input.
    const u8 descriptor[] = {
        0x05, 0x01,       // Usage Page (Generic Desktop)
        0x09, 0x06,       // Usage (Keyboard)
        0x75, 0x08,       // Report Size (8)
        0x85, 0x08,       // Report Count (8)
        0x81, 0x02,       // Input (Data, Var, Abs)
    };
    Info info;
    const bool ok = parse(descriptor, sizeof(descriptor), info) &&
                    info.has_keyboard_page && info.report_size == 8 &&
                    info.report_count == 8;
    log::printf("[hid-report] parse %s, kind=%s, size=%u count=%u\n",
                ok ? "ok" : "FAILED", device_kind(info), info.report_size,
                info.report_count);
    return ok;
}

} // namespace hid_report