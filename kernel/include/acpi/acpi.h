/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Shared ACPI table access.  The RSDP comes from BootInfo (validated by the
// bootloader); all tables are bounds- and checksum-checked before use.
// Tables are identity-mapped uncached through paging::map_device().
namespace acpi {

struct TableHeader {
    char signature[4];
    u32 length;
    u8 revision;
    u8 checksum;
    char oem_id[6];
    char oem_table_id[8];
    u32 oem_revision;
    char creator_id[4];
    u32 creator_revision;
};
static_assert(sizeof(TableHeader) == 36);

void init();
bool available();
usize table_count();

// Returns the first table with the given 4-byte signature, or nullptr.
const void* table(const char* signature, usize& length_out);

// Returns up to `max_out` tables with the given signature in `tables_out`
// and their lengths in `lengths_out`; returns the number found.
usize tables(const char* signature, const void** tables_out,
             usize* lengths_out, usize max_out);

struct FadtInfo {
    bool present = false;
    u32 pm1a_control = 0;
    u64 dsdt = 0;
};
const FadtInfo& fadt();

struct IoApicDesc {
    u8 id = 0;
    u32 address = 0;
    u32 gsi_base = 0;
};

struct LapicDesc {
    u8 acpi_id = 0;
    u8 apic_id = 0;
    u32 flags = 0;
};

struct InterruptOverride {
    u8 bus = 0;
    u8 source = 0;
    u32 gsi = 0;
    u16 flags = 0;
};

struct MadtInfo {
    bool present = false;
    u32 local_apic_address = 0;
    u32 flags = 0;
    IoApicDesc ioapic[8];
    usize ioapic_count = 0;
    LapicDesc lapic[16];
    usize lapic_count = 0;
    InterruptOverride override_[32];
    usize override_count = 0;
};
const MadtInfo& madt();

const char* polarity_name(u16 flags);
const char* trigger_name(u16 flags);

} // namespace acpi