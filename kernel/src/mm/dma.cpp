/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "mm/dma.h"
#include "arch/paging.h"
#include "core/log.h"
#include "core/string.h"
#include "mm/mm.h"

namespace {

constexpr u64 PAGE_SIZE = 4096;

bool is_power_of_two(u64 value) {
    return value != 0 && (value & (value - 1)) == 0;
}

usize pages_for(usize size) {
    return (size + PAGE_SIZE - 1) / PAGE_SIZE;
}

} // namespace

namespace dma {

const Constraints UHCI = {0xFFFFFFFFull, 16, true};
const Constraints OHCI = {0xFFFFFFFFull, 256, true};
const Constraints EHCI = {0xFFFFFFFFull, 32, true};
const Constraints XHCI = {0xFFFFFFFFull, 64, true};

bool valid(const Constraints& c) {
    return is_power_of_two(c.alignment) && c.max_address >= PAGE_SIZE;
}

bool address_ok(const Buffer& buffer, const Constraints& c) {
    if (!valid(c) || buffer.phys == 0 || buffer.virt == nullptr) return false;
    if ((buffer.phys & (c.alignment - 1)) != 0) return false;
    if (buffer.phys + buffer.size - 1 > c.max_address) return false;
    return buffer.coherent == c.coherent;
}

Buffer* alloc(usize size, const Constraints& constraints) {
    if (size == 0 || !valid(constraints)) return nullptr;
    if (size > constraints.max_address) return nullptr;
    const usize count = pages_for(size);
    if (count == 0 || count > constraints.max_address / PAGE_SIZE) {
        return nullptr;
    }

    auto* buffer = static_cast<Buffer*>(heap::kzalloc(sizeof(Buffer)));
    if (buffer == nullptr) return nullptr;

    const u64 physical = phys::alloc_pages(count);
    if (physical == 0) {
        heap::kfree(buffer);
        return nullptr;
    }
    if ((physical & (constraints.alignment - 1)) != 0 ||
        physical + size - 1 > constraints.max_address) {
        phys::free_pages(physical, count);
        heap::kfree(buffer);
        return nullptr;
    }

    // Kernel page tables identity-map low physical memory. map_device() marks
    // the region uncached, which is what coherent DMA descriptors require.
    paging::map_device(physical, count * PAGE_SIZE);
    if (!paging::is_mapped(physical)) {
        phys::free_pages(physical, count);
        heap::kfree(buffer);
        return nullptr;
    }

    buffer->phys = physical;
    buffer->dma_address = physical; // no IOMMU in this kernel
    buffer->virt = reinterpret_cast<void*>(physical);
    buffer->size = size;
    buffer->pages = count;
    buffer->coherent = constraints.coherent;
    return buffer;
}

void free(Buffer* buffer) {
    if (buffer == nullptr) return;
    if (buffer->phys != 0 && buffer->pages != 0) {
        phys::free_pages(buffer->phys, buffer->pages);
    }
    buffer->phys = 0;
    buffer->dma_address = 0;
    buffer->virt = nullptr;
    buffer->size = 0;
    buffer->pages = 0;
    heap::kfree(buffer);
}

bool selftest() {
    const Constraints* all[4] = {&UHCI, &OHCI, &EHCI, &XHCI};
    const char* names[4] = {"UHCI", "OHCI", "EHCI", "XHCI"};
    bool ok = true;
    for (u8 i = 0; i < 4; ++i) {
        Buffer* buffer = alloc(1024, *all[i]);
        if (buffer == nullptr || !address_ok(*buffer, *all[i])) {
            log::printf("[dma] %s: allocation/address check FAILED\n",
                        names[i]);
            if (buffer != nullptr) free(buffer);
            ok = false;
            continue;
        }
        auto* bytes = static_cast<u8*>(buffer->virt);
        for (usize j = 0; j < buffer->size; ++j) {
            bytes[j] = static_cast<u8>(j * 7 + i);
        }
        bool pattern_ok = true;
        for (usize j = 0; j < buffer->size; ++j) {
            if (bytes[j] != static_cast<u8>(j * 7 + i)) {
                pattern_ok = false;
                break;
            }
        }
        log::printf("[dma] %s: phys=0x%llx align=0x%llx pattern=%s\n",
                    names[i], static_cast<unsigned long long>(buffer->phys),
                    static_cast<unsigned long long>(all[i]->alignment),
                    pattern_ok ? "ok" : "FAILED");
        if (!pattern_ok) ok = false;
        free(buffer);
    }
    return ok;
}

} // namespace dma