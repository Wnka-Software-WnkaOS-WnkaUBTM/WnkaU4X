/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "arch/arch.h"
#include "core/types.h"
#include "device/device.h"

// PCI MSI support. MSI belongs to a PCI function, so every entry point takes
// bus/slot/func. INTx state is never touched here.
namespace msi {

// MSI Message Control bits (PCI Local Bus Spec 3.0, Table 6-3).
constexpr u16 MME_MASK = 0x0070;      // Multiple Message Enable, bits 6:4
constexpr u16 MME_SHIFT = 4;
constexpr u16 MMS_MASK = 0x000E;      // Multiple Message Supported, bits 3:1
constexpr u16 MMS_SHIFT = 1;
constexpr u16 FLAG_64BIT = 0x0080;    // 64-bit Address Capable, bit 7
constexpr u16 FLAG_MASKBIT = 0x0100;  // Per-Vector Masking Capable, bit 8
constexpr u16 FLAG_ENABLE = 0x0001;

struct Info {
    bool present = false;
    u8 cap = 0;
    bool address64 = false;
    bool per_vector_mask = false;
    u8 messages_supported = 1; // 1 << MMS
    u8 messages_enabled = 1;   // 1 << current MME
};

// Reads the MSI capability and its message control fields. Does not modify
// the device.
bool detect(u8 bus, u8 slot, u8 func, Info& out);

// Full state needed to roll an enable back. Filled by enable(), consumed by
// disable(). `enabled` is false until enable() succeeds.
struct State {
    bool enabled = false;
    u8 bus = 0;
    u8 slot = 0;
    u8 func = 0;
    u8 cap = 0;
    bool address64 = false;
    bool per_vector_mask = false;
    u16 original_control = 0;
    u32 original_address_lo = 0;
    u32 original_address_hi = 0;
    u32 original_data = 0;
    u8 vector_base = 0;
    u8 vector_count = 0;
};

// Enables MSI for one PCI function. `count` must be a power of two and may
// not exceed the number of messages supported by the capability. A block of
// `count` contiguous, aligned IDT vectors is allocated and `handler` is
// installed on every vector of the block. The handler must write LAPIC EOI.
//
// The original capability registers are saved. Any failure (detection,
// allocation, handler installation, register writeback verification) is
// rolled back completely: registers restored, handlers removed, vectors
// released, and `state` left disabled.
bool enable(u8 bus, u8 slot, u8 func, u8 count, idt::Handler handler,
            State& state);

// Disables MSI, restores all saved registers, removes handlers and releases
// the vector block. Returns false if `state` was not active.
bool disable(State& state);

// Smoke test: detects the first MSI-capable PCI function, enables single-
// message MSI, verifies register readback, delivers an IPI to the allocated
// vector, verifies the handler ran and that LAPIC EOI completed, then
// disables MSI and verifies the original registers were restored.
bool selftest();

} // namespace msi