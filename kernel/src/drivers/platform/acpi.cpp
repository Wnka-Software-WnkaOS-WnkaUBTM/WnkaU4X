/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "acpi/acpi.h"
#include "arch/paging.h"
#include "boot/kernel.h"
#include "core/log.h"
#include "core/string.h"

namespace {

constexpr usize MAX_TABLES = 48;
constexpr u64 MAX_TABLE_LENGTH = 2u * 1024 * 1024;

struct TableEntry {
    char signature[5] = {};
    u64 physical = 0;
    usize length = 0;
    const u8* mapped = nullptr;
};

TableEntry g_tables[MAX_TABLES];
usize g_table_count = 0;
bool g_initialized = false;

u8 checksum(const u8* data, usize length) {
    u8 sum = 0;
    for (usize i = 0; i < length; ++i) sum = static_cast<u8>(sum + data[i]);
    return sum;
}

bool valid_signature(const char* text) {
    return text != nullptr && strlen(text) >= 4;
}

// Adds a table after validating its length and checksum.  The physical range
// is mapped uncached before the table is ever read.
void add_table(u64 physical, usize index_width) {
    if (physical == 0 || g_table_count >= MAX_TABLES) return;
    (void)index_width;
    const auto* header = reinterpret_cast<const acpi::TableHeader*>(physical);
    if (header->length < sizeof(acpi::TableHeader) ||
        header->length > MAX_TABLE_LENGTH) {
        log::printf("[acpi] table at 0x%llx: bad length %u\n",
                    static_cast<unsigned long long>(physical), header->length);
        return;
    }
    const usize length = header->length;
    paging::map_device(physical, length);
    const auto* mapped = reinterpret_cast<const u8*>(physical);
    if (checksum(mapped, length) != 0) {
        log::printf("[acpi] table %.4s checksum mismatch\n", header->signature);
        return;
    }
    TableEntry& entry = g_tables[g_table_count++];
    memcpy(entry.signature, header->signature, 4);
    entry.signature[4] = '\0';
    entry.physical = physical;
    entry.length = length;
    entry.mapped = mapped;
}

void parse_rsdp(u64 rsdp_address) {
    if (rsdp_address == 0) return;
    struct Rsdp {
        char signature[8];
        u8 checksum;
        char oem[6];
        u8 revision;
        u32 rsdt;
        u32 length;
        u64 xsdt;
        u8 ext_checksum;
    };
    const auto* rsdp = reinterpret_cast<const Rsdp*>(rsdp_address);
    if (memcmp(rsdp->signature, "RSD PTR ", 8) != 0) return;
    const usize length = rsdp->revision >= 2 ? 36 : 20;
    if (checksum(reinterpret_cast<const u8*>(rsdp), length) != 0) return;

    if (rsdp->revision >= 2 && rsdp->xsdt != 0) {
        const auto* xsdt = reinterpret_cast<const acpi::TableHeader*>(rsdp->xsdt);
        if (xsdt->length >= 36 && xsdt->length <= MAX_TABLE_LENGTH) {
            paging::map_device(rsdp->xsdt, xsdt->length);
            const usize count = (xsdt->length - 36) / 8;
            const auto* bytes = reinterpret_cast<const u8*>(rsdp->xsdt) + 36;
            for (usize i = 0; i < count; ++i) {
                u64 address = 0;
                memcpy(&address, bytes + i * 8, 8);
                add_table(address, 8);
            }
        }
    } else if (rsdp->rsdt != 0) {
        const auto* rsdt = reinterpret_cast<const acpi::TableHeader*>(rsdp->rsdt);
        if (rsdt->length >= 36 && rsdt->length <= MAX_TABLE_LENGTH) {
            paging::map_device(rsdp->rsdt, rsdt->length);
            const usize count = (rsdt->length - 36) / 4;
            const auto* bytes = reinterpret_cast<const u8*>(rsdp->rsdt) + 36;
            for (usize i = 0; i < count; ++i) {
                u32 address = 0;
                memcpy(&address, bytes + i * 4, 4);
                add_table(address, 4);
            }
        }
    }
}

acpi::FadtInfo g_fadt;
acpi::MadtInfo g_madt;

void parse_fadt() {
    usize length = 0;
    const auto* raw = static_cast<const u8*>(acpi::table("FACP", length));
    if (raw == nullptr || length < 0x44) return;
    g_fadt.present = true;
    u32 port = 0;
    memcpy(&port, raw + 0x40, 4);
    g_fadt.pm1a_control = port & 0xFFFFu;
    memcpy(&port, raw + 0x28, 4);
    g_fadt.dsdt = port;
    if (length >= 0xA4) {
        // X_DSDT is a 12-byte GAS at offset 0x9C.
        u64 address = 0;
        const u8* gas = raw + 0x9C;
        memcpy(&address, gas + 4, 8);
        if (gas[0] == 1 && address != 0) g_fadt.dsdt = address;
    }
}

void parse_madt() {
    usize length = 0;
    const auto* raw = static_cast<const u8*>(acpi::table("APIC", length));
    if (raw == nullptr || length < 0x2C) return;
    g_madt.present = true;
    memcpy(&g_madt.local_apic_address, raw + 0x24, 4);
    memcpy(&g_madt.flags, raw + 0x28, 4);

    usize offset = 0x2C;
    while (offset + 2 <= length) {
        const u8 type = raw[offset];
        const u8 entry_length = raw[offset + 1];
        if (entry_length < 2 || offset + entry_length > length) break;
        const u8* entry = raw + offset;
        if (type == 0 && entry_length >= 8 &&
            g_madt.lapic_count < 16) {
            auto& d = g_madt.lapic[g_madt.lapic_count++];
            d.acpi_id = entry[2];
            d.apic_id = entry[3];
            memcpy(&d.flags, entry + 4, 4);
        } else if (type == 1 && entry_length >= 12 &&
                   g_madt.ioapic_count < 8) {
            auto& d = g_madt.ioapic[g_madt.ioapic_count++];
            d.id = entry[2];
            memcpy(&d.address, entry + 4, 4);
            memcpy(&d.gsi_base, entry + 8, 4);
        } else if (type == 2 && entry_length >= 10 &&
                   g_madt.override_count < 32) {
            auto& d = g_madt.override_[g_madt.override_count++];
            d.bus = entry[2];
            d.source = entry[3];
            memcpy(&d.gsi, entry + 4, 4);
            memcpy(&d.flags, entry + 8, 2);
        }
        offset += entry_length;
    }
}

} // namespace

namespace acpi {

void init() {
    if (g_initialized) return;
    g_initialized = true;
    const auto& bi = kernel::bootinfo();
    parse_rsdp(bi.rsdp);
    parse_fadt();
    parse_madt();
    log::printf("[acpi] %u table(s), FADT=%d MADT=%d IOAPIC=%u LAPIC=%u\n",
                static_cast<unsigned>(g_table_count), g_fadt.present ? 1 : 0,
                g_madt.present ? 1 : 0,
                static_cast<unsigned>(g_madt.ioapic_count),
                static_cast<unsigned>(g_madt.lapic_count));
}

bool available() { return g_table_count != 0; }
usize table_count() { return g_table_count; }

const void* table(const char* signature, usize& length_out) {
    if (!valid_signature(signature)) return nullptr;
    for (usize i = 0; i < g_table_count; ++i) {
        if (memcmp(g_tables[i].signature, signature, 4) == 0) {
            length_out = g_tables[i].length;
            return g_tables[i].mapped;
        }
    }
    length_out = 0;
    return nullptr;
}

usize tables(const char* signature, const void** tables_out,
             usize* lengths_out, usize max_out) {
    if (!valid_signature(signature)) return 0;
    usize found = 0;
    for (usize i = 0; i < g_table_count && found < max_out; ++i) {
        if (memcmp(g_tables[i].signature, signature, 4) == 0) {
            tables_out[found] = g_tables[i].mapped;
            lengths_out[found] = g_tables[i].length;
            ++found;
        }
    }
    return found;
}

const FadtInfo& fadt() { return g_fadt; }
const MadtInfo& madt() { return g_madt; }

const char* polarity_name(u16 flags) {
    switch (flags & 3u) {
        case 0: return "default";
        case 1: return "active-high";
        case 3: return "active-low";
        default: return "reserved";
    }
}

const char* trigger_name(u16 flags) {
    switch ((flags >> 2) & 3u) {
        case 0: return "default";
        case 1: return "edge";
        case 3: return "level";
        default: return "reserved";
    }
}

} // namespace acpi