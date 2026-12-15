/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// I/O APIC driver.  Controllers are discovered from ACPI MADT; the MMIO
// window and redirection table are accessed with interrupts disabled.
// Nothing is reprogrammed automatically: routing changes require an explicit
// call to set_route(), so the existing PIC stays the default interrupt path.
namespace ioapic {

struct Controller {
    bool initialized = false;
    u8 id = 0;
    u32 address = 0;
    u32 gsi_base = 0;
    u32 entries = 0;
    char name[16] = {};
};

void init();
usize count();
const Controller& at(usize index);

// Reads/writes a 64-bit redirection entry by global GSI number.
bool read_entry(u32 gsi, u64& entry_out);
bool write_entry(u32 gsi, u64 entry);

// Mask (bit 16) an IRQ without changing the rest of the entry.
bool set_mask(u32 gsi, bool masked);

// Explicitly programs a redirection entry.  vector: 16..255;
// polarity: 1=active-high, 3=active-low; trigger: 1=edge, 3=level.
bool set_route(u32 gsi, u8 vector, u8 destination_apic, u8 polarity,
               u8 trigger);

// Maps a legacy ISA IRQ number to its GSI using MADT overrides.
u32 source_to_gsi(u8 source);
u16 source_flags(u8 source);

void print();

// End-to-end test: routes the RTC periodic IRQ (IRQ8) through the IOAPIC to
// a custom IDT vector, verifies delivery and writes LAPIC EOI in the handler.
// The PIC line is masked for the duration and restored afterwards.
bool irq_delivery_test();

} // namespace ioapic