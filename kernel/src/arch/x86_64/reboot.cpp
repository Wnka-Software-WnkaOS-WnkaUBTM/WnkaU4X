/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/arch.h"
#include "arch/io.h"

WNK_NORETURN void halt_forever() {
    interrupts_disable();
    for (;;) cpu_halt();
}

WNK_NORETURN void reboot() {
    interrupts_disable();

    // PCI reset control register (works on QEMU and most chipsets).
    outb(0xCF9, 0x02);
    io_wait();
    outb(0xCF9, 0x06);

    // Keyboard controller reset.
    for (int i = 0; i < 100000; ++i) {
        if ((inb(0x64) & 0x02) == 0) break;
    }
    outb(0x64, 0xFE);

    // Last resort: a triple fault.
    struct WNK_PACKED DescriptorPointer {
        u16 limit;
        u64 base;
    } null_idt{0, 0};
    asm volatile("lidt %0" : : "m"(null_idt) : "memory");
    asm volatile("int3");

    halt_forever();
}
