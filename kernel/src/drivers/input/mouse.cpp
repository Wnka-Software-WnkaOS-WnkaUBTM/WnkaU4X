/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/mouse.h"
#include "arch/arch.h"
#include "arch/io.h"
#include "core/config.h"
#include "core/log.h"

namespace {

constexpr u16 PS2_DATA = 0x60;
constexpr u16 PS2_STATUS = 0x64;
constexpr u16 PS2_CMD = 0x64;

constexpr u8 STATUS_OUTPUT_FULL = 0x01;
constexpr u8 STATUS_INPUT_FULL = 0x02;
constexpr u8 STATUS_AUX_DATA = 0x20;

bool g_present = false;
volatile i32 g_dx = 0;
volatile i32 g_dy = 0;
volatile u8 g_buttons = 0;
volatile u32 g_packets = 0;

u8 g_packet[3];
usize g_packet_index = 0;

// idt::register_pic_handler() takes a plain Handler; forward IRQ12 to the
// mouse decoder.
void pic_irq_handler(InterruptFrame*) { mouse::on_irq(); }

// Keeps IRQ1/IRQ12 from stealing controller bytes during the init sequence.
struct IrqGuard {
    IrqGuard() { interrupts_disable(); }
    ~IrqGuard() { interrupts_enable(); }
};

bool wait_input_clear() {
    for (u32 i = 0; i < 100000; ++i) {
        if ((inb(PS2_STATUS) & STATUS_INPUT_FULL) == 0) return true;
    }
    return false;
}

bool wait_output_full() {
    for (u32 i = 0; i < 100000; ++i) {
        if ((inb(PS2_STATUS) & STATUS_OUTPUT_FULL) != 0) return true;
    }
    return false;
}

void flush_output() {
    for (u32 i = 0; i < 64; ++i) {
        if ((inb(PS2_STATUS) & STATUS_OUTPUT_FULL) == 0) return;
        (void)inb(PS2_DATA);
    }
}

bool command(u8 value) {
    if (!wait_input_clear()) return false;
    outb(PS2_CMD, value);
    return true;
}

bool aux_write(u8 value) {
    if (!wait_input_clear()) return false;
    outb(PS2_CMD, 0xD4); // next byte goes to the auxiliary device
    if (!wait_input_clear()) return false;
    outb(PS2_DATA, value);
    if (!wait_output_full()) return false;
    return inb(PS2_DATA) == 0xFA;
}

} // namespace

namespace mouse {

void init() {
    g_present = false;

    const bool driver_enabled =
        config::read_bool("/cfg/sys/drivers/ps2.conf", "mouse", true);
    const bool mouse_enabled =
        config::read_bool("/cfg/sys/mouse/mouse.conf", "enabled", true);
    if (!driver_enabled || !mouse_enabled) {
        log::printf("[mouse] disabled by configuration\n");
        return;
    }

    IrqGuard guard;
    flush_output();

    // Enable the auxiliary port.
    if (!command(0xA8)) {
        log::printf("[mouse] PS/2 controller does not accept 0xA8\n");
        return;
    }

    // Enable IRQ12 and the auxiliary clock.  Some firmware leaves the
    // controller without a readable config byte; fall back to a sane value
    // (keyboard+mouse IRQ, translation) instead of disabling the mouse.
    u8 cfg = 0x47;
    bool have_cfg = false;
    if (command(0x20) && wait_output_full()) {
        cfg = inb(PS2_DATA);
        have_cfg = true;
    }
    cfg |= 0x02;   // IRQ12
    cfg &= ~0x20;  // enable auxiliary device clock
    if (!command(0x60) || !wait_input_clear()) {
        log::printf("[mouse] cannot write PS/2 controller config\n");
        return;
    }
    outb(PS2_DATA, cfg);
    if (!have_cfg) {
        log::printf("[mouse] controller config unreadable, using 0x%x\n",
                    static_cast<unsigned>(cfg));
    }

    // Defaults, then enable data reporting.
    const bool defaults = aux_write(0xF6);
    const bool reporting = aux_write(0xF4);

    g_dx = 0;
    g_dy = 0;
    g_buttons = 0;
    g_packets = 0;
    g_packet_index = 0;

    if (!reporting) {
        log::printf("[mouse] device did not acknowledge 0xF4\n");
        return;
    }

    // IRQ12 is on the slave PIC, so the cascade line (IRQ2) must be open too.
    if (!idt::register_pic_handler(12, &pic_irq_handler)) {
        log::printf("[mouse] IRQ12 already claimed\n");
    }
    pic::unmask(2);
    pic::unmask(12);
    g_present = true;
    log::printf("[mouse] PS/2 mouse ready (IRQ12, defaults=%s)\n",
                defaults ? "ok" : "partial");
}

bool present() { return g_present; }

void on_irq() {
    const u8 status = inb(PS2_STATUS);
    if ((status & STATUS_OUTPUT_FULL) == 0) return;
    if ((status & STATUS_AUX_DATA) == 0) {
        // Keyboard byte delivered on IRQ12: discard it.  IRQ1 handles the
        // normal keyboard stream.
        (void)inb(PS2_DATA);
        return;
    }

    const u8 byte = inb(PS2_DATA);

    if (g_packet_index == 0) {
        // First byte must have bit 3 set (PS/2 packet sync).
        if ((byte & 0x08) == 0) return;
    }
    g_packet[g_packet_index++] = byte;
    if (g_packet_index < 3) return;
    g_packet_index = 0;

    const u8 flags = g_packet[0];
    if (flags & 0xC0) return; // overflow, drop the packet

    g_dx += static_cast<i8>(g_packet[1]);
    g_dy += static_cast<i8>(g_packet[2]); // PS/2: positive is up
    g_buttons = static_cast<u8>(flags & 0x07);
    g_packets = g_packets + 1;
}

void inject(u8 flags, i8 dx, i8 dy) {
    // USB HID boot-mouse reports are converted to the same PS/2-style packet
    // fields so existing consumers need no changes.
    if ((flags & 0xC0) != 0) return; // overflow, drop
    g_dx += dx;
    g_dy += dy;
    g_buttons = static_cast<u8>(flags & 0x07);
    g_packets = g_packets + 1;
    g_present = true;
}

State read() {
    State state;
    interrupts_disable();
    state.dx = g_dx;
    state.dy = g_dy;
    state.buttons = g_buttons;
    g_dx = 0;
    g_dy = 0;
    interrupts_enable();
    return state;
}

u32 packets() { return g_packets; }

} // namespace mouse
