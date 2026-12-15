/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/apic.h"
#include "arch/arch.h"
#include "arch/paging.h"
#include "core/log.h"

namespace {

constexpr u32 MSR_APIC_BASE = 0x1B;
constexpr u32 APIC_ENABLE_BIT = 1u << 11;

// LAPIC register offsets.
constexpr u32 APIC_ID = 0x020;
constexpr u32 APIC_VERSION = 0x030;
constexpr u32 APIC_SVR = 0x0F0;
constexpr u32 APIC_LVT_TIMER = 0x320;
constexpr u32 APIC_TIMER_INITIAL = 0x380;
constexpr u32 APIC_TIMER_CURRENT = 0x390;
constexpr u32 APIC_TIMER_DIVIDE = 0x3E0;
constexpr u32 APIC_TIMER_PERIODIC = 1u << 17;
constexpr u32 APIC_EOI = 0x0B0;
constexpr u32 APIC_ICR_LOW = 0x300;
constexpr u32 APIC_ICR_HIGH = 0x310;
constexpr u32 ICR_SELF_SHORTHAND = 1u << 18; // bits 19:17 = 001b

u64 rdmsr(u32 msr) {
    u32 low = 0;
    u32 high = 0;
    asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return static_cast<u64>(low) | (static_cast<u64>(high) << 32);
}

void wrmsr(u32 msr, u64 value) {
    asm volatile("wrmsr"
                 :
                 : "c"(msr), "a"(static_cast<u32>(value)),
                   "d"(static_cast<u32>(value >> 32))
                 : "memory");
}

volatile u32* g_lapic = nullptr;

u32 apic_read(u32 offset) { return g_lapic[offset / 4]; }

void apic_write(u32 offset, u32 value) { g_lapic[offset / 4] = value; }

bool cpuid_apic() {
    u32 eax = 0;
    u32 ebx = 0;
    u32 ecx = 0;
    u32 edx = 0;
    asm volatile("cpuid"
                 : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                 : "a"(1), "c"(0));
    return (edx & (1u << 9)) != 0; // EDX.APIC
}

apic::Info g_info;
bool g_detected = false;

void calibrate() {
    // Mask the timer interrupt and count down from 0xFFFFFFFF for 100 ms.
    apic_write(APIC_LVT_TIMER, 0x00010000);
    apic_write(APIC_TIMER_DIVIDE, 3); // divide by 16
    apic_write(APIC_TIMER_INITIAL, 0xFFFFFFFF);

    const u32 hz = timer::frequency();
    const u64 start = timer::ticks();
    const u64 target = start + (hz == 0 ? 1 : hz / 10);
    while (timer::ticks() < target) {
        asm volatile("hlt" : : : "memory");
    }

    const u32 remaining = apic_read(APIC_TIMER_CURRENT);
    apic_write(APIC_TIMER_INITIAL, 0);
    const u64 counts = 0xFFFFFFFFull - remaining;
    g_info.divider = 16;
    g_info.frequency = counts * 10; // 100 ms -> counts per second
}

} // namespace

namespace apic {

void detect() {
    if (g_detected) return;
    g_detected = true;
    if (!cpuid_apic()) return;

    u64 base_msr = rdmsr(MSR_APIC_BASE);
    const u64 base = base_msr & ~0xFFFull;
    if (base == 0) return;
    if ((base_msr & APIC_ENABLE_BIT) == 0) {
        base_msr |= APIC_ENABLE_BIT;
        wrmsr(MSR_APIC_BASE, base_msr);
    }

    paging::map_device(base, 0x1000);
    g_lapic = reinterpret_cast<volatile u32*>(base);

    // Enable the APIC through the spurious interrupt vector register.
    const u32 svr = apic_read(APIC_SVR);
    apic_write(APIC_SVR, (svr & ~0xFFu) | 0xFFu | (1u << 8));

    g_info.present = true;
    g_info.base = base;
    g_info.id = (apic_read(APIC_ID) >> 24) & 0xFFu;
    g_info.version = apic_read(APIC_VERSION);
    calibrate();
}

void init_ap() {
    if (!cpuid_apic()) return;
    u64 base_msr = rdmsr(MSR_APIC_BASE);
    if ((base_msr & APIC_ENABLE_BIT) == 0) {
        base_msr |= APIC_ENABLE_BIT;
        wrmsr(MSR_APIC_BASE, base_msr);
    }
    const u64 base = base_msr & ~0xFFFull;
    g_lapic = reinterpret_cast<volatile u32*>(base);

    // Enable the local APIC and configure (but mask) its timer.  The PIT is
    // still the system clock; the AP timer is ready for a future per-CPU
    // scheduler tick without perturbing the boot-time SMP self-test.
    const u32 svr = apic_read(APIC_SVR);
    apic_write(APIC_SVR, (svr & ~0xFFu) | 0xFFu | (1u << 8));
    apic_write(APIC_LVT_TIMER, 0x00010000);
    apic_write(APIC_TIMER_DIVIDE, 3); // divide by 16
    apic_write(APIC_TIMER_INITIAL, 0);
}

void start_scheduler_timer(u8 vector, u32 hz) {
    if (g_lapic == nullptr || vector < 16 || g_info.frequency == 0) return;
    if (hz == 0) hz = 100;
    u64 count = g_info.frequency / hz;
    if (count == 0) count = 1;
    if (count > 0xFFFFFFFFull) count = 0xFFFFFFFFull;

    apic_write(APIC_TIMER_DIVIDE, 3); // same divider used by calibrate()
    apic_write(APIC_LVT_TIMER, static_cast<u32>(vector) | APIC_TIMER_PERIODIC);
    apic_write(APIC_TIMER_INITIAL, static_cast<u32>(count));
}

const Info& info() {
    detect();
    return g_info;
}

bool present() { return info().present; }
u64 frequency() { return info().frequency; }
u8 local_id() { return info().id; }

u8 local_id_current() {
    if (g_lapic == nullptr) return 0xFF;
    return static_cast<u8>((apic_read(APIC_ID) >> 24) & 0xFFu);
}

void eoi() {
    if (g_lapic == nullptr) return;
    apic_write(APIC_EOI, 0);
}

u32 msi_address_low(u8 destination_apic_id) {
    // 0xFEE0_0000 base, destination APIC ID in bits 19:12, RH/DM = 0.
    return 0xFEE00000u | (static_cast<u32>(destination_apic_id & 0xFFu) << 12);
}

u32 msi_address_high() {
    return 0; // x86 LAPIC lives in low 4 GiB
}

u32 msi_data(u8 vector) {
    // Fixed delivery mode, edge trigger: all bits above the vector are zero.
    return static_cast<u32>(vector);
}

void send_self_ipi(u8 vector) {
    if (g_lapic == nullptr || vector < 16) return;
    apic_write(APIC_ICR_HIGH, 0);
    apic_write(APIC_ICR_LOW, static_cast<u32>(vector) | ICR_SELF_SHORTHAND);
}

void send_ipi(u32 destination_apic_id, u8 vector) {
    if (g_lapic == nullptr || vector < 16 || destination_apic_id > 0xFF) return;
    // Physical destination mode, fixed delivery, edge trigger: write the
    // destination first, then the vector to commit the interrupt.
    apic_write(APIC_ICR_HIGH, destination_apic_id << 24);
    apic_write(APIC_ICR_LOW, static_cast<u32>(vector));
}

void print() {
    const Info& i = info();
    if (!i.present) {
        log::printf("apic: Local APIC not available\n");
        return;
    }
    log::printf("APIC       : id=%u version=0x%02x base=0x%llx\n",
                static_cast<unsigned>(i.id),
                static_cast<unsigned>(i.version & 0xFFu),
                static_cast<unsigned long long>(i.base));
    log::printf("APIC timer : %llu Hz (divider /%u, calibrated vs PIT)\n",
                static_cast<unsigned long long>(i.frequency),
                static_cast<unsigned>(i.divider));
}

} // namespace apic