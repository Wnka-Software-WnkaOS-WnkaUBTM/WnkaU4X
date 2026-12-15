/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// SMBIOS 2.x/3.x parser.  The entry point is taken from BootInfo when the
// firmware provides it; otherwise the spec-defined BIOS region
// 0xF0000-0xFFFFF (16-byte aligned) is searched with signature and checksum
// validation.  No other memory is scanned.
namespace smbios {

struct Info {
    bool present = false;
    bool version3 = false;
    u8 major = 0;
    u8 minor = 0;
    u16 structure_count = 0;
    char bios_vendor[64] = {};
    char bios_version[64] = {};
    char system_manufacturer[64] = {};
    char system_product[64] = {};
    char system_version[64] = {};
    char board_manufacturer[64] = {};
    char board_product[64] = {};
    char cpu_socket[64] = {};
    char cpu_version[64] = {};
    u32 cpu_count = 0;
    u64 memory_bytes = 0;
};

void detect();
const Info& info();
void print();

} // namespace smbios