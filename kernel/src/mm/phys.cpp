/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "mm/mm.h"
#include "arch/paging.h"
#include "core/spinlock.h"
#include "core/string.h"

extern "C" {
extern u8 __kernel_phys_start;
extern u8 __kernel_phys_end;
}

namespace {

constexpr u64 PAGE_SIZE = 4096;
constexpr u64 MAX_PHYSICAL = 4ull * 1024 * 1024 * 1024; // 4 GiB
constexpr usize MAX_PAGES = static_cast<usize>(MAX_PHYSICAL / PAGE_SIZE);

u8 g_bitmap[MAX_PAGES / 8];
u8 g_managed_bitmap[MAX_PAGES / 8];
u8 g_allocated_bitmap[MAX_PAGES / 8];
usize g_free_page_count = 0;
usize g_usable_page_count = 0;
usize g_hint = MAX_PAGES - 1;
// Page tables and user stacks are allocated by every CPU while programs start
// in parallel; without this lock two CPUs can hand out the same physical page.
SpinLock g_phys_lock;

bool page_is_free(usize page) {
    return (g_bitmap[page >> 3] & (1u << (page & 7))) == 0;
}

bool page_is_managed(usize page) {
    return (g_managed_bitmap[page >> 3] & (1u << (page & 7))) != 0;
}

bool page_is_allocated(usize page) {
    return (g_allocated_bitmap[page >> 3] & (1u << (page & 7))) != 0;
}

void set_page_used(usize page) {
    g_bitmap[page >> 3] |= static_cast<u8>(1u << (page & 7));
}

void set_page_free(usize page) {
    g_bitmap[page >> 3] &= static_cast<u8>(~(1u << (page & 7)));
}

void set_page_managed(usize page) {
    g_managed_bitmap[page >> 3] |= static_cast<u8>(1u << (page & 7));
}

void set_page_allocated(usize page, bool allocated) {
    if (allocated) g_allocated_bitmap[page >> 3] |= static_cast<u8>(1u << (page & 7));
    else g_allocated_bitmap[page >> 3] &= static_cast<u8>(~(1u << (page & 7)));
}

void mark_free_range(u64 start, u64 end) {
    if (end <= start) return;
    u64 first = start / PAGE_SIZE;
    u64 last = (end + PAGE_SIZE - 1) / PAGE_SIZE;
    if (first >= MAX_PAGES) return;
    if (last > MAX_PAGES) last = MAX_PAGES;
    for (u64 page = first; page < last; ++page) {
        usize index = static_cast<usize>(page);
        if (!page_is_managed(index)) {
            set_page_managed(index);
            ++g_usable_page_count;
        }
        if (!page_is_free(index)) {
            set_page_free(index);
            ++g_free_page_count;
        }
    }
}

void mark_used_range(u64 start, u64 end) {
    if (end <= start) return;
    u64 first = start / PAGE_SIZE;
    u64 last = (end + PAGE_SIZE - 1) / PAGE_SIZE;
    if (first >= MAX_PAGES) return;
    if (last > MAX_PAGES) last = MAX_PAGES;
    for (u64 page = first; page < last; ++page) {
        if (page_is_free(static_cast<usize>(page))) {
            set_page_used(static_cast<usize>(page));
            if (g_free_page_count > 0) --g_free_page_count;
        }
    }
}

} // namespace

namespace phys {

void init(const wnk::BootInfo& bi) {
    memset(g_bitmap, 0xFF, sizeof(g_bitmap));
    memset(g_managed_bitmap, 0x00, sizeof(g_managed_bitmap));
    memset(g_allocated_bitmap, 0x00, sizeof(g_allocated_bitmap));
    g_free_page_count = 0;
    g_usable_page_count = 0;

    // Mark conventional RAM free.
    if (bi.memory_map != nullptr && bi.descriptor_size >= sizeof(wnk::MemoryDescriptor)) {
        usize count = static_cast<usize>(bi.memory_map_size / bi.descriptor_size);
        for (usize i = 0; i < count; ++i) {
            const auto* desc = reinterpret_cast<const wnk::MemoryDescriptor*>(
                bi.memory_map + i * bi.descriptor_size);
            if (desc->ty != wnk::EFI_CONVENTIONAL_MEMORY) continue;
            u64 start = desc->phys_start;
            u64 end = start + desc->page_count * PAGE_SIZE;
            if (end > MAX_PHYSICAL) end = MAX_PHYSICAL;
            mark_free_range(start, end);
        }
    }

    // Reserve low memory and the kernel image.
    mark_used_range(0, 0x100000);
    mark_used_range(reinterpret_cast<u64>(&__kernel_phys_start),
                    reinterpret_cast<u64>(&__kernel_phys_end));

    // Reserve firmware-owned structures.
    if (bi.memory_map != nullptr) {
        mark_used_range(reinterpret_cast<u64>(bi.memory_map), reinterpret_cast<u64>(bi.memory_map) + bi.memory_map_size);
    }
    if (bi.cmdline != nullptr) {
        mark_used_range(reinterpret_cast<u64>(bi.cmdline), reinterpret_cast<u64>(bi.cmdline) + bi.cmdline_len);
    }
    if (bi.cpu_hw != nullptr) {
        mark_used_range(reinterpret_cast<u64>(bi.cpu_hw), reinterpret_cast<u64>(bi.cpu_hw) + sizeof(wnk::CpuHardwareInfo));
    }
    if (bi.stats != nullptr) {
        mark_used_range(reinterpret_cast<u64>(bi.stats), reinterpret_cast<u64>(bi.stats) + sizeof(wnk::BootStats));
    }
    if (bi.modules != nullptr) {
        mark_used_range(reinterpret_cast<u64>(bi.modules),
                        reinterpret_cast<u64>(bi.modules) + bi.module_count * sizeof(wnk::ModuleInfo));
        for (usize i = 0; i < bi.module_count; ++i) {
            const auto& module = bi.modules[i];
            mark_used_range(module.address, module.address + module.size);
            // WnkaUBTM packs module names into a LOADER_DATA page that is not
            // necessarily shared with cmdline; reserve it explicitly so the
            // physical allocator cannot hand the names back to a driver.
            if (module.name_ptr != nullptr && module.name_len != 0) {
                mark_used_range(reinterpret_cast<u64>(module.name_ptr),
                                reinterpret_cast<u64>(module.name_ptr) + module.name_len);
            }
        }
    }
    if (bi.initrd_addr != 0 && bi.initrd_size != 0) {
        mark_used_range(bi.initrd_addr, bi.initrd_addr + bi.initrd_size);
    }
    // initrd2 (the installation payload) is a bootloader allocation, not
    // conventional memory; reserve it or the allocator can hand its pages
    // out and corrupt winst.tar while the installer is streaming it.
    if (bi.initrd2_addr != 0 && bi.initrd2_size != 0) {
        mark_used_range(bi.initrd2_addr, bi.initrd2_addr + bi.initrd2_size);
    }
    if (bi.rsdp != 0) {
        mark_used_range(bi.rsdp, bi.rsdp + 4096);
    }
    if ((bi.flags & wnk::FLAG_FB_VALID) != 0 && bi.framebuffer.base_address != 0) {
        u64 fb_size = bi.framebuffer.pixels_per_scan_line * bi.framebuffer.height * 4;
        mark_used_range(bi.framebuffer.base_address, bi.framebuffer.base_address + fb_size);
    }

    g_hint = MAX_PAGES - 1;
}

u64 alloc_page() {
    return alloc_pages(1);
}

u64 alloc_pages(usize count) {
    if (count == 0) return 0;

    spinlock_lock(&g_phys_lock);
    usize run = 0;
    for (usize page = g_hint; page > 0; --page) {
        if (page_is_free(page)) {
            ++run;
            if (run == count) {
                usize first = page;
                for (usize i = 0; i < count; ++i) {
                    set_page_used(first + i);
                    set_page_allocated(first + i, true);
                }
                if (g_free_page_count >= count) g_free_page_count -= count;
                else g_free_page_count = 0;
                g_hint = first > 1 ? first - 1 : 0;
                spinlock_unlock(&g_phys_lock);
                return static_cast<u64>(first) * PAGE_SIZE;
            }
        } else {
            run = 0;
        }
    }
    spinlock_unlock(&g_phys_lock);
    return 0;
}

void free_page(u64 address) {
    (void)free_pages(address, 1);
}

usize free_pages(u64 address, usize count) {
    if (count == 0) return 0;
    spinlock_lock(&g_phys_lock);
    u64 first = address / PAGE_SIZE;
    usize released = 0;
    for (usize i = 0; i < count; ++i) {
        u64 page = first + i;
        if (page >= MAX_PAGES) break;
        usize index = static_cast<usize>(page);
        if (!page_is_allocated(index)) continue;
        set_page_allocated(index, false);
        if (!page_is_free(index)) {
            set_page_free(index);
            ++g_free_page_count;
            if (index > g_hint) g_hint = index;
        }
        ++released;
    }
    spinlock_unlock(&g_phys_lock);
    return released;
}

usize total_pages() { return g_usable_page_count; }
usize free_pages() { return g_free_page_count; }
usize used_pages() { return g_usable_page_count - g_free_page_count; }

const char* type_name(u32 type) {
    switch (type) {
        case 0:  return "Reserved";
        case 1:  return "LoaderCode";
        case 2:  return "LoaderData";
        case 3:  return "BootServicesCode";
        case 4:  return "BootServicesData";
        case 5:  return "RuntimeServicesCode";
        case 6:  return "RuntimeServicesData";
        case 7:  return "Conventional";
        case 8:  return "Unusable";
        case 9:  return "ACPIReclaim";
        case 10: return "ACPINvs";
        case 11: return "MMC";
        case 12: return "MMCPort";
        case 13: return "PALCode";
        case 14: return "Persistent";
        case 15: return "Unaccepted";
        default: return "OEM/Unknown";
    }
}

} // namespace phys
