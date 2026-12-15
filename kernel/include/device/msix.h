/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "arch/arch.h"
#include "core/types.h"

// PCI MSI-X support. MSI-X belongs to a PCI function; all entry points take
// bus/slot/func. The table and PBA live in a PCI BAR addressed by BAR + offset.
namespace msix {

constexpr u8 CAP_ID = 0x11;
constexpr u16 TABLE_SIZE_MASK = 0x07FF; // bits 10:0, value is N-1
constexpr u16 FUNCTION_MASK = 0x4000;   // bit 14
constexpr u16 ENABLE = 0x8000;          // bit 15
constexpr u16 VECTOR_MASK = 0x0001;     // per-entry vector control bit 0

struct Info {
    bool present = false;
    u8 cap = 0;
    u16 table_size = 0;      // number of entries N
    bool function_mask = false;
    bool enabled = false;
    u8 table_bir = 0;
    u64 table_offset = 0;
    u8 pba_bir = 0;
    u64 pba_offset = 0;
};

bool detect(u8 bus, u8 slot, u8 func, Info& out);

struct State {
    bool enabled = false;
    u8 bus = 0;
    u8 slot = 0;
    u8 func = 0;
    u8 cap = 0;
    u16 vector_count = 0;
    u8 vector_base = 0;
    u64 bar_phys = 0;
    usize bar_size = 0;
    u64 table_virt = 0;      // kernel identity-maps the BAR
    u16 original_control = 0;
    // Heap copy of the original table (N * 16 bytes) for exact rollback.
    u8* saved_table = nullptr;
};

// Enables MSI-X with one IDT vector per table entry. A contiguous, aligned
// vector block is allocated. On any failure all registers, the table, the
// handlers and the vector block are restored and `state` stays disabled.
bool enable(u8 bus, u8 slot, u8 func, idt::Handler handler, State& state);

bool disable(State& state);

// Self-test: first MSI-X capable function, register readback, IPI delivery,
// then disable and verify restoration.
bool selftest();

} // namespace msix