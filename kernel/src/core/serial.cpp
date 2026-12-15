/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "console/serial.h"
#include "core/format.h"
#include "core/spinlock.h"
#include "arch/io.h"

namespace serial {

namespace {

constexpr u16 COM1 = 0x3F8;

SpinLock g_output_lock;

void out_byte(void*, char c) {
    // Wait for the transmit holding register to empty.
    for (int spin = 0; spin < 100000; ++spin) {
        if ((inb(COM1 + 5) & 0x20) != 0) break;
    }
    outb(COM1, static_cast<u8>(c));
}

void emit(char c) {
    if (c == '\n') out_byte(nullptr, '\r');
    out_byte(nullptr, c);
}

} // namespace

void init() {
    outb(COM1 + 1, 0x00); // disable UART interrupts
    outb(COM1 + 3, 0x80); // enable DLAB
    outb(COM1 + 0, 0x01); // divisor 1 = 115200 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); // 8 bits, no parity, one stop bit
    outb(COM1 + 2, 0xC7); // enable and clear FIFOs, 14-byte threshold
    outb(COM1 + 4, 0x0B); // IRQs enabled, RTS/DSR set
}

void putc(char c) {
    spinlock_lock(&g_output_lock);
    emit(c);
    spinlock_unlock(&g_output_lock);
}

void puts(const char* s) {
    if (s == nullptr) return;
    spinlock_lock(&g_output_lock);
    while (*s != '\0') emit(*s++);
    spinlock_unlock(&g_output_lock);
}

void write(const char* data, usize len) {
    spinlock_lock(&g_output_lock);
    for (usize i = 0; i < len; ++i) emit(data[i]);
    spinlock_unlock(&g_output_lock);
}

void vprintf(const char* fmt, va_list ap) {
    spinlock_lock(&g_output_lock);
    format_v(out_byte, nullptr, fmt, ap);
    spinlock_unlock(&g_output_lock);
}

void printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

int try_getc() {
    if ((inb(COM1 + 5) & 0x01) == 0) return -1;
    return static_cast<int>(inb(COM1));
}

bool input_ready() {
    return (inb(COM1 + 5) & 0x01) != 0;
}

} // namespace serial
