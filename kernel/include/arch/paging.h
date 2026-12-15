/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "boot/bootinfo.h"

namespace paging {

// The kernel is linked in the higher half at KERNEL_VMA + physical address.
// The whole lower canonical half is therefore free for user programs: about
// 128 TiB, minus the small supervisor-only module window below.
constexpr u64 KERNEL_VMA   = 0xffffffff80000000ull;
constexpr u64 USER_BASE    = 0x0000004000000000ull; // 256 GiB: high mmap arena
constexpr u64 USER_LIMIT   = 0x0000800000000000ull; // end of canonical low half

// Ordinary Linux static executables are linked at 0x400000.  Their heap may
// grow up to USER_BASE; anonymous mappings use the upper part of the low half.
constexpr u64 LINUX_USER_BASE  = 0x0000000000400000ull;
constexpr u64 LINUX_USER_LIMIT = USER_BASE;

// Supervisor-only window used by KmodD for boot-supplied modules.  It is
// deliberately outside both user windows, so a module's code is never visible
// to ring 3 and exec()'s page teardown cannot touch it.
constexpr u64 MODULE_BASE      = 0x0000001000000000ull;
constexpr u64 MODULE_LIMIT     = MODULE_BASE + 0x0000000100000000ull;
constexpr u64 MODULE_SLOT_SIZE = 0x10000; // 16 pages per module

// Installs identity-mapped kernel page tables.
void init(const wnk::BootInfo& bi);

// Switches page-table allocation from the static boot pool to physical pages.
// Must be called after phys::init(); dynamic tables are reached through the
// 4 GiB identity map, never through KERNEL_VMA + phys.
void enable_dynamic_tables();

bool enabled();
u64 cr3();
usize mapped_large_pages();

// Tests whether the kernel page tables map `address`.
bool is_mapped(u64 address);

// Physical PML4 used by the kernel.  User processes get their own roots; all
// of them share the higher-half kernel mappings but not the user tables.
u64 kernel_root();
u64 create_user_root();
void destroy_user_root(u64 root);

// Identity-maps an MMIO region into the kernel page tables (uncached by
// default). Used by drivers to reach PCI BARs and other device memory.
void map_device(u64 address, usize size);

// Invalidates the TLB entry for one page (after changing an existing mapping).
void flush_tlb_page(u64 address);

// Maps a 4 KiB physical page into the user window with U/S=1.  The plain
// variants operate on the kernel root (legacy shell path); the `_in` variants
// take an explicit physical PML4 so forked processes stay isolated.
bool map_user_page(u64 virt, u64 phys, bool writable);
void unmap_user_page(u64 virt);
bool is_user_mapped(u64 address);

bool map_user_page_in(u64 root, u64 virt, u64 phys, bool writable,
                      bool write_combined = false);
void unmap_user_page_in(u64 root, u64 virt);
bool is_user_mapped_in(u64 root, u64 address);

// KmodD mappings: supervisor-only 4 KiB pages in the module window.  The
// loader writes through RW mappings, then clears PTE_WRITE on code/rodata
// pages before calling the module (W^X).  Data pages stay RW.
bool map_module_page(u64 virt, u64 phys, bool writable);
bool set_module_page_writable(u64 virt, bool writable);
void unmap_module_page(u64 virt);

} // namespace paging
