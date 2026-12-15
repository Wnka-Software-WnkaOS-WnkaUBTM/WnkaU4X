/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/smbios.h"
#include "arch/paging.h"
#include "boot/bootinfo.h"
#include "boot/kernel.h"
#include "core/log.h"
#include "core/string.h"

namespace {

constexpr u64 BIOS_SCAN_START = 0xF0000;
constexpr u64 BIOS_SCAN_END = 0xFFFFF;
constexpr u64 MAX_TABLE_LENGTH = 1u * 1024 * 1024;

smbios::Info g_info;
bool g_detected = false;

u8 checksum(const u8* data, usize length) {
    u8 sum = 0;
    for (usize i = 0; i < length; ++i) sum = static_cast<u8>(sum + data[i]);
    return sum;
}

void copy_field(char* dst, usize capacity, const char* src) {
    if (dst == nullptr || capacity == 0 || src == nullptr) return;
    usize pos = 0;
    while (pos + 1 < capacity && *src != '\0') dst[pos++] = *src++;
    dst[pos] = '\0';
}

// Returns a pointer to string `index` (1-based) in the string-set that
// follows the fixed part of a structure, or nullptr when absent.
const char* structure_string(const u8* table, usize table_length,
                             usize strings_start, u8 index) {
    if (index == 0 || strings_start >= table_length) return nullptr;
    usize pos = strings_start;
    for (u8 current = 1; current <= index; ++current) {
        if (pos >= table_length) return nullptr;
        const char* text = reinterpret_cast<const char*>(table + pos);
        if (*text == '\0') return nullptr;
        if (current == index) return text;
        while (pos < table_length && table[pos] != 0) ++pos;
        if (pos >= table_length) return nullptr;
        ++pos; // skip NUL
    }
    return nullptr;
}

void parse_table(u64 physical, usize length) {
    if (physical == 0 || length < 4 || length > MAX_TABLE_LENGTH) return;
    paging::map_device(physical, length);
    const u8* table = reinterpret_cast<const u8*>(physical);

    usize offset = 0;
    while (offset + 4 <= length) {
        const u8 type = table[offset];
        const u8 struct_length = table[offset + 1];
        if (type == 127) break; // end-of-table
        if (struct_length < 4 || offset + struct_length > length) break;

        // Locate the double-NUL terminated string-set.
        usize strings_start = offset + struct_length;
        usize strings_end = strings_start;
        while (strings_end + 1 < length &&
               !(table[strings_end] == 0 && table[strings_end + 1] == 0)) {
            ++strings_end;
        }
        const bool has_strings = strings_end + 1 < length;
        const usize next = has_strings ? strings_end + 2 : offset + struct_length;

        if (type == 0 && struct_length >= 0x08) { // BIOS Information
            if (has_strings) {
                const char* vendor = structure_string(
                    table, length, strings_start, table[offset + 4]);
                const char* version = structure_string(
                    table, length, strings_start, table[offset + 8]);
                copy_field(g_info.bios_vendor, sizeof(g_info.bios_vendor), vendor);
                copy_field(g_info.bios_version, sizeof(g_info.bios_version), version);
            }
        } else if (type == 1 && struct_length >= 0x0D) { // System Information
            if (has_strings) {
                copy_field(g_info.system_manufacturer,
                           sizeof(g_info.system_manufacturer),
                           structure_string(table, length, strings_start,
                                            table[offset + 4]));
                copy_field(g_info.system_product, sizeof(g_info.system_product),
                           structure_string(table, length, strings_start,
                                            table[offset + 8]));
                copy_field(g_info.system_version, sizeof(g_info.system_version),
                           structure_string(table, length, strings_start,
                                            table[offset + 0x0C]));
            }
        } else if (type == 2 && struct_length >= 0x08) { // Baseboard
            if (has_strings) {
                copy_field(g_info.board_manufacturer,
                           sizeof(g_info.board_manufacturer),
                           structure_string(table, length, strings_start,
                                            table[offset + 4]));
                copy_field(g_info.board_product, sizeof(g_info.board_product),
                           structure_string(table, length, strings_start,
                                            table[offset + 8]));
            }
        } else if (type == 4 && struct_length >= 0x14) { // Processor
            ++g_info.cpu_count;
            if (has_strings) {
                copy_field(g_info.cpu_socket, sizeof(g_info.cpu_socket),
                           structure_string(table, length, strings_start,
                                            table[offset + 4]));
                copy_field(g_info.cpu_version, sizeof(g_info.cpu_version),
                           structure_string(table, length, strings_start,
                                            table[offset + 0x10]));
            }
        } else if (type == 17 && struct_length >= 0x0F) { // Memory Device
            u16 size = 0;
            memcpy(&size, table + offset + 0x0C, 2);
            if (size != 0 && size != 0xFFFF) {
                const u64 mib = (size & 0x8000u) != 0
                                    ? static_cast<u64>(size & 0x7FFFu) * 1024
                                    : static_cast<u64>(size);
                g_info.memory_bytes += mib * 1024 * 1024;
            }
        }

        ++g_info.structure_count;
        if (next <= offset) break;
        offset = next;
    }
    if (g_info.structure_count != 0) g_info.present = true;
}

void detect_from_bootinfo() {
    const auto& bi = kernel::bootinfo();
    if (bi.version < 5 || bi.smbios_entry == 0 || bi.smbios_len == 0 ||
        bi.smbios_len > MAX_TABLE_LENGTH) {
        return;
    }
    // BootInfo points directly at the entry point; validate signature and
    // checksum before trusting the table pointer it carries.
    const u8* entry = reinterpret_cast<const u8*>(bi.smbios_entry);
    paging::map_device(bi.smbios_entry, bi.smbios_len);
    if (memcmp(entry, "_SM3_", 5) == 0) {
        if (checksum(entry, 0x18) != 0) return;
        u64 address = 0;
        u32 max_size = 0;
        memcpy(&max_size, entry + 0x0C, 4);
        memcpy(&address, entry + 0x10, 8);
        if (max_size != 0 && max_size <= MAX_TABLE_LENGTH) {
            g_info.version3 = true;
            g_info.major = entry[7];
            g_info.minor = entry[8];
            parse_table(address, max_size);
        }
    } else if (memcmp(entry, "_SM_", 4) == 0) {
        const u8 length = entry[5];
        if (length < 0x1F || checksum(entry, length) != 0) return;
        u32 address = 0;
        u16 table_length = 0;
        memcpy(&table_length, entry + 0x16, 2);
        memcpy(&address, entry + 0x18, 4);
        if (table_length != 0) {
            g_info.major = entry[6];
            g_info.minor = entry[7];
            parse_table(address, table_length);
        }
    }
}

void detect_by_scan() {
    // SMBIOS 2.x/3.x specifications define the 16-byte-aligned entry point
    // within 0xF0000-0xFFFFF.  We check exactly that range, both signatures
    // and the entry-point checksum; no other memory is touched.
    for (u64 address = BIOS_SCAN_START; address <= BIOS_SCAN_END;
         address += 16) {
        const u8* entry = reinterpret_cast<const u8*>(address);
        if (memcmp(entry, "_SM3_", 5) == 0) {
            const u8 length = entry[6];
            if (length < 0x18 || checksum(entry, length) != 0) continue;
            u64 table_address = 0;
            u32 max_size = 0;
            memcpy(&max_size, entry + 0x0C, 4);
            memcpy(&table_address, entry + 0x10, 8);
            if (max_size == 0 || max_size > MAX_TABLE_LENGTH) continue;
            g_info.version3 = true;
            g_info.major = entry[7];
            g_info.minor = entry[8];
            parse_table(table_address, max_size);
            return;
        }
        if (memcmp(entry, "_SM_", 4) == 0 &&
            memcmp(entry + 10, "_DMI_", 5) == 0) {
            const u8 length = entry[5];
            if (length < 0x1F || checksum(entry, length) != 0) continue;
            u32 table_address = 0;
            u16 table_length = 0;
            memcpy(&table_length, entry + 0x16, 2);
            memcpy(&table_address, entry + 0x18, 4);
            if (table_length == 0) continue;
            g_info.major = entry[6];
            g_info.minor = entry[7];
            parse_table(table_address, table_length);
            return;
        }
    }
}

} // namespace

namespace smbios {

void detect() {
    if (g_detected) return;
    g_detected = true;
    detect_from_bootinfo();
    if (!g_info.present) detect_by_scan();
    log::printf("[smbios] %s (v%u.%u, %u structures)\n",
                g_info.present ? "found" : "not available",
                g_info.major, g_info.minor,
                static_cast<unsigned>(g_info.structure_count));
}

const Info& info() {
    detect();
    return g_info;
}

void print() {
    const Info& i = info();
    if (!i.present) {
        log::printf("SMBIOS: not available on this firmware\n");
        return;
    }
    log::printf("SMBIOS    : v%u.%u (%s), %u structures\n", i.major, i.minor,
                i.version3 ? "3.x" : "2.x",
                static_cast<unsigned>(i.structure_count));
    if (i.bios_vendor[0]) log::printf("BIOS      : %s %s\n", i.bios_vendor, i.bios_version);
    if (i.system_manufacturer[0]) {
        log::printf("System    : %s %s %s\n", i.system_manufacturer,
                    i.system_product, i.system_version);
    }
    if (i.board_manufacturer[0]) {
        log::printf("Board     : %s %s\n", i.board_manufacturer, i.board_product);
    }
    if (i.cpu_version[0]) {
        log::printf("CPU       : %s (%u socket(s), %s)\n", i.cpu_version,
                    i.cpu_count, i.cpu_socket);
    }
    if (i.memory_bytes != 0) {
        log::printf("Memory    : %llu MiB (SMBIOS memory devices)\n",
                    static_cast<unsigned long long>(i.memory_bytes / (1024 * 1024)));
    }
}

} // namespace smbios