/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/paging.h"
#include "boot/btin.h"
#include "core/panic.h"
#include "core/string.h"
#include "mm/mm.h"

extern "C" {
extern u8 __kernel_start;
extern u8 __kernel_end;
extern u8 __kernel_phys_start;
extern u8 __kernel_phys_end;
}

namespace {

constexpr u64 PAGE_SIZE       = 4096;
constexpr u64 LARGE_PAGE      = 2 * 1024 * 1024;
constexpr u64 IDENTITY_LIMIT  = 4ull * 1024 * 1024 * 1024;
constexpr u64 MAX_CANONICAL   = 0x00007FFFFFFFFFFFull;
constexpr usize ENTRIES       = 512;
constexpr usize POOL_PAGES    = 512;

constexpr u64 PTE_PRESENT = 1ull << 0;
constexpr u64 PTE_WRITE   = 1ull << 1;
constexpr u64 PTE_USER    = 1ull << 2;
constexpr u64 PTE_PWT     = 1ull << 3;
constexpr u64 PTE_PCD     = 1ull << 4;
constexpr u64 PTE_LARGE   = 1ull << 7;
constexpr u64 PTE_ADDR    = 0x000FFFFFFFFFF000ull;
constexpr u64 PTE_UC      = PTE_PWT | PTE_PCD;
// Page tables and allocator pages are reached through the identity map
// (PML4[0], physical 0..4 GiB), not through the higher-half kernel window.
// KERNEL_VMA is only 2 GiB below the canonical wrap, so a 4 GiB
// "KERNEL_VMA + phys" window is impossible; using it faulted as soon as the
// physical allocator handed out a page above 1 GiB on a machine with >2 GiB
// RAM.  phys::alloc_page() never returns an address >= HIGH_PHYS_LIMIT.
constexpr u64 HIGH_PHYS_LIMIT = 4ull * 1024 * 1024 * 1024;
// Write-Combining: PWT set, PCD clear, PAT bit clear -> IA32_PAT entry 1,
// which init() reprograms to WC (0x01). PAT overrides MTRRs, so this gives
// write-combined framebuffers even when firmware left MTRRs as UC.
constexpr u64 PTE_WC      = PTE_PWT;

// IA32_PAT
constexpr u32 MSR_PAT = 0x277;

bool cpu_has_pat() {
    u32 eax = 1, ebx = 0, ecx = 0, edx = 0;
    asm volatile("cpuid"
                 : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx & (1u << 16)) != 0;
}

// Reprograms IA32_PAT entry 1 (index PWT=1,PCD=0,PAT=0) from WT to WC.
// Other entries keep the architecture default so plain pages stay WB/WT/UC.
void pat_init() {
    if (!cpu_has_pat()) return;
    u32 low, high;
    asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(MSR_PAT));
    u64 pat = (static_cast<u64>(high) << 32) | low;
    pat &= ~0xFFull;                      // clear entry 0 shift window
    u64 entry1 = (pat >> 8) & 0xFF;
    if (entry1 == 0x01) return;           // already WC
    pat = (pat & ~0xFF00ull) | (0x01ull << 8); // entry 1 = WC
    // "A" only loads RAX on x86-64; wrmsr needs EDX:EAX.
    asm volatile("wrmsr"
                 :
                 : "c"(MSR_PAT),
                   "a"(static_cast<u32>(pat)),
                   "d"(static_cast<u32>(pat >> 32)));
    // Reload CR3 so the new PAT takes effect for existing mappings.
    u64 current_cr3;
    asm volatile("mov %%cr3, %0" : "=r"(current_cr3));
    asm volatile("mov %0, %%cr3" : : "r"(current_cr3) : "memory");
}

// Low 4 GiB identity map: PML4[0] -> one PDPT -> four PDs.  The first PD
// entry uses a 4 KiB page table so page 0 stays unmapped.
alignas(PAGE_SIZE) u64 g_pml4[ENTRIES];
alignas(PAGE_SIZE) u64 g_low_pdpt[ENTRIES];
alignas(PAGE_SIZE) u64 g_low_pd[4][ENTRIES];
alignas(PAGE_SIZE) u64 g_low_pt[ENTRIES];

// Higher-half window: four page directories cover physical 0..4 GiB with
// 2 MiB pages.  Static so the window exists before the physical allocator.
alignas(PAGE_SIZE) u64 g_high_pdpt[ENTRIES];
alignas(PAGE_SIZE) u64 g_high_pd[4][ENTRIES];

// Tables for regions outside the low 4 GiB, such as high MMIO framebuffers.
alignas(PAGE_SIZE) u64 g_pool[POOL_PAGES][ENTRIES];

usize g_pool_used = 0;
usize g_mapped_pages = 0;
bool g_enabled = false;
bool g_use_dynamic_tables = false; // static pool during early boot, phys pages later

u64* table_from(u64 entry) {
    return reinterpret_cast<u64*>(entry & PTE_ADDR);
}

// Kernel symbols live at KERNEL_VMA + physical address; page-table entries and
// CR3 need the physical address instead.
u64 kernel_phys(const void* address) {
    return reinterpret_cast<u64>(address) - paging::KERNEL_VMA;
}

u64* pool_alloc() {
    if (g_pool_used >= POOL_PAGES) {
        panic("paging: page-table pool exhausted");
    }
    u64* table = g_pool[g_pool_used++];
    memset(table, 0, PAGE_SIZE);
    return table;
}

struct TableAlloc {
    u64* virt;
    u64 phys;
};

TableAlloc alloc_table() {
    if (!g_use_dynamic_tables) {
        u64* table = pool_alloc();
        return {table, kernel_phys(table)};
    }
    const u64 phys = phys::alloc_page();
    if (phys == 0 || phys >= HIGH_PHYS_LIMIT) {
        panic("paging: page table outside the identity map");
    }
    // Identity-mapped physical address.  KERNEL_VMA + phys is NOT usable for
    // arbitrary allocator pages: the higher-half window only covers 1 GiB.
    auto* table = reinterpret_cast<u64*>(phys);
    memset(table, 0, PAGE_SIZE);
    return {table, phys};
}

u64* get_table(u64& entry) {
    if ((entry & PTE_PRESENT) == 0) {
        const TableAlloc table = alloc_table();
        entry = table.phys | PTE_PRESENT | PTE_WRITE;
    }
    return table_from(entry);
}

// Like get_table(), but marks every level as user-accessible.  Existing
// supervisor tables (such as the shared PML4[0] identity root) are reused and
// promoted; their leaf entries stay supervisor-only.
u64* get_user_table(u64& entry) {
    if ((entry & PTE_PRESENT) == 0) {
        const TableAlloc table = alloc_table();
        entry = table.phys | PTE_PRESENT | PTE_WRITE | PTE_USER;
    } else {
        entry |= PTE_USER;
    }
    return table_from(entry);
}

void invalidate_page(u64 address) {
    asm volatile("invlpg (%0)" : : "r"(address) : "memory");
}

void map_small_page(u64 address, u64 flags, bool merge_flags) {
    if (address < PAGE_SIZE || address > MAX_CANONICAL) return;
    const u64 index = (address >> 12) & (ENTRIES - 1);
    u64& entry = g_low_pt[index];
    if ((entry & PTE_PRESENT) != 0) {
        if ((entry & PTE_ADDR) != (address & PTE_ADDR)) {
            panic("paging: conflicting low identity mapping");
        }
        if (merge_flags) entry |= flags;
        return;
    }
    entry = address | PTE_PRESENT | PTE_WRITE | flags;
}

void map_large_page(u64 address, u64 flags, bool merge_flags) {
    if (address == 0 || address > MAX_CANONICAL) return;
    address &= ~(LARGE_PAGE - 1);

    const u64 pml4_index = (address >> 39) & (ENTRIES - 1);
    const u64 pdpt_index = (address >> 30) & (ENTRIES - 1);
    const u64 pd_index   = (address >> 21) & (ENTRIES - 1);

    u64* pdpt = get_table(g_pml4[pml4_index]);
    u64* pd   = get_table(pdpt[pdpt_index]);
    u64& entry = pd[pd_index];

    if ((entry & PTE_PRESENT) != 0) {
        if ((entry & PTE_LARGE) == 0) {
            panic("paging: 2 MiB slot already holds a page table");
        }
        if ((entry & PTE_ADDR) != address) {
            panic("paging: conflicting identity mapping");
        }
        // Merge cache-disable bits into an existing identity mapping.
        if (merge_flags) entry |= flags;
        return;
    }

    entry = address | PTE_PRESENT | PTE_WRITE | PTE_LARGE | flags;
    ++g_mapped_pages;
}

void map_range(u64 start, u64 end, u64 flags, bool merge_flags) {
    if (end <= start || start > MAX_CANONICAL) return;
    if (end > MAX_CANONICAL) end = MAX_CANONICAL;

    // Map the first 2 MiB with 4 KiB pages so page 0 stays unmapped.
    if (start < LARGE_PAGE) {
        u64 low_end = end < LARGE_PAGE ? end : LARGE_PAGE;
        u64 address = start & ~(PAGE_SIZE - 1);
        for (; address < low_end; address += PAGE_SIZE) {
            map_small_page(address, flags, merge_flags);
        }
        start = LARGE_PAGE;
    }
    if (end <= start) return;

    u64 first = start & ~(LARGE_PAGE - 1);
    u64 last  = (end + LARGE_PAGE - 1) & ~(LARGE_PAGE - 1);
    for (u64 address = first; address < last; address += LARGE_PAGE) {
        map_large_page(address, flags, merge_flags);
    }
}

void map_region(u64 address, u64 size, u64 flags, bool merge_flags) {
    if (address == 0 || size == 0 || address > MAX_CANONICAL) return;
    u64 end = size > MAX_CANONICAL - address ? MAX_CANONICAL : address + size;
    map_range(address, end, flags, merge_flags);
}

// Identity-map helper for device MMIO regions (PCI BARs etc.). MMIO must
// stay uncached so reads and writes reach the device in order.  Exported via
// paging.h for drivers.
} // namespace

namespace paging {

void map_device(u64 address, usize size) {
    map_region(address, size, PTE_UC, true);
}

void flush_tlb_page(u64 address) {
    invalidate_page(address);
}

namespace {

bool descriptor_is_usable(u32 type) {
    switch (type) {
        case 8:  // UnusableMemory
        case 11: // MemoryMappedIO (only the framebuffer is mapped explicitly)
        case 12: // MemoryMappedIOPortSpace
        case 15: // UnacceptedMemory
            return false;
        default:
            return true;
    }
}

} // namespace

void init(const wnk::BootInfo& bi) {
    // Program PAT before creating mappings so WC PTEs take effect at once.
    pat_init();
    memset(g_pml4, 0, sizeof(g_pml4));
    memset(g_low_pdpt, 0, sizeof(g_low_pdpt));
    memset(g_low_pd, 0, sizeof(g_low_pd));
    memset(g_low_pt, 0, sizeof(g_low_pt));
    memset(g_high_pdpt, 0, sizeof(g_high_pdpt));
    memset(g_high_pd, 0, sizeof(g_high_pd));
    g_pool_used = 0;
    g_mapped_pages = 0;

    g_pml4[0] = kernel_phys(g_low_pdpt) | PTE_PRESENT | PTE_WRITE;
    for (usize i = 0; i < 4; ++i) {
        g_low_pdpt[i] = kernel_phys(g_low_pd[i]) | PTE_PRESENT | PTE_WRITE;
    }
    g_low_pd[0][0] = kernel_phys(g_low_pt) | PTE_PRESENT | PTE_WRITE;

    // Kernel window: physical 0..4 GiB at KERNEL_VMA, built from 2 MiB pages.
    // 1 GiB pages are optional and some real CPUs lack them; relying on one
    // here crashed before the console was initialized.
    g_pml4[(KERNEL_VMA >> 39) & (ENTRIES - 1)] =
        kernel_phys(g_high_pdpt) | PTE_PRESENT | PTE_WRITE;
    g_high_pdpt[(KERNEL_VMA >> 30) & (ENTRIES - 1)] =
        kernel_phys(g_high_pd[0]) | PTE_PRESENT | PTE_WRITE;
    for (usize pd = 0; pd < 4; ++pd) {
        for (usize entry = 0; entry < ENTRIES; ++entry) {
            const u64 phys = static_cast<u64>(pd) * 1024 * 1024 * 1024 +
                             static_cast<u64>(entry) * LARGE_PAGE;
            g_high_pd[pd][entry] =
                phys | PTE_PRESENT | PTE_WRITE | PTE_LARGE;
        }
    }

    map_range(0x1000, 0x100000, 0, false);
    map_range(reinterpret_cast<u64>(&__kernel_phys_start),
              reinterpret_cast<u64>(&__kernel_phys_end), 0, false);

    // Identity-map usable RAM below 4 GiB; the allocator ignores the rest.
    // Also map non-conventional firmware/ACPI regions above 4 GiB so ACPI
    // tables, runtime data and bootloader handoff structures remain reachable
    // on real hardware (QEMU usually keeps them low).
    if (bi.memory_map != nullptr &&
        bi.descriptor_size >= sizeof(wnk::MemoryDescriptor)) {
        usize count = static_cast<usize>(bi.memory_map_size / bi.descriptor_size);
        for (usize i = 0; i < count; ++i) {
            const auto* descriptor = reinterpret_cast<const wnk::MemoryDescriptor*>(
                bi.memory_map + i * bi.descriptor_size);
            if (!descriptor_is_usable(descriptor->ty)) continue;

            u64 start = descriptor->phys_start;
            const bool conventional = descriptor->ty == 7; // EfiConventionalMemory
            if (start >= IDENTITY_LIMIT && conventional) continue;
            u64 max_pages = (start >= IDENTITY_LIMIT)
                                ? descriptor->page_count
                                : ((IDENTITY_LIMIT - start) / PAGE_SIZE);
            u64 pages = descriptor->page_count < max_pages ? descriptor->page_count : max_pages;
            if (start < IDENTITY_LIMIT && conventional) {
                if (pages == 0) continue;
                map_range(start, start + pages * PAGE_SIZE, 0, false);
            } else if (!conventional) {
                // Map selected firmware regions (may be above 4 GiB) so
                // ACPI/runtime pointers remain valid after CR3 switch.  Loader
                // buffers are mapped explicitly below; boot-services and
                // persistent-memory ranges are intentionally skipped so a huge
                // firmware descriptor cannot exhaust the page-table pool.
                const u32 ty = descriptor->ty;
                const bool firmware = (ty == 5 || ty == 6 || ty == 9 || ty == 10);
                if (firmware) {
                    u64 bytes = descriptor->page_count * PAGE_SIZE;
                    if (bytes != 0) map_region(start, bytes, 0, false);
                }
            }
        }
    }

    // Map BootInfo-owned ranges that may lie outside usable memory.  These
    // live in EfiLoaderData, which the memory-map walk above no longer maps.
    map_region(reinterpret_cast<u64>(&bi), sizeof(bi), 0, false);
    map_region(reinterpret_cast<u64>(bi.cpu_hw),
               sizeof(wnk::CpuHardwareInfo), 0, false);
    map_region(reinterpret_cast<u64>(bi.stats), sizeof(wnk::BootStats), 0, false);
    map_region(reinterpret_cast<u64>(bi.memory_map), bi.memory_map_size, 0, false);
    map_region(reinterpret_cast<u64>(bi.cmdline), bi.cmdline_len, 0, false);
    map_region(bi.initrd_addr, bi.initrd_size, 0, false);
    map_region(bi.initrd2_addr, bi.initrd2_size, 0, false);
    map_region(bi.rsdp, 64, 0, false);

    // WnkaBTIN lives in EfiLoaderData, which is not reported as conventional
    // memory.  Map the whole block so APs can keep using the handoff addresses
    // as identity-mapped pointers after loading the kernel PML4.
    if (bi.btin_addr != 0 && bi.btin_size != 0) {
        map_region(bi.btin_addr, bi.btin_size, 0, false);
    }

    if (bi.modules != nullptr) {
        map_region(reinterpret_cast<u64>(bi.modules),
                   bi.module_count * sizeof(wnk::ModuleInfo), 0, false);
        for (usize i = 0; i < bi.module_count; ++i) {
            const auto& module = bi.modules[i];
            map_region(module.address, module.size, 0, false);
            map_region(reinterpret_cast<u64>(module.name_ptr), module.name_len, 0, false);
        }
    }

    // Map the GOP framebuffer uncached, merging flags with existing mappings.
    if ((bi.flags & wnk::FLAG_FB_VALID) != 0) {
        const auto& fb = bi.framebuffer;
        if (fb.base_address != 0 && fb.base_address < MAX_CANONICAL &&
            fb.pixels_per_scan_line != 0 && fb.height != 0) {
            u64 pitch = fb.pixels_per_scan_line;
            u64 max_height = (MAX_CANONICAL - fb.base_address) / 4 / pitch;
            u64 height = fb.height < max_height ? fb.height : max_height;
            if (height != 0) {
                u64 bytes = pitch * height * 4;
                // Write-Combining: the framebuffer is written far more often
                // than read; WC coalesces writes and avoids uncached stalls.
                // Merge so a page already mapped by the identity map (some
                // firmware places the GOP buffer in low RAM) becomes WC too.
                map_range(fb.base_address, fb.base_address + bytes, PTE_WC, true);
            }
        }
    }

    // All tables are identity-mapped, so this CR3 switch preserves code and stack.
    asm volatile("mov %0, %%cr3" : : "r"(kernel_phys(g_pml4)) : "memory");
    g_enabled = true;
}

bool enabled() { return g_enabled; }

void enable_dynamic_tables() {
    // Only valid once phys::init() has populated the physical allocator;
    // before that, alloc_page() would return pages from an all-zero bitmap.
    g_use_dynamic_tables = true;
}

u64 kernel_root() { return kernel_phys(g_pml4); }
u64 cr3() {
    u64 value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}
usize mapped_large_pages() { return g_mapped_pages; }

bool is_mapped(u64 address) {
    if (address > MAX_CANONICAL) return false;

    const u64 pml4_entry = g_pml4[(address >> 39) & (ENTRIES - 1)];
    if ((pml4_entry & PTE_PRESENT) == 0) return false;

    const u64* pdpt = table_from(pml4_entry);
    const u64 pdpt_entry = pdpt[(address >> 30) & (ENTRIES - 1)];
    if ((pdpt_entry & PTE_PRESENT) == 0) return false;
    if ((pdpt_entry & PTE_LARGE) != 0) return true;

    const u64* pd = table_from(pdpt_entry);
    const u64 pd_entry = pd[(address >> 21) & (ENTRIES - 1)];
    if ((pd_entry & PTE_PRESENT) == 0) return false;
    if ((pd_entry & PTE_LARGE) != 0) return true;

    const u64* pt = table_from(pd_entry);
    return (pt[(address >> 12) & (ENTRIES - 1)] & PTE_PRESENT) != 0;
}

namespace {

bool in_user_range(u64 address) {
    if (address >= MODULE_BASE && address < MODULE_LIMIT) return false;
    return (address >= LINUX_USER_BASE && address < LINUX_USER_LIMIT) ||
           (address >= USER_BASE && address < USER_LIMIT);
}

// The identity map starts with large pages.  Split only the 1 GiB and 2 MiB
// regions that actually receive a user mapping, preserving the supervisor
// mappings everywhere else in the lower canonical half.  `root` is the
// physical PML4 of the address space being modified.
u64* user_pt(u64 root, u64 virt) {
    auto* pml4 = reinterpret_cast<u64*>(root); // identity-mapped physical page
    u64* pdpt = get_user_table(pml4[(virt >> 39) & (ENTRIES - 1)]);

    const usize pdpt_index = (virt >> 30) & (ENTRIES - 1);
    u64& pdpt_entry = pdpt[pdpt_index];
    const u64 base_1g = (virt >> 30) << 30;
    if ((pdpt_entry & PTE_PRESENT) == 0) {
        const TableAlloc table = alloc_table();
        pdpt_entry = table.phys | PTE_PRESENT | PTE_WRITE | PTE_USER;
    } else if ((pdpt_entry & PTE_LARGE) != 0) {
        const TableAlloc table = alloc_table();
        u64* pd = table.virt;
        for (usize i = 0; i < ENTRIES; ++i) {
            pd[i] = (base_1g + static_cast<u64>(i) * LARGE_PAGE) |
                    PTE_PRESENT | PTE_WRITE;
            invalidate_page(base_1g + static_cast<u64>(i) * LARGE_PAGE);
        }
        pdpt_entry = table.phys | PTE_PRESENT | PTE_WRITE | PTE_USER;
    } else {
        pdpt_entry |= PTE_USER;
    }

    u64* pd = table_from(pdpt_entry);
    const usize pd_index = (virt >> 21) & (ENTRIES - 1);
    u64& pd_entry = pd[pd_index];
    const u64 base_2m = base_1g + static_cast<u64>(pd_index) * LARGE_PAGE;
    if ((pd_entry & PTE_PRESENT) == 0) {
        const TableAlloc table = alloc_table();
        pd_entry = table.phys | PTE_PRESENT | PTE_WRITE | PTE_USER;
    } else if ((pd_entry & PTE_LARGE) != 0) {
        const u64 flags = pd_entry & (PTE_PWT | PTE_PCD);
        const TableAlloc table = alloc_table();
        u64* pt = table.virt;
        for (usize i = 0; i < ENTRIES; ++i) {
            pt[i] = (base_2m + static_cast<u64>(i) * PAGE_SIZE) |
                    PTE_PRESENT | PTE_WRITE | flags;
            invalidate_page(base_2m + static_cast<u64>(i) * PAGE_SIZE);
        }
        pd_entry = table.phys | PTE_PRESENT | PTE_WRITE | PTE_USER;
    } else {
        pd_entry |= PTE_USER;
    }
    return table_from(pd_entry);
}

// Copies one page-table subtree into a fresh address space.  `level` counts the
// table levels to clone below the entry (3 = PDPT, 2 = PD, 1 = PT).  Leaf PTEs
// and large pages are copied verbatim; the data pages are owned by Process.
u64 clone_subtable(u64 old_entry, int level) {
    if ((old_entry & PTE_PRESENT) == 0 || level == 0 ||
        (old_entry & PTE_LARGE) != 0) {
        return old_entry;
    }
    const TableAlloc table = alloc_table();
    auto* old = table_from(old_entry);
    for (usize i = 0; i < ENTRIES; ++i) {
        table.virt[i] = clone_subtable(old[i], level - 1);
    }
    return (old_entry & ~PTE_ADDR) | table.phys;
}

void free_subtable(u64 entry, int level) {
    if ((entry & PTE_PRESENT) == 0 || level == 0 ||
        (entry & PTE_LARGE) != 0) {
        return;
    }
    auto* table = table_from(entry);
    for (usize i = 0; i < ENTRIES; ++i) free_subtable(table[i], level - 1);
    phys::free_page(entry & PTE_ADDR);
}

} // namespace

u64 create_user_root() {
    const TableAlloc root = alloc_table();
    auto* old = g_pml4;
    auto* fresh = root.virt;
    for (usize i = 0; i < ENTRIES; ++i) {
        // The higher half (and every other non-user PML4 slot) is shared
        // read-only kernel mapping.  The lower half is deep-copied because
        // user leaves are interleaved with the identity map there.
        // Copy all three table levels (PDPT, PD and PT).  Sharing the leaf PT
        // would let a child's remap replace the parent's PTEs, so both tasks
        // would end up writing the same physical page.
        fresh[i] = i < ENTRIES / 2 ? clone_subtable(old[i], 3) : old[i];
    }
    return root.phys;
}

void destroy_user_root(u64 root) {
    if (root == 0 || root == kernel_phys(g_pml4)) return;
    auto* pml4 = reinterpret_cast<u64*>(root); // identity-mapped physical page
    for (usize i = 0; i < ENTRIES / 2; ++i) {
        free_subtable(pml4[i], 3);
    }
    phys::free_page(root);
}

bool map_user_page_in(u64 root, u64 virt, u64 phys_addr, bool writable,
                      bool write_combined) {
    if ((virt & (PAGE_SIZE - 1)) != 0 || (phys_addr & (PAGE_SIZE - 1)) != 0) return false;
    if (!in_user_range(virt)) return false;
    if (phys_addr >= HIGH_PHYS_LIMIT && !write_combined) {
        // The kernel reaches physical RAM through the 4 GiB identity map, so
        // anything above it cannot be shared with a user mapping.
        return false;
    }

    u64* pt = user_pt(root, virt);
    u64& entry = pt[(virt >> 12) & (ENTRIES - 1)];
    entry = phys_addr | PTE_PRESENT | PTE_USER;
    if (writable) entry |= PTE_WRITE;
    if (write_combined) entry |= PTE_WC;
    invalidate_page(virt);
    return true;
}

void unmap_user_page_in(u64 root, u64 virt) {
    if (!in_user_range(virt)) return;
    u64* pt = user_pt(root, virt);
    u64& entry = pt[(virt >> 12) & (ENTRIES - 1)];
    if ((entry & PTE_PRESENT) == 0) return;
    entry = 0;
    invalidate_page(virt);
}

bool map_user_page(u64 virt, u64 phys_addr, bool writable) {
    return map_user_page_in(kernel_root(), virt, phys_addr, writable);
}

void unmap_user_page(u64 virt) {
    unmap_user_page_in(kernel_root(), virt);
}

namespace {

bool in_module_window(u64 address) {
    return address >= MODULE_BASE && address < MODULE_LIMIT;
}

u64* module_pt(u64 virt) {
    u64* pdpt = get_table(g_pml4[(virt >> 39) & (ENTRIES - 1)]);
    u64* pd = get_table(pdpt[(virt >> 30) & (ENTRIES - 1)]);
    return get_table(pd[(virt >> 21) & (ENTRIES - 1)]);
}

} // namespace

bool map_module_page(u64 virt, u64 phys, bool writable) {
    if (!in_module_window(virt) || (virt & (PAGE_SIZE - 1)) != 0 ||
        (phys & (PAGE_SIZE - 1)) != 0) {
        return false;
    }
    u64& entry = module_pt(virt)[(virt >> 12) & (ENTRIES - 1)];
    if ((entry & PTE_PRESENT) != 0 && (entry & PTE_ADDR) != phys) {
        return false;
    }
    entry = phys | PTE_PRESENT;
    if (writable) entry |= PTE_WRITE;
    invalidate_page(virt);
    return true;
}

bool set_module_page_writable(u64 virt, bool writable) {
    if (!in_module_window(virt) || (virt & (PAGE_SIZE - 1)) != 0) return false;
    u64& entry = module_pt(virt)[(virt >> 12) & (ENTRIES - 1)];
    if ((entry & PTE_PRESENT) == 0) return false;
    if (writable) entry |= PTE_WRITE;
    else entry &= ~PTE_WRITE;
    invalidate_page(virt);
    return true;
}

void unmap_module_page(u64 virt) {
    if (!in_module_window(virt) || (virt & (PAGE_SIZE - 1)) != 0) return;
    const u64 pml4_entry = g_pml4[(virt >> 39) & (ENTRIES - 1)];
    if ((pml4_entry & PTE_PRESENT) == 0) return;
    const u64 pdpt_entry = table_from(pml4_entry)[(virt >> 30) & (ENTRIES - 1)];
    if ((pdpt_entry & PTE_PRESENT) == 0 || (pdpt_entry & PTE_LARGE) != 0) return;
    const u64 pd_entry = table_from(pdpt_entry)[(virt >> 21) & (ENTRIES - 1)];
    if ((pd_entry & PTE_PRESENT) == 0 || (pd_entry & PTE_LARGE) != 0) return;

    u64& entry = table_from(pd_entry)[(virt >> 12) & (ENTRIES - 1)];
    if ((entry & PTE_PRESENT) == 0) return;
    entry = 0;
    invalidate_page(virt);
}

bool is_user_mapped_in(u64 root, u64 address) {
    if (!in_user_range(address)) return false;

    auto* pml4 = reinterpret_cast<u64*>(root); // identity-mapped physical page
    const u64 pml4_entry = pml4[(address >> 39) & (ENTRIES - 1)];
    if ((pml4_entry & (PTE_PRESENT | PTE_USER)) != (PTE_PRESENT | PTE_USER)) return false;

    const u64 pdpt_entry = table_from(pml4_entry)[(address >> 30) & (ENTRIES - 1)];
    if ((pdpt_entry & (PTE_PRESENT | PTE_USER)) != (PTE_PRESENT | PTE_USER)) return false;
    if ((pdpt_entry & PTE_LARGE) != 0) return true;

    const u64 pd_entry = table_from(pdpt_entry)[(address >> 21) & (ENTRIES - 1)];
    if ((pd_entry & (PTE_PRESENT | PTE_USER)) != (PTE_PRESENT | PTE_USER)) return false;
    if ((pd_entry & PTE_LARGE) != 0) return true;

    const u64 entry = table_from(pd_entry)[(address >> 12) & (ENTRIES - 1)];
    return (entry & (PTE_PRESENT | PTE_USER)) == (PTE_PRESENT | PTE_USER);
}

bool is_user_mapped(u64 address) {
    return is_user_mapped_in(kernel_root(), address);
}

} // namespace paging
