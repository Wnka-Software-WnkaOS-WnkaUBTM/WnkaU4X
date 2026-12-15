/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/sse.h"

namespace {

bool g_enabled = false;

} // namespace

namespace sse {

void init() {
    // Clear CR0.EM/TS (no x87 emulation, no lazy FPU switching) and enable
    // OSFXSR + OSXMMEXCPT in CR4.
    u64 cr0;
    asm volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~((1ull << 2) | (1ull << 3));
    asm volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");

    u64 cr4;
    asm volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ull << 9) | (1ull << 10);
    asm volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");

    // Default MXCSR: all exceptions masked, round-to-nearest.
    const u32 mxcsr = 0x1F80;
    asm volatile("ldmxcsr %0" : : "m"(mxcsr) : "memory");

    g_enabled = true;
}

bool enabled() { return g_enabled; }

} // namespace sse
