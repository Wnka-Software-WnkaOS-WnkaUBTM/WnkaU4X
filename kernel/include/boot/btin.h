/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// WnkaBTIN (Wnka Boot Info) v4.
//
// This is the loader -> kernel handoff block for SMP.  WnkaUBTM builds it
// before ExitBootServices() and publishes its physical address through
// BootInfo.  The same layout is mirrored in bootloader/src/btin.rs; keep both
// files and the static_asserts below in sync.
namespace wnkabtin {

constexpr u64 MAGIC = 0x344E4954424B4E57ull; // "WNKBTIN4" in memory order
constexpr u32 VERSION = 4;
constexpr u32 MAX_CPUS = 8;

// One descriptor per logical processor, including the BSP.  All addresses are
// physical.  kernel_cr3 and goto_address are written by the kernel; the AP
// reads them after release.  kernel_stack_top/kernel_context are high-half
// virtual addresses used by the kernel AP entry.
struct CpuInfo {
    u32 lapic_id;          // offset 0
    u32 acpi_id;           // offset 4
    u8 is_bsp;             // offset 8
    u8 reserved0[3];       // offset 9..11
    volatile u32 ready;    // offset 12, AP sets 1 after switching stacks
    u64 temp_stack_top;    // offset 16, EfiLoaderData stack for the AP
    volatile u64 kernel_cr3;     // offset 24, written by the kernel
    volatile u64 goto_address;   // offset 32, written by the kernel
    u64 kernel_stack_top;  // offset 40, high-half RSP0
    u64 kernel_context;    // offset 48, high-half PerCpu pointer
    u64 reserved1;         // offset 56
};
static_assert(sizeof(CpuInfo) == 64);
static_assert(__builtin_offsetof(CpuInfo, lapic_id) == 0);
static_assert(__builtin_offsetof(CpuInfo, acpi_id) == 4);
static_assert(__builtin_offsetof(CpuInfo, is_bsp) == 8);
static_assert(__builtin_offsetof(CpuInfo, ready) == 12);
static_assert(__builtin_offsetof(CpuInfo, temp_stack_top) == 16);
static_assert(__builtin_offsetof(CpuInfo, kernel_cr3) == 24);
static_assert(__builtin_offsetof(CpuInfo, goto_address) == 32);
static_assert(__builtin_offsetof(CpuInfo, kernel_stack_top) == 40);
static_assert(__builtin_offsetof(CpuInfo, kernel_context) == 48);

struct BtInfo {
    u64 magic;             // offset 0
    u32 version;           // offset 8
    u32 size;              // offset 12, sizeof(BtInfo)
    u8 smp_enabled;        // offset 16, 1 when more than one CPU was started
    u8 reserved0[3];       // offset 17..19
    u32 cpu_count;         // offset 20, includes the BSP
    u32 bsp_lapic_id;      // offset 24
    u32 reserved1;         // offset 28
    u64 cpus_addr;         // offset 32, physical CpuInfo array
    u64 reserved2;         // offset 40
};
static_assert(sizeof(BtInfo) == 48);
static_assert(__builtin_offsetof(BtInfo, magic) == 0);
static_assert(__builtin_offsetof(BtInfo, version) == 8);
static_assert(__builtin_offsetof(BtInfo, size) == 12);
static_assert(__builtin_offsetof(BtInfo, smp_enabled) == 16);
static_assert(__builtin_offsetof(BtInfo, cpu_count) == 20);
static_assert(__builtin_offsetof(BtInfo, bsp_lapic_id) == 24);
static_assert(__builtin_offsetof(BtInfo, cpus_addr) == 32);

constexpr bool valid(const BtInfo* btin) {
    return btin != nullptr && btin->magic == MAGIC &&
           btin->version == VERSION && btin->size == sizeof(BtInfo) &&
           btin->cpu_count >= 1 && btin->cpu_count <= MAX_CPUS &&
           btin->cpus_addr != 0;
}

} // namespace wnkabtin
