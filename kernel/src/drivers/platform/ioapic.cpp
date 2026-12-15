/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/ioapic.h"
#include "acpi/acpi.h"
#include "arch/arch.h"
#include "arch/io.h"
#include "arch/paging.h"
#include "core/log.h"
#include "core/string.h"
#include "drivers/apic.h"
#include "drivers/rtc.h"

namespace {

constexpr u32 IOAPIC_REG_ID = 0x00;
constexpr u32 IOAPIC_REG_VERSION = 0x01;
constexpr u32 IOAPIC_REDIR_BASE = 0x10;
constexpr u8 TEST_VECTOR = 64;

volatile u32 g_test_deliveries = 0;
volatile u32 g_test_eois = 0;

void test_irq_handler(InterruptFrame* frame) {
    (void)frame;
    g_test_deliveries = g_test_deliveries + 1;
    rtc::clear_periodic();
    apic::eoi();
    g_test_eois = g_test_eois + 1;
}

ioapic::Controller g_controllers[8];
usize g_count = 0;
bool g_initialized = false;

bool find_controller(u32 gsi, usize& index_out, u32& local_index_out) {
    for (usize i = 0; i < g_count; ++i) {
        const auto& c = g_controllers[i];
        if (gsi >= c.gsi_base && gsi < c.gsi_base + c.entries) {
            index_out = i;
            local_index_out = gsi - c.gsi_base;
            return true;
        }
    }
    return false;
}

// I/O APIC registers are memory-mapped (IOREGSEL at +0x00, IOWIN at +0x10),
// not x86 I/O ports.  outl() truncates the 32-bit MMIO address to a 16-bit
// port, so all accesses must go through volatile pointers.  paging::map_device()
// has already identity-mapped the region as uncached.
volatile u32* select_register(const ioapic::Controller& c) {
    return reinterpret_cast<volatile u32*>(static_cast<usize>(c.address));
}

u32 read_register(const ioapic::Controller& c, u32 reg) {
    interrupts_disable();
    *select_register(c) = reg;
    const u32 value = *(select_register(c) + 4); // +0x10 bytes
    interrupts_enable();
    return value;
}

void write_register(const ioapic::Controller& c, u32 reg, u32 value) {
    interrupts_disable();
    *select_register(c) = reg;
    *(select_register(c) + 4) = value;
    interrupts_enable();
}

} // namespace

namespace ioapic {

void init() {
    if (g_initialized) return;
    g_initialized = true;
    const auto& madt = acpi::madt();
    if (!madt.present) return;

    for (usize i = 0; i < madt.ioapic_count && g_count < 8; ++i) {
        const auto& desc = madt.ioapic[i];
        if (desc.address == 0) continue;
        paging::map_device(desc.address, 0x20);
        auto& c = g_controllers[g_count];
        c.address = desc.address;
        c.gsi_base = desc.gsi_base;

        const u32 version = read_register(c, IOAPIC_REG_VERSION);
        c.entries = static_cast<u32>(((version >> 16) & 0xFFu) + 1);
        if (c.entries == 0 || c.entries > 256) {
            log::printf("[ioapic] controller at 0x%x: invalid version 0x%x\n",
                        desc.address, version);
            continue;
        }
        c.id = static_cast<u8>((read_register(c, IOAPIC_REG_ID) >> 24) & 0xFFu);
        c.initialized = true;
        const char prefix[] = "ioapic";
        for (usize digit = 0; digit < sizeof(prefix) - 1; ++digit) {
            c.name[digit] = prefix[digit];
        }
        c.name[sizeof(prefix) - 1] = static_cast<char>('0' + g_count);
        c.name[sizeof(prefix)] = '\0';
        log::printf("[ioapic] %s at 0x%x: GSI %u..%u, id=%u\n",
                    c.name, desc.address, c.gsi_base,
                    c.gsi_base + c.entries - 1, c.id);
        ++g_count;
    }
}

usize count() { return g_count; }

const Controller& at(usize index) {
    static const Controller empty;
    return index < g_count ? g_controllers[index] : empty;
}

bool read_entry(u32 gsi, u64& entry_out) {
    usize index = 0;
    u32 local = 0;
    if (!find_controller(gsi, index, local)) return false;
    const auto& c = g_controllers[index];
    const u32 low = read_register(c, IOAPIC_REDIR_BASE + local * 2);
    const u32 high = read_register(c, IOAPIC_REDIR_BASE + local * 2 + 1);
    entry_out = static_cast<u64>(low) | (static_cast<u64>(high) << 32);
    return true;
}

bool write_entry(u32 gsi, u64 entry) {
    usize index = 0;
    u32 local = 0;
    if (!find_controller(gsi, index, local)) return false;
    const auto& c = g_controllers[index];
    write_register(c, IOAPIC_REDIR_BASE + local * 2,
                   static_cast<u32>(entry & 0xFFFFFFFFu));
    write_register(c, IOAPIC_REDIR_BASE + local * 2 + 1,
                   static_cast<u32>(entry >> 32));
    return true;
}

bool set_mask(u32 gsi, bool masked) {
    u64 entry = 0;
    if (!read_entry(gsi, entry)) return false;
    if (masked) entry |= 1u << 16;
    else entry &= ~(1ull << 16);
    return write_entry(gsi, entry);
}

bool set_route(u32 gsi, u8 vector, u8 destination_apic, u8 polarity,
               u8 trigger) {
    if (vector < 16) return false;
    if (polarity != 0 && polarity != 1 && polarity != 3) return false;
    if (trigger != 0 && trigger != 1 && trigger != 3) return false;

    u64 entry = vector; // delivery mode = fixed (bits 8-10 = 0)
    if (polarity == 3) entry |= 1ull << 13;
    if (trigger == 3) entry |= 1ull << 15;
    entry |= static_cast<u64>(destination_apic) << 56;
    entry |= 1ull << 16; // start masked, caller unmasks with set_mask()
    return write_entry(gsi, entry);
}

u32 source_to_gsi(u8 source) {
    const auto& madt = acpi::madt();
    for (usize i = 0; i < madt.override_count; ++i) {
        if (madt.override_[i].bus == 0 && madt.override_[i].source == source) {
            return madt.override_[i].gsi;
        }
    }
    return source;
}

u16 source_flags(u8 source) {
    const auto& madt = acpi::madt();
    for (usize i = 0; i < madt.override_count; ++i) {
        if (madt.override_[i].bus == 0 && madt.override_[i].source == source) {
            return madt.override_[i].flags;
        }
    }
    return 0; // default: active-high, edge
}

void print() {
    init();
    if (g_count == 0) {
        log::printf("IOAPIC: no controller found in ACPI MADT\n");
        return;
    }
    log::printf("IOAPIC: %u controller(s), PIC remains the active interrupt path\n",
                static_cast<unsigned>(g_count));
    for (usize i = 0; i < g_count; ++i) {
        const auto& c = g_controllers[i];
        log::printf("  %s: base=0x%x GSI base=%u entries=%u id=%u state=%s\n",
                    c.name, c.address, c.gsi_base, c.entries, c.id,
                    c.initialized ? "initialized" : "failed");
        // Show a compact routing table (first 16 pins).
        for (u32 pin = 0; pin < c.entries && pin < 16; ++pin) {
            u64 entry = 0;
            if (!read_entry(c.gsi_base + pin, entry)) continue;
            const u8 vector = static_cast<u8>(entry & 0xFFu);
            const u8 destination = static_cast<u8>((entry >> 56) & 0xFFu);
            const bool masked = (entry & (1u << 16)) != 0;
            log::printf("    GSI %-3u vec=%-3u dest=%-3u %s\n",
                        c.gsi_base + pin, vector, destination,
                        masked ? "masked" : "enabled");
        }
    }
    const auto& madt = acpi::madt();
    for (usize i = 0; i < madt.override_count; ++i) {
        const auto& o = madt.override_[i];
        log::printf("  override IRQ %u -> GSI %u (%s, %s)\n", o.source, o.gsi,
                    acpi::polarity_name(o.flags), acpi::trigger_name(o.flags));
    }
}

bool irq_delivery_test() {
    init();
    if (!apic::present() || g_count == 0) {
        log::printf("ioapic test: no LAPIC/IOAPIC available\n");
        return false;
    }
    const u32 gsi = source_to_gsi(8); // RTC periodic interrupt
    const u8 destination = apic::local_id();
    g_test_deliveries = 0;
    g_test_eois = 0;

    if (!idt::register_handler(TEST_VECTOR, test_irq_handler)) {
        log::printf("ioapic test: cannot install handler on vector %u\n",
                    TEST_VECTOR);
        return false;
    }
    if (!set_route(gsi, TEST_VECTOR, destination, 0, 1)) {
        idt::unregister_handler(TEST_VECTOR);
        log::printf("ioapic test: cannot route GSI %u\n", gsi);
        return false;
    }

    rtc::disable_periodic();
    rtc::clear_periodic();
    pic::mask(8); // suppress PIC delivery of IRQ8 for this test
    set_mask(gsi, false);
    rtc::enable_periodic();

    const u32 hz = timer::frequency();
    const u64 deadline = timer::ticks() + (hz == 0 ? 300 : hz * 3);
    while (g_test_deliveries == 0 && timer::ticks() < deadline) {
        asm volatile("hlt" : : : "memory");
    }
    const u32 deliveries = g_test_deliveries;
    const u32 eois = g_test_eois;
    u64 configured = 0;
    read_entry(gsi, configured);
    const u8 rtc_c = rtc::reg_c();
    log::printf("ioapic test debug: entry=0x%016llx cmosC=0x%02x\n",
                static_cast<unsigned long long>(configured), rtc_c);

    // Restore the original interrupt environment.
    rtc::disable_periodic();
    rtc::clear_periodic();
    set_mask(gsi, true);
    pic::unmask(8);
    idt::unregister_handler(TEST_VECTOR);

    log::printf("ioapic test: GSI %u -> vector %u, CPU %u: "
                "%u delivery(s), %u LAPIC EOI(s): %s\n",
                gsi, TEST_VECTOR, destination, deliveries, eois,
                deliveries != 0 && eois == deliveries ? "PASS" : "FAIL");
    return deliveries != 0 && eois == deliveries;
}

} // namespace ioapic