/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "device/irq.h"
#include "core/log.h"
#include "device/device.h"
#include "device/pci.h"
#include "drivers/apic.h"

namespace {

constexpr u16 COMMAND_INTERRUPT_DISABLE = 0x0400; // bit 10

void selftest_handler(InterruptFrame* frame) {
    (void)frame;
    // INTx handlers receive PIC EOI from the dispatcher; MSI/MSI-X handlers
    // must acknowledge the LAPIC themselves. A redundant LAPIC EOI is
    // harmless, so this handler is valid for every mode.
    apic::eoi();
}

} // namespace

namespace pci_irq {

const char* mode_name(Mode mode) {
    switch (mode) {
        case Mode::None: return "none";
        case Mode::INTx: return "intx";
        case Mode::MSI: return "msi";
        case Mode::MSI_X: return "msix";
    }
    return "?";
}

bool enable(u8 bus, u8 slot, u8 func, idt::Handler handler, State& state) {
    if (state.active || handler == nullptr) return false;
    state = State{};
    state.bus = bus;
    state.slot = slot;
    state.func = func;

    if (msix::enable(bus, slot, func, handler, state.msix_state)) {
        state.mode = Mode::MSI_X;
        state.active = true;
        return true;
    }
    if (msi::enable(bus, slot, func, 1, handler, state.msi_state)) {
        state.mode = Mode::MSI;
        state.active = true;
        return true;
    }

    const u8 irq = static_cast<u8>(
        pci::config_read8(bus, slot, func, 0x3C));
    const u16 command = pci::config_read16(bus, slot, func, 0x04);
    if (irq == 0 || irq >= 16 ||
        !idt::register_pic_handler(irq, &selftest_handler)) {
        return false;
    }
    state.original_command = command;
    state.irq_line = irq;
    pci::config_write16(bus, slot, func, 0x04,
                        static_cast<u16>(command & ~COMMAND_INTERRUPT_DISABLE));
    pic::unmask(irq);
    state.mode = Mode::INTx;
    state.active = true;
    return true;
}

bool disable(State& state) {
    if (!state.active) return false;
    switch (state.mode) {
        case Mode::MSI_X:
            msix::disable(state.msix_state);
            break;
        case Mode::MSI:
            msi::disable(state.msi_state);
            break;
        case Mode::INTx:
            pic::mask(state.irq_line);
            idt::unregister_pic_handler(state.irq_line);
            pci::config_write16(state.bus, state.slot, state.func, 0x04,
                                state.original_command);
            break;
        case Mode::None:
            break;
    }
    state.active = false;
    state.mode = Mode::None;
    return true;
}

bool selftest() {
    State state;
    const device::Device* target = nullptr;
    bool enabled = false;
    for (usize i = 0; i < device::count(); ++i) {
        const device::Device* dev = device::at(i);
        if (dev == nullptr || dev->bus != device::BusType::PCI) continue;
        if (enable(dev->bus_num, dev->slot, dev->func,
                   &selftest_handler, state)) {
            target = dev;
            enabled = true;
            break;
        }
    }
    if (!enabled || target == nullptr) {
        log::printf("[irq] self-test: no PCI function supports any mode\n");
        return false;
    }
    const Mode selected = state.mode;
    const bool restored = disable(state);
    log::printf("[irq] self-test: %s selected %s, restored=%s\n",
                target->name, mode_name(selected),
                restored ? "yes" : "NO");
    return restored && selected != Mode::None;
}

} // namespace pci_irq