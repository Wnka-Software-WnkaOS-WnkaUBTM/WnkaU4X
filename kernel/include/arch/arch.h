/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Register state saved by src/arch/x86_64/isr.S; field order matches the pushes.
struct InterruptFrame {
    u64 rax, rbx, rcx, rdx, rsi, rdi, rbp;
    u64 r8, r9, r10, r11, r12, r13, r14, r15;
    u64 vector;
    u64 error;
    u64 rip;
    u64 cs;
    u64 rflags;
    u64 rsp;
    u64 ss;
};
static_assert(sizeof(InterruptFrame) == 22 * 8);

namespace gdt {
void init();

// Maximum number of processors supported by the per-CPU TSS table.  Matches
// wnkabtin::MAX_CPUS so every AP described by WnkaBTIN gets its own TSS
// descriptor (a shared descriptor is marked Busy by the first `ltr`).
constexpr u32 MAX_CPUS = 8;

// Loads the kernel GDT and a per-CPU TSS for `index` (0 is the BSP).  Called
// by each AP on its own CPU; `rsp0` is that AP's high-half kernel stack top.
void init_ap(u32 index, u64 rsp0);

// Sets the ring-0 stack used by interrupts that arrive from user mode.
void set_kernel_stack(u64 rsp0);
}

namespace idt {
void init();

// Re-loads the already-built kernel IDT on the current CPU.  Used by APs,
// which still carry the firmware's IDTR when they enter the kernel.
void reload();

using Handler = void (*)(InterruptFrame*);
// Installs a kernel handler on one of the test vectors 64..71.  The handler
// is responsible for its own EOI (LAPIC for IOAPIC-routed IRQs).
bool register_handler(u8 vector, Handler handler);
void unregister_handler(u8 vector);
bool handler_installed(u8 vector);

// MSI-capable vector range. These vectors are never used by the PIC (32..47),
// the IOAPIC test range (64..71) or the syscall gate (128).
constexpr u8 MSI_VECTOR_BASE = 0xC0;
constexpr u8 MSI_VECTOR_COUNT = 64;

// Allocates `count` consecutive vectors. `aligned` variant requires a
// power-of-two count and a base aligned to it (needed by multi-message MSI,
// which encodes the message index in the low data bits). MSI-X entries may
// use any count. Returns 0 on failure; release with the same base/count.
u8 allocate_msi_vectors(u8 count);
u8 allocate_msi_vectors_aligned(u8 count);
void release_msi_vectors(u8 base, u8 count);
bool register_msi_handler(u8 vector, Handler handler);
void unregister_msi_handler(u8 vector);

// General PIC IRQ handlers (irq = 0..15). IRQ0 stays the timer, IRQ1 the
// keyboard; other lines may be claimed by one driver at a time.
bool register_pic_handler(u8 irq, Handler handler);
void unregister_pic_handler(u8 irq);
}

namespace pic {
void remap();
void mask_all();
void unmask(u8 irq);
void mask(u8 irq);
void send_eoi(u8 irq);
}

namespace timer {
void init(u32 hz);
u64 ticks();
u64 ticks_ns();
u32 frequency();
void on_irq();
}

namespace keyboard {
void init();
int getchar();
// Non-destructive: true when getchar() would return a buffered key.
bool available();
bool check_ctrl_c();
// Current modifier state.  Used by graphical clients and the
// editor) that receive ordinary key bytes and need to tell Ctrl+W from w.
bool ctrl_down();
bool shift_down();
bool alt_down();
bool num_lock_on();
bool caps_lock_on();
bool scroll_lock_on();
// Sets the NumLock/CapsLock/ScrollLock LEDs (non-blocking, safe from IRQ).
bool set_leds(bool num_lock, bool caps_lock, bool scroll_lock);
// Feeds a PS/2 set-1 scancode into the same state machine as IRQ1. Used by
// the USB HID boot-keyboard driver.
void inject(u8 scancode);
void on_irq();
}

WNK_NORETURN void reboot();
// ACPI/QEMU soft power-off; falls back to a reset when ACPI is unavailable.
WNK_NORETURN void poweroff();
WNK_NORETURN void halt_forever() __attribute__((noreturn));
