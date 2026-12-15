/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "acpi/acpi.h"
#include "arch/arch.h"
#include "arch/io.h"

WNK_NORETURN void poweroff() {
    interrupts_disable();

    // ACPI soft power button: SLP_TYPa = 5 (QEMU and most firmware), SLP_EN.
    const u16 pm1a = acpi::fadt().pm1a_control;
    if (pm1a != 0) {
        outw(pm1a, static_cast<u16>((5u << 10) | (1u << 13)));
    }

    // QEMU ISA debug-exit port (when the device is present).
    outw(0x604, 0x2000);

    // Last resort: full reset via the PCI reset control register.
    outb(0xCF9, 0x0E);

    halt_forever();
}
