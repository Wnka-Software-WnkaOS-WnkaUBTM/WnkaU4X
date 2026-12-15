/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "device/msi.h"
#include "core/log.h"
#include "device/pci.h"
#include "drivers/apic.h"

namespace {

u8 mme_from_count(u8 count) {
    u8 mme = 0;
    while ((1u << mme) < count) ++mme;
    return mme;
}

u8 data_offset(bool address64) {
    return address64 ? 0x0C : 0x08;
}

u8 mask_offset(bool address64) {
    return address64 ? 0x10 : 0x0A;
}

u32 all_messages_mask(u8 messages) {
    return messages >= 32 ? 0xFFFFFFFFu : ((1u << messages) - 1u);
}

// Disables MSI, masks everything and restores the exact registers captured in
// `state`. Shared by disable() and by every rollback path in enable().
void restore_registers(const msi::State& state) {
    const u8 ctrl_offset = static_cast<u8>(state.cap + 2);
    const u8 data_off = data_offset(state.address64);

    u16 control = pci::config_read16(state.bus, state.slot, state.func,
                                     ctrl_offset);
    control &= static_cast<u16>(~msi::FLAG_ENABLE);
    pci::config_write16(state.bus, state.slot, state.func, ctrl_offset,
                        control);

    if (state.per_vector_mask) {
        pci::config_write32(state.bus, state.slot, state.func,
                            static_cast<u8>(state.cap +
                                            mask_offset(state.address64)),
                            all_messages_mask(32));
    }

    pci::config_write32(state.bus, state.slot, state.func,
                        static_cast<u8>(state.cap + 4),
                        state.original_address_lo);
    if (state.address64) {
        pci::config_write32(state.bus, state.slot, state.func,
                            static_cast<u8>(state.cap + 8),
                            state.original_address_hi);
    }
    pci::config_write16(state.bus, state.slot, state.func, data_off,
                        static_cast<u16>(state.original_data));
    pci::config_write16(state.bus, state.slot, state.func, ctrl_offset,
                        state.original_control);
}

volatile u32 g_selftest_deliveries = 0;

void selftest_handler(InterruptFrame* frame) {
    (void)frame;
    g_selftest_deliveries = g_selftest_deliveries + 1;
    apic::eoi();
}

} // namespace

namespace msi {

bool detect(u8 bus, u8 slot, u8 func, Info& out) {
    out = Info{};
    u8 cap = 0;
    if (!pci::capability_find(bus, slot, func, pci::CAP_ID_MSI, cap)) {
        return false;
    }

    const u16 control =
        pci::config_read16(bus, slot, func, static_cast<u8>(cap + 2));
    const u8 mms = static_cast<u8>((control & MMS_MASK) >> MMS_SHIFT);
    if (mms > 5) return false; // reserved encoding

    out.present = true;
    out.cap = cap;
    out.address64 = (control & FLAG_64BIT) != 0;
    out.per_vector_mask = (control & FLAG_MASKBIT) != 0;
    out.messages_supported = static_cast<u8>(1u << mms);
    out.messages_enabled =
        static_cast<u8>(1u << ((control & MME_MASK) >> MME_SHIFT));
    return true;
}

bool enable(u8 bus, u8 slot, u8 func, u8 count, idt::Handler handler,
            State& state) {
    if (state.enabled || handler == nullptr) return false;

    Info info;
    if (!detect(bus, slot, func, info) || !info.present) return false;
    if (count == 0 || (count & (count - 1)) != 0 ||
        count > info.messages_supported) {
        log::printf("[msi] %u:%02u.%u: count=%u unsupported (max=%u)\n",
                    bus, slot, func, count, info.messages_supported);
        return false;
    }
    const u8 mme = mme_from_count(count);
    const u8 ctrl_offset = static_cast<u8>(info.cap + 2);
    const u8 data_off = data_offset(info.address64);

    State saved{};
    saved.bus = bus;
    saved.slot = slot;
    saved.func = func;
    saved.cap = info.cap;
    saved.address64 = info.address64;
    saved.per_vector_mask = info.per_vector_mask;
    saved.original_control =
        pci::config_read16(bus, slot, func, ctrl_offset);
    saved.original_address_lo =
        pci::config_read32(bus, slot, func, static_cast<u8>(info.cap + 4));
    saved.original_address_hi = info.address64
        ? pci::config_read32(bus, slot, func, static_cast<u8>(info.cap + 8))
        : 0;
    saved.original_data = pci::config_read16(bus, slot, func, data_off);

    // Quiesce the function before touching message registers.
    u16 control = saved.original_control;
    control &= static_cast<u16>(~(FLAG_ENABLE | MME_MASK));
    pci::config_write16(bus, slot, func, ctrl_offset, control);
    if (info.per_vector_mask) {
        pci::config_write32(bus, slot, func,
                            static_cast<u8>(info.cap +
                                            mask_offset(info.address64)),
                            all_messages_mask(info.messages_supported));
    }

    const u8 vector_base = idt::allocate_msi_vectors_aligned(count);
    if (vector_base == 0) {
        log::printf("[msi] %u:%02u.%u: no free IDT vectors\n", bus, slot, func);
        restore_registers(saved);
        return false;
    }

    for (u8 i = 0; i < count; ++i) {
        if (!idt::register_msi_handler(
                static_cast<u8>(vector_base + i), handler)) {
            idt::release_msi_vectors(vector_base, count);
            restore_registers(saved);
            return false;
        }
    }

    const u32 address_lo = apic::msi_address_low(apic::local_id());
    const u32 address_hi = apic::msi_address_high();
    const u32 data = apic::msi_data(vector_base);

    pci::config_write32(bus, slot, func, static_cast<u8>(info.cap + 4),
                        address_lo);
    if (info.address64) {
        pci::config_write32(bus, slot, func, static_cast<u8>(info.cap + 8),
                            address_hi);
    }
    pci::config_write16(bus, slot, func, data_off,
                        static_cast<u16>(data));

    control = saved.original_control;
    control &= static_cast<u16>(~(FLAG_ENABLE | MME_MASK));
    control |= static_cast<u16>(mme << MME_SHIFT);
    pci::config_write16(bus, slot, func, ctrl_offset, control);

    if (info.per_vector_mask) {
        const u32 mask = all_messages_mask(info.messages_supported) &
                         ~all_messages_mask(count);
        pci::config_write32(bus, slot, func,
                            static_cast<u8>(info.cap +
                                            mask_offset(info.address64)),
                            mask);
    }

    control |= FLAG_ENABLE;
    pci::config_write16(bus, slot, func, ctrl_offset, control);

    // Verify what the device actually latched. A write that did not stick is
    // a failure, not a success.
    const u16 read_control =
        pci::config_read16(bus, slot, func, ctrl_offset);
    const u32 read_address_lo =
        pci::config_read32(bus, slot, func, static_cast<u8>(info.cap + 4));
    const u32 read_address_hi = info.address64
        ? pci::config_read32(bus, slot, func, static_cast<u8>(info.cap + 8))
        : 0;
    const u16 read_data = pci::config_read16(bus, slot, func, data_off);
    if (read_control != control || read_address_lo != address_lo ||
        read_address_hi != address_hi ||
        read_data != static_cast<u16>(data)) {
        log::printf("[msi] %u:%02u.%u: cap=%02x %s readback mismatch "
                    "ctrl=%04x/%04x addr=%08x/%08x hi=%08x/%08x "
                    "data(off=%02x)=%04x/%04x\n",
                    bus, slot, func, info.cap,
                    info.address64 ? "addr64" : "addr32",
                    read_control, control,
                    read_address_lo, address_lo, read_address_hi, address_hi,
                    data_off, read_data, static_cast<u16>(data));
        idt::release_msi_vectors(vector_base, count);
        restore_registers(saved);
        return false;
    }

    saved.enabled = true;
    saved.vector_base = vector_base;
    saved.vector_count = count;
    state = saved;
    return true;
}

bool disable(State& state) {
    if (!state.enabled) return false;
    restore_registers(state);
    idt::release_msi_vectors(state.vector_base, state.vector_count);
    state.enabled = false;
    return true;
}

bool selftest() {
    g_selftest_deliveries = 0;

    const device::Device* target = nullptr;
    for (usize i = 0; i < device::count(); ++i) {
        const device::Device* dev = device::at(i);
        if (dev == nullptr || dev->bus != device::BusType::PCI) continue;
        Info info;
        if (detect(dev->bus_num, dev->slot, dev->func, info) && info.present) {
            target = dev;
            break;
        }
    }

    if (target == nullptr) {
        log::printf("[msi] self-test: no PCI function with MSI capability\n");
        return false;
    }

    State state;
    if (!enable(target->bus_num, target->slot, target->func, 1,
                &selftest_handler, state)) {
        log::printf("[msi] self-test: enable failed on %s\n", target->name);
        return false;
    }

    const u8 vector = state.vector_base;
    const u16 control = pci::config_read16(
        target->bus_num, target->slot, target->func,
        static_cast<u8>(state.cap + 2));
    const u32 address = pci::config_read32(
        target->bus_num, target->slot, target->func,
        static_cast<u8>(state.cap + 4));
    const u16 data = pci::config_read16(
        target->bus_num, target->slot, target->func,
        data_offset(state.address64));
    const bool programmed = (control & FLAG_ENABLE) != 0 &&
        address == apic::msi_address_low(apic::local_id()) &&
        data == static_cast<u16>(vector);

    g_selftest_deliveries = 0;
    apic::send_self_ipi(vector);
    const u64 deadline =
        timer::ticks() + (timer::frequency() == 0 ? 1 : timer::frequency() / 10);
    while (g_selftest_deliveries == 0 && timer::ticks() < deadline) {
        asm volatile("hlt" : : : "memory");
    }
    const u32 deliveries = g_selftest_deliveries;

    if (!disable(state)) {
        log::printf("[msi] self-test: disable failed on %s\n", target->name);
        return false;
    }

    const u16 restored_control = pci::config_read16(
        target->bus_num, target->slot, target->func,
        static_cast<u8>(state.cap + 2));
    const u32 restored_address = pci::config_read32(
        target->bus_num, target->slot, target->func,
        static_cast<u8>(state.cap + 4));
    const u16 restored_data = pci::config_read16(
        target->bus_num, target->slot, target->func,
        data_offset(state.address64));
    const bool restored = restored_control == state.original_control &&
        restored_address == state.original_address_lo &&
        restored_data == static_cast<u16>(state.original_data);

    log::printf("[msi] self-test: %s vector=%u programmed=%s "
                "deliveries=%u restored=%s\n",
                target->name, static_cast<unsigned>(vector),
                programmed ? "yes" : "NO", deliveries,
                restored ? "yes" : "NO");
    return programmed && deliveries != 0 && restored;
}

} // namespace msi