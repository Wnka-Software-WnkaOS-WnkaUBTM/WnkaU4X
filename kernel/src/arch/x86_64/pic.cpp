/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/arch.h"
#include "arch/io.h"

namespace {

constexpr u16 PIC1_CMD  = 0x20;
constexpr u16 PIC1_DATA = 0x21;
constexpr u16 PIC2_CMD  = 0xA0;
constexpr u16 PIC2_DATA = 0xA1;

} // namespace

namespace pic {

void remap() {
    outb(PIC1_CMD, 0x11); io_wait();
    outb(PIC2_CMD, 0x11); io_wait();
    outb(PIC1_DATA, 0x20); io_wait();
    outb(PIC2_DATA, 0x28); io_wait();
    outb(PIC1_DATA, 0x04); io_wait(); // slave on IRQ2
    outb(PIC2_DATA, 0x02); io_wait();
    outb(PIC1_DATA, 0x01); io_wait();
    outb(PIC2_DATA, 0x01); io_wait();
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void mask_all() {
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void unmask(u8 irq) {
    u16 port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    u8 bit = static_cast<u8>(irq & 7);
    outb(port, static_cast<u8>(inb(port) & ~(1u << bit)));
}

void mask(u8 irq) {
    u16 port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    u8 bit = static_cast<u8>(irq & 7);
    outb(port, static_cast<u8>(inb(port) | (1u << bit)));
}

void send_eoi(u8 irq) {
    if (irq >= 8) outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

} // namespace pic
