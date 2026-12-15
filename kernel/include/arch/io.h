/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

WNK_INLINE void outb(u16 port, u8 value) {
    asm volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

WNK_INLINE u8 inb(u16 port) {
    u8 value;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

WNK_INLINE void outw(u16 port, u16 value) {
    asm volatile("outw %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

WNK_INLINE u16 inw(u16 port) {
    u16 value;
    asm volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

WNK_INLINE void outl(u16 port, u32 value) {
    asm volatile("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

WNK_INLINE u32 inl(u16 port) {
    u32 value;
    asm volatile("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

WNK_INLINE void io_wait() { outb(0x80, 0); }

WNK_INLINE void cpu_halt() {
    asm volatile("cli; hlt");
}

WNK_INLINE void cpu_relax() { asm volatile("pause"); }

WNK_INLINE void interrupts_enable() { asm volatile("sti" : : : "memory"); }
WNK_INLINE void interrupts_disable() { asm volatile("cli" : : : "memory"); }
