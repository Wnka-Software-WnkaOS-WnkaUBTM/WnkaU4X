/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Local APIC driver.  Detects and enables the LAPIC, then calibrates its
// timer against the PIT.  The system timer (PIT channel 0) remains the
// scheduler's clock source; the APIC timer is exposed for diagnostics and
// future use.
namespace apic {

struct Info {
    bool present = false;
    u64 base = 0;
    u32 id = 0;
    u32 version = 0;
    u32 divider = 0;      // timer divide value (16 for calibration)
    u64 frequency = 0;    // APIC timer ticks per second at that divider
};

void detect();
const Info& info();

bool present();
u64 frequency();
u8 local_id();
// Enables the Local APIC on the *current* CPU.  The BSP path uses detect();
// APs call init_ap() from smp::ap_main() because detect() is deliberately
// one-shot and calibrates against the PIT on the boot processor only.
void init_ap();

// Arms the current CPU's periodic LAPIC timer at `hz` for the scheduler.  The
// divider must match calibrate() so the BSP's calibration value is reusable on
// every AP.  No-op when the LAPIC is unavailable or uncalibrated.
void start_scheduler_timer(u8 vector, u32 hz);

// Signals End-Of-Interrupt to the Local APIC (required for IOAPIC-routed IRQs
// and for MSI, which is also delivered by the LAPIC).
void eoi();

// Reads the Local APIC ID of the current CPU.  Safe on every AP after
// init_ap(); unlike local_id() it never triggers detection/calibration.
u8 local_id_current();

// Sends a fixed-delivery edge IPI to a specific APIC ID.  `vector` must be at
// least 16; vector 0x50 is reserved for SMP resynchronisation.
void send_ipi(u32 destination_apic_id, u8 vector);

// MSI message composition for x86 LAPIC delivery. The destination ID lives
// in address bits 19:12; the vector is the low byte of the data word.
u32 msi_address_low(u8 destination_apic_id);
u32 msi_address_high();
u32 msi_data(u8 vector);

// Sends an edge-triggered interrupt to this CPU using the "self" destination
// shorthand. Used by the MSI self-test to verify IDT routing and EOI.
void send_self_ipi(u8 vector);

void print();

} // namespace apic