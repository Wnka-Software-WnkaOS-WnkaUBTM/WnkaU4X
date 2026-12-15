/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "device/msix.h"
#include "arch/paging.h"
#include "core/log.h"
#include "device/device.h"
#include "device/pci.h"
#include "drivers/apic.h"
#include "mm/mm.h"

namespace {

bool decode_offset_bir(u32 value, u64& offset_out, u8& bir_out) {
    bir_out = static_cast<u8>(value & 7u);
    if (bir_out > 5) return false;
    offset_out = static_cast<u64>(value & 0xFFFFFFF8u);
    return true;
}

volatile u32 g_selftest_deliveries = 0;

void selftest_handler(InterruptFrame* frame) {
    (void)frame;
    g_selftest_deliveries = g_selftest_deliveries + 1;
    apic::eoi();
}

// Mask, restore every table entry, then restore Message Control exactly.
void restore_all(const msix::State& state) {
    const u8 ctrl_offset = static_cast<u8>(state.cap + 2);
    u16 control = pci::config_read16(state.bus, state.slot, state.func,
                                     ctrl_offset);
    control = static_cast<u16>((control & ~msix::ENABLE) | msix::FUNCTION_MASK);
    pci::config_write16(state.bus, state.slot, state.func, ctrl_offset,
                        control);

    if (state.saved_table != nullptr && state.table_virt != 0) {
        volatile u8* table = reinterpret_cast<volatile u8*>(state.table_virt);
        const usize bytes = static_cast<usize>(state.vector_count) * 16u;
        for (usize i = 0; i < bytes; ++i) table[i] = state.saved_table[i];
    }

    pci::config_write16(state.bus, state.slot, state.func, ctrl_offset,
                        state.original_control);
}

} // namespace

namespace msix {

bool detect(u8 bus, u8 slot, u8 func, Info& out) {
    out = Info{};
    u8 cap = 0;
    if (!pci::capability_find(bus, slot, func, CAP_ID, cap)) return false;

    const u16 control =
        pci::config_read16(bus, slot, func, static_cast<u8>(cap + 2));
    u64 table_offset = 0;
    u64 pba_offset = 0;
    u8 table_bir = 0;
    u8 pba_bir = 0;
    if (!decode_offset_bir(
            pci::config_read32(bus, slot, func, static_cast<u8>(cap + 4)),
            table_offset, table_bir) ||
        !decode_offset_bir(
            pci::config_read32(bus, slot, func, static_cast<u8>(cap + 8)),
            pba_offset, pba_bir)) {
        return false;
    }

    out.present = true;
    out.cap = cap;
    out.table_size = static_cast<u16>((control & TABLE_SIZE_MASK) + 1u);
    out.function_mask = (control & FUNCTION_MASK) != 0;
    out.enabled = (control & ENABLE) != 0;
    out.table_bir = table_bir;
    out.table_offset = table_offset;
    out.pba_bir = pba_bir;
    out.pba_offset = pba_offset;
    return true;
}

bool enable(u8 bus, u8 slot, u8 func, idt::Handler handler, State& state) {
    if (state.enabled || handler == nullptr) return false;

    Info info;
    if (!detect(bus, slot, func, info) || !info.present) return false;
    const u16 count = info.table_size;
    if (count == 0 || count > idt::MSI_VECTOR_COUNT) {
        log::printf("[msix] %u:%02u.%u: table size %u out of range\n",
                    bus, slot, func, count);
        return false;
    }

    u64 table_bar = 0;
    u64 table_bar_size = 0;
    u64 pba_bar = 0;
    u64 pba_bar_size = 0;
    if (!pci::bar_get(bus, slot, func, info.table_bir, table_bar,
                      table_bar_size) ||
        !pci::bar_get(bus, slot, func, info.pba_bir, pba_bar,
                      pba_bar_size)) {
        log::printf("[msix] %u:%02u.%u: invalid BAR(s)\n", bus, slot, func);
        return false;
    }

    // Both structures must fit inside their BAR(s). Use saturating checks so
    // a corrupt offset cannot wrap around.
    const u64 table_end = info.table_offset + static_cast<u64>(count) * 16u;
    const u64 pba_bytes = ((static_cast<u64>(count) + 63u) / 64u) * 8u;
    const u64 pba_end = info.pba_offset + pba_bytes;
    if (info.table_offset > table_bar_size ||
        table_end > table_bar_size || table_end < info.table_offset ||
        info.pba_offset > pba_bar_size || pba_end > pba_bar_size ||
        pba_end < info.pba_offset) {
        log::printf("[msix] %u:%02u.%u: table/PBA outside BAR\n",
                    bus, slot, func);
        return false;
    }

    const u8 ctrl_offset = static_cast<u8>(info.cap + 2);
    State saved{};
    saved.bus = bus;
    saved.slot = slot;
    saved.func = func;
    saved.cap = info.cap;
    saved.vector_count = count;
    saved.original_control =
        pci::config_read16(bus, slot, func, ctrl_offset);

    // Quiesce before touching the table.
    u16 control = static_cast<u16>(saved.original_control &
                                   ~(ENABLE | FUNCTION_MASK));
    control |= FUNCTION_MASK;
    pci::config_write16(bus, slot, func, ctrl_offset, control);

    // Map once: when both structures share a BAR the second mapping is a no-op
    // because map_device() merges flags on the same identity region.
    u64 map_phys = table_bar;
    usize map_size = static_cast<usize>(table_bar_size);
    if (info.table_bir != info.pba_bir) {
        if (pba_bar < map_phys) map_phys = pba_bar;
        const u64 end = table_bar + table_bar_size > pba_bar + pba_bar_size
            ? table_bar + table_bar_size : pba_bar + pba_bar_size;
        map_size = static_cast<usize>(end - map_phys);
    }
    paging::map_device(map_phys, map_size);

    const u64 table_virt = table_bar + info.table_offset;
    if (!paging::is_mapped(table_virt)) {
        pci::config_write16(bus, slot, func, ctrl_offset,
                            saved.original_control);
        return false;
    }
    saved.bar_phys = table_bar;
    saved.bar_size = static_cast<usize>(table_bar_size);
    saved.table_virt = table_virt;

    // Exact copy for rollback.
    saved.saved_table = static_cast<u8*>(heap::kmalloc(
        static_cast<usize>(count) * 16u));
    if (saved.saved_table == nullptr) {
        pci::config_write16(bus, slot, func, ctrl_offset,
                            saved.original_control);
        return false;
    }
    volatile u8* table = reinterpret_cast<volatile u8*>(table_virt);
    for (usize i = 0; i < static_cast<usize>(count) * 16u; ++i) {
        saved.saved_table[i] = table[i];
    }

    const u8 vector_base = idt::allocate_msi_vectors(static_cast<u8>(count));
    if (vector_base == 0) {
        heap::kfree(saved.saved_table);
        pci::config_write16(bus, slot, func, ctrl_offset,
                            saved.original_control);
        log::printf("[msix] %u:%02u.%u: no free IDT vectors\n",
                    bus, slot, func);
        return false;
    }
    for (u16 i = 0; i < count; ++i) {
        if (!idt::register_msi_handler(
                static_cast<u8>(vector_base + i), handler)) {
            idt::release_msi_vectors(vector_base,
                                     static_cast<u8>(count));
            heap::kfree(saved.saved_table);
            pci::config_write16(bus, slot, func, ctrl_offset,
                                saved.original_control);
            return false;
        }
    }

    const u32 address_lo = apic::msi_address_low(apic::local_id());
    const u32 address_hi = apic::msi_address_high();
    for (u16 i = 0; i < count; ++i) {
        volatile u8* entry = table + static_cast<usize>(i) * 16u;
        auto* words = reinterpret_cast<volatile u32*>(entry);
        words[0] = address_lo;
        words[1] = address_hi;
        words[2] = apic::msi_data(static_cast<u8>(vector_base + i));
        words[3] = 0; // unmasked
    }
    asm volatile("mfence" ::: "memory");

    control = static_cast<u16>(saved.original_control & ~FUNCTION_MASK);
    control &= static_cast<u16>(~ENABLE);
    pci::config_write16(bus, slot, func, ctrl_offset, control);
    control |= ENABLE;
    pci::config_write16(bus, slot, func, ctrl_offset, control);

    const u16 read_control =
        pci::config_read16(bus, slot, func, ctrl_offset);
    auto* words = reinterpret_cast<volatile u32*>(table);
    const bool programmed =
        (read_control & ENABLE) != 0 &&
        words[0] == address_lo && words[2] ==
            apic::msi_data(vector_base);
    if (!programmed) {
        idt::release_msi_vectors(vector_base, static_cast<u8>(count));
        restore_all(saved);
        heap::kfree(saved.saved_table);
        log::printf("[msix] %u:%02u.%u: readback mismatch\n", bus, slot, func);
        return false;
    }

    saved.enabled = true;
    saved.vector_base = vector_base;
    state = saved;
    return true;
}

bool disable(State& state) {
    if (!state.enabled) return false;
    idt::release_msi_vectors(state.vector_base,
                             static_cast<u8>(state.vector_count));
    restore_all(state);
    if (state.saved_table != nullptr) heap::kfree(state.saved_table);
    state.saved_table = nullptr;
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
        log::printf("[msix] self-test: no MSI-X capable PCI function\n");
        return false;
    }

    State state;
    if (!enable(target->bus_num, target->slot, target->func,
                &selftest_handler, state)) {
        log::printf("[msix] self-test: enable failed on %s\n", target->name);
        return false;
    }

    g_selftest_deliveries = 0;
    apic::send_self_ipi(state.vector_base);
    const u64 deadline =
        timer::ticks() + (timer::frequency() == 0 ? 1 : timer::frequency() / 10);
    while (g_selftest_deliveries == 0 && timer::ticks() < deadline) {
        asm volatile("hlt" : : : "memory");
    }
    const u32 deliveries = g_selftest_deliveries;

    const u16 control_before = pci::config_read16(
        target->bus_num, target->slot, target->func,
        static_cast<u8>(state.cap + 2));
    if (!disable(state)) {
        log::printf("[msix] self-test: disable failed on %s\n", target->name);
        return false;
    }
    const u16 control_after = pci::config_read16(
        target->bus_num, target->slot, target->func,
        static_cast<u8>(state.cap + 2));
    const bool restored = control_after == state.original_control;

    log::printf("[msix] self-test: %s vectors=%u base=%u enabled=%s "
                "deliveries=%u restored=%s\n",
                target->name, state.vector_count, state.vector_base,
                (control_before & ENABLE) != 0 ? "yes" : "NO",
                deliveries, restored ? "yes" : "NO");
    return (control_before & ENABLE) != 0 && deliveries != 0 && restored;
}

} // namespace msix