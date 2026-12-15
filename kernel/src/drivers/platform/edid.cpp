/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/edid.h"
#include "boot/bootinfo.h"
#include "boot/kernel.h"
#include "core/log.h"
#include "core/string.h"

namespace {

constexpr u8 EDID_HEADER[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

edid::Info g_info;
bool g_detected = false;

u8 checksum(const u8* data, usize length) {
    u8 sum = 0;
    for (usize i = 0; i < length; ++i) sum = static_cast<u8>(sum + data[i]);
    return sum;
}

bool valid_block(const u8* block) {
    for (int i = 0; i < 8; ++i) {
        if (block[i] != EDID_HEADER[i]) return false;
    }
    return checksum(block, 128) == 0;
}

void decode_manufacturer(u16 raw, char* out) {
    // 3 five-bit letters, 1 = 'A' ... 26 = 'Z'.
    out[0] = static_cast<char>('A' + ((raw >> 10) & 0x1Fu) - 1);
    out[1] = static_cast<char>('A' + ((raw >> 5) & 0x1Fu) - 1);
    out[2] = static_cast<char>('A' + (raw & 0x1Fu) - 1);
    out[3] = '\0';
    for (int i = 0; i < 3; ++i) {
        if (out[i] < 'A' || out[i] > 'Z') out[i] = '?';
    }
}

void parse_monitor_name(const u8* block, edid::Info& info) {
    // CEA-861 extension: look for a display-descriptor block with tag 0xFC.
    if (block[0] != 0x02) return;
    const u8 count = block[2];
    if (count == 0 || count > 4) return;
    for (u8 i = 0; i < count; ++i) {
        const usize offset = 4 + static_cast<usize>(i) * 18;
        if (offset + 18 > 128) return;
        if (block[offset] == 0xFC) {
            usize pos = 0;
            for (usize j = 0; j < 13 && pos + 1 < sizeof(info.monitor_name); ++j) {
                const char c = static_cast<char>(block[offset + 2 + j]);
                if (c < 0x20 || c == 0x7F) break;
                info.monitor_name[pos++] = c;
            }
            info.monitor_name[pos] = '\0';
            return;
        }
    }
}

void parse(const u8* data, usize size, edid::Info& info) {
    if (size < 128 || !valid_block(data)) return;
    info.present = true;
    info.version = data[0x12];
    info.revision = data[0x13];
    u16 manufacturer = 0;
    memcpy(&manufacturer, data + 0x08, 2);
    decode_manufacturer(manufacturer, info.manufacturer);
    memcpy(&info.product_code, data + 0x0A, 2);
    memcpy(&info.serial, data + 0x0C, 4);
    info.week = data[0x10];
    info.year = static_cast<u16>(1990 + data[0x11]);
    info.width_cm = data[0x15];
    info.height_cm = data[0x16];
    info.extensions = data[0x7E];

    // First detailed timing descriptor is the preferred video mode.
    const u8* timing = data + 0x36;
    const u16 clock = static_cast<u16>(timing[0] | (timing[1] << 8));
    info.preferred_clock_khz = static_cast<u32>(clock) * 10;
    info.preferred_width = static_cast<u32>(timing[4] >> 4) << 8 | timing[3];
    info.preferred_height = static_cast<u32>(timing[7] >> 4) << 8 | timing[6];

    for (u8 extension = 0; extension < info.extensions; ++extension) {
        const usize offset = 128ull * (extension + 1);
        if (offset + 128 > size) break;
        const u8* block = data + offset;
        if (checksum(block, 128) != 0) continue;
        parse_monitor_name(block, info);
    }
}

} // namespace

namespace edid {

void detect() {
    if (g_detected) return;
    g_detected = true;
    const auto& bi = kernel::bootinfo();
    if (bi.version >= 5 && bi.edid_size >= 128 && bi.edid_size <= 256) {
        parse(bi.edid, bi.edid_size, g_info);
    }
    log::printf("[edid] %s\n",
                g_info.present ? "EDID validated" : "no EDID from firmware");
}

const Info& info() {
    detect();
    return g_info;
}

void print() {
    const Info& i = info();
    if (!i.present) {
        log::printf("EDID: not available; GOP framebuffer remains active\n");
        return;
    }
    log::printf("EDID       : version %u.%u, %u extension(s)\n", i.version,
                i.revision, i.extensions);
    log::printf("Monitor    : %s product 0x%04x serial %u (week %u, year %u)\n",
                i.manufacturer, i.product_code, i.serial, i.week, i.year);
    if (i.monitor_name[0]) log::printf("Name       : %s\n", i.monitor_name);
    if (i.width_cm != 0 && i.height_cm != 0) {
        log::printf("Size       : %u x %u cm\n", i.width_cm, i.height_cm);
    }
    log::printf("Preferred  : %u x %u at %u kHz\n", i.preferred_width,
                i.preferred_height, i.preferred_clock_khz);
}

} // namespace edid