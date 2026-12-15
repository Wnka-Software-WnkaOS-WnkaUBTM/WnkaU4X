/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "user/syscall.h"
#include "core/types.h"

// The kernel CS/SS are 0x08/0x10. STAR encodes ring-0 selectors in bits
// 47:32 and the ring-3 CS base 0x23 in bits 63:48; sysretq derives CS/SS
// 0x33/0x2b (see src/arch/x86_64/gdt.cpp).
extern "C" void syscall_entry(void);

namespace {

constexpr u64 MSR_EFER   = 0xC0000080;
constexpr u64 MSR_STAR   = 0xC0000081;
constexpr u64 MSR_LSTAR  = 0xC0000082;
constexpr u64 MSR_CSTAR  = 0xC0000083;
constexpr u64 MSR_SFMASK = 0xC0000084;

// On x86-64 the "A" constraint only loads RAX; wrmsr needs EDX:EAX.  Always
// split the value explicitly so the high dword is not left as garbage.
u64 read_msr(u32 msr) {
    u32 low, high;
    asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return (static_cast<u64>(high) << 32) | low;
}

void write_msr(u32 msr, u64 value) {
    asm volatile("wrmsr"
                 :
                 : "c"(msr),
                   "a"(static_cast<u32>(value)),
                   "d"(static_cast<u32>(value >> 32)));
}

} // namespace

namespace syscall {

void init_gate() {
    // Long mode alone is not enough: the `syscall` instruction raises #UD
    // unless IA32_EFER.SCE is set.
    write_msr(static_cast<u32>(MSR_EFER), read_msr(static_cast<u32>(MSR_EFER)) | 1ull);

    // Static glibc contains baseline AVX code (e.g. _dl_aux_init).  Without
    // CR4.OSXSAVE and XCR0 those instructions raise #UD in ring 3.  Note that
    // CPUID.OSXSAVE only reports the state of CR4, so test XSAVE/AVX instead.
    u32 eax = 0, ebx = 0, ecx = 0, edx = 0;
    asm volatile("cpuid"
                 : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                 : "a"(1), "c"(0));
    if (((ecx >> 26) & 1) != 0 && ((ecx >> 28) & 1) != 0) {
        u64 cr4;
        asm volatile("mov %%cr4, %0" : "=r"(cr4));
        // CR4.OSFXSR=9, CR4.OSXMMEXCPT=10, CR4.OSXSAVE=18.  Bit 15 is
        // reserved on x86-64 and writing it causes #GP(0).
        cr4 |= (1ull << 9) | (1ull << 10) | (1ull << 18);
        asm volatile("mov %0, %%cr4" : : "r"(cr4));
        asm volatile("xsetbv" : : "c"(0u), "a"(0x7u), "d"(0u)); // x87|SSE|AVX
    }

    // sysretq sets CS = STAR[63:48] + 0x13 and SS = STAR[63:48] + 0x0b.
    // With 0x23 this yields the Linux selectors 0x33/0x2b; the GDT provides
    // valid ring-3 descriptors at both (see src/arch/x86_64/gdt.cpp).
    const u64 star = (static_cast<u64>(0x23) << 48) |
                     (static_cast<u64>(0x08) << 32);
    const u64 handler = reinterpret_cast<u64>(&syscall_entry);
    write_msr(static_cast<u32>(MSR_STAR), star);
    write_msr(static_cast<u32>(MSR_LSTAR), handler);
    write_msr(static_cast<u32>(MSR_CSTAR), handler);
    // Keep IF set while in the kernel so hlt-based waits still tick.
    write_msr(static_cast<u32>(MSR_SFMASK), 0);
}

} // namespace syscall
