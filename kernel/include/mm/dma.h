/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Single DMA API for all USB host controllers. There is no IOMMU in this
// kernel, so the DMA address seen by a device equals the physical address;
// the API validates alignment, contiguous allocation and address limits
// instead of pretending to translate.
namespace dma {

struct Constraints {
    u64 max_address; // highest physical address the device can address
    u64 alignment;   // power-of-two alignment of every descriptor buffer
    bool coherent;   // mapping must be uncached for coherent DMA
};

// Published controller limits. Descriptor layouts themselves belong to the
// UHCI/OHCI/EHCI drivers, not to this module.
extern const Constraints UHCI;
extern const Constraints OHCI;
extern const Constraints EHCI;
// xHCI data structures (DCBAA, command/event rings, contexts) must be
// 64-byte aligned. The physical allocator only returns addresses below 4 GiB,
// so AC64-capable controllers still see an addressable buffer.
extern const Constraints XHCI;

struct Buffer {
    u64 phys = 0;        // physical start address
    u64 dma_address = 0; // address programmed into the controller
    void* virt = nullptr; // kernel virtual address (identity map)
    usize size = 0;       // requested size
    usize pages = 0;      // pages actually allocated
    bool coherent = false;
};

bool valid(const Constraints& constraints);

// Allocates physically contiguous pages satisfying `constraints`. Returns
// nullptr on any failure (no fake success).
Buffer* alloc(usize size, const Constraints& constraints);
void free(Buffer* buffer);

// Identity mapping check used by drivers before programming a descriptor.
bool address_ok(const Buffer& buffer, const Constraints& constraints);

// Self-test: allocates with each controller's constraints, verifies address
// range, alignment and a write/read pattern, then frees everything.
bool selftest();

} // namespace dma