/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "smp/smp.h"

#include "arch/arch.h"
#include "arch/paging.h"
#include "console/serial.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/spinlock.h"
#include "core/string.h"
#include "drivers/apic.h"
#include "task/task.h"
#include "user/syscall.h"

extern "C" void ap_entry();
// Low trampoline that disables 5-level paging (if firmware enabled it) and
// loads the kernel CR3 before jumping to ap_entry.
extern "C" void ap_boot_stub();

namespace {

// Each AP increments the shared counter this many times under the spinlock.
// A lost update shows up as a short count, which the BSP verifies.
constexpr u32 TEST_ITERATIONS = 1000;
// Bounded barrier: 5 s at the 100 Hz PIT rate.  A hung AP must not stall boot.
constexpr u64 STARTUP_TIMEOUT_TICKS = 500;
constexpr u64 IPI_TIMEOUT_TICKS = 5;

constexpr usize AP_STACK_SIZE = 16384;

wnkabtin::BtInfo* g_btin = nullptr;
wnkabtin::CpuInfo* g_cpus = nullptr;
u32 g_cpu_count = 0;
u32 g_bsp_index = 0;

alignas(16) u8 g_ap_stacks[gdt::MAX_CPUS][AP_STACK_SIZE];
alignas(16) smp::PerCpu g_per_cpu[gdt::MAX_CPUS];

SpinLock g_counter_lock;

volatile u64 g_shared_counter = 0;
volatile u32 g_ap_ready = 0;
volatile u32 g_ipi_total = 0;
volatile bool g_test_passed = false;
volatile bool g_available = false;

u32 find_index(const wnkabtin::CpuInfo* info) {
    for (u32 i = 0; i < g_cpu_count; ++i) {
        if (&g_cpus[i] == info) return i;
    }
    return 0;
}

} // namespace

namespace smp {

PerCpu& cpu_state(u32 index) { return g_per_cpu[index]; }

void init_bsp_state() {
    PerCpu& cpu = g_per_cpu[0];
    cpu.self = reinterpret_cast<u64>(&cpu);
    cpu.index = 0;
    set_gs_base(cpu.self);
}

void on_ipi() {
    __atomic_add_fetch(&g_ipi_total, 1, __ATOMIC_SEQ_CST);
}

extern "C" WNK_NORETURN void ap_main(void* arg) {
    auto* info = static_cast<wnkabtin::CpuInfo*>(arg);
    const u32 index = find_index(info);

    smp::PerCpu* per_cpu = &g_per_cpu[index];
    per_cpu->self = reinterpret_cast<u64>(per_cpu);
    per_cpu->lapic_id = info->lapic_id;
    per_cpu->index = index;
    per_cpu->stack_top = info->kernel_stack_top;
    set_gs_base(reinterpret_cast<u64>(per_cpu));
    // Every processor needs its own console descriptor table before the
    // scheduler can hand it a task that opens files.
    syscall::init_tables();

    // The AP arrives here with the firmware's GDTR/IDTR.  Load the kernel's
    // tables and its own TSS; sharing the BSP TSS would #GP on the Busy bit.
    gdt::init_ap(index, info->kernel_stack_top);
    idt::reload();
    // IA32_EFER.SCE, STAR, LSTAR, SFMASK and the SSE state are per-processor.
    // Without this an AP can dispatch a task that returns with sysretq, which
    // raises #UD because syscall/sysret are still disabled on that core.
    syscall::init_gate();
    apic::init_ap();

    // The bootloader parks APs with interrupts disabled.  Enable them only
    // after this CPU has its own IDT, TSS and LAPIC so boot IPIs are deliverable.
    asm volatile("sti" : : : "memory");

    serial::printf("[smp] AP %u online: lapic_id=%u\n",
                   static_cast<unsigned>(index),
                   static_cast<unsigned>(apic::local_id_current()));

    for (u32 i = 0; i < TEST_ITERATIONS; ++i) {
        spinlock_lock(&g_counter_lock);
        g_shared_counter = g_shared_counter + 1;
        spinlock_unlock(&g_counter_lock);
    }

    __atomic_store_n(&info->ready, 1u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_ap_ready, 1u, __ATOMIC_SEQ_CST);

    // The startup checks are complete.  Hand this CPU to the scheduler; it
    // arms its local APIC tick and serves the global run queue from idle.
    task::secondary_idle();
}

void init(const wnk::BootInfo& bi) {
    // Older bootloaders and a disabled SMP configuration keep the original
    // single-core path; an explicitly invalid BTIN is reported, not ignored.
    if (bi.version < 6 || bi.btin_addr == 0 || bi.btin_size == 0) {
        log::printf("[smp] no WnkaBTIN v4 handoff; single-core mode\n");
        return;
    }

    auto* btin = reinterpret_cast<wnkabtin::BtInfo*>(bi.btin_addr);
    if (!wnkabtin::valid(btin)) {
        panicf("invalid WnkaBTIN v4 at 0x%llx\n",
               static_cast<unsigned long long>(bi.btin_addr));
    }
    if (btin->smp_enabled == 0 || btin->cpu_count <= 1) {
        log::printf("[smp] WnkaBTIN v4: single-core mode (cpus=%u)\n",
                    btin->cpu_count);
        return;
    }

    g_btin = btin;
    g_cpus = reinterpret_cast<wnkabtin::CpuInfo*>(btin->cpus_addr);
    g_cpu_count = btin->cpu_count;

    for (u32 i = 0; i < g_cpu_count; ++i) {
        if (g_cpus[i].is_bsp != 0) {
            g_bsp_index = i;
            break;
        }
    }

    log::printf("[smp] WnkaBTIN v4: %u cpus, bsp_lapic_id=%u\n",
                g_cpu_count, btin->bsp_lapic_id);

    const u64 kernel_cr3 = paging::kernel_root();
    const u64 entry = reinterpret_cast<u64>(&ap_boot_stub);

    for (u32 i = 0; i < g_cpu_count; ++i) {
        if (i == g_bsp_index) continue;
        const u64 stack_top =
            reinterpret_cast<u64>(&g_ap_stacks[i][AP_STACK_SIZE]);
        __atomic_store_n(&g_cpus[i].kernel_stack_top, stack_top,
                         __ATOMIC_RELEASE);
        __atomic_store_n(&g_cpus[i].kernel_context,
                         reinterpret_cast<u64>(&g_per_cpu[i]),
                         __ATOMIC_RELEASE);
        __atomic_store_n(&g_cpus[i].kernel_cr3, kernel_cr3, __ATOMIC_RELEASE);
    }

    // Release must be the last store: the AP polls goto_address and only then
    // reads the CR3 and context fields prepared above.
    for (u32 i = 0; i < g_cpu_count; ++i) {
        if (i == g_bsp_index) continue;
        __atomic_store_n(&g_cpus[i].goto_address, entry, __ATOMIC_RELEASE);
    }

    const u32 expected_aps = g_cpu_count - 1;
    const u64 start = timer::ticks();
    while (__atomic_load_n(&g_ap_ready, __ATOMIC_ACQUIRE) < expected_aps) {
        if (timer::ticks() - start >= STARTUP_TIMEOUT_TICKS) break;
        // IF is set on the BSP.  HLT lets parked APs run under single-threaded
        // TCG and is woken by the next PIT tick, so the wait stays bounded.
        asm volatile("hlt" : : : "memory");
    }

    const u32 ready = __atomic_load_n(&g_ap_ready, __ATOMIC_ACQUIRE);
    const u64 counter = __atomic_load_n(&g_shared_counter, __ATOMIC_ACQUIRE);
    const u64 expected_counter = static_cast<u64>(expected_aps) * TEST_ITERATIONS;
    g_available = (ready == expected_aps);
    const bool counter_ok = counter == expected_counter;

    log::printf("[smp] %u/%u APs ready, counter=%llu/%llu: %s\n",
                ready, expected_aps,
                static_cast<unsigned long long>(counter),
                static_cast<unsigned long long>(expected_counter),
                counter_ok ? "PASS" : "FAIL");

    // Exercise the reserved IPI vector on every AP.  The handler increments a
    // global counter atomically, so the BSP can verify delivery.  A lost IPI
    // fails the handoff exactly like a lost counter increment.
    bool ipi_ok = false;
    if (g_available) {
        for (u32 i = 0; i < g_cpu_count; ++i) {
            if (i == g_bsp_index) continue;
            apic::send_ipi(g_cpus[i].lapic_id, IPI_VECTOR);
        }
        const u64 ipi_start = timer::ticks();
        while (__atomic_load_n(&g_ipi_total, __ATOMIC_ACQUIRE) < expected_aps &&
               timer::ticks() - ipi_start < IPI_TIMEOUT_TICKS) {
            asm volatile("hlt" : : : "memory");
        }
        ipi_ok = __atomic_load_n(&g_ipi_total, __ATOMIC_ACQUIRE) >= expected_aps;
        log::printf("[smp] IPI deliveries: %u/%u: %s\n",
                    __atomic_load_n(&g_ipi_total, __ATOMIC_ACQUIRE),
                    expected_aps, ipi_ok ? "PASS" : "FAIL");
    }

    g_test_passed = g_available && counter_ok && ipi_ok;
    if (g_test_passed) {
        serial::puts("SMP-OK\n");
        // Only release APs into the scheduler after every startup check has
        // passed.  Otherwise they stay parked and the kernel remains
        // single-core, exactly as with an -smp 1 handoff.
        task::enable_smp(g_cpu_count);
    } else {
        serial::puts("SMP-FAIL\n");
        // The APs were already released from the bootloader parking loop, so
        // tell them to stay parked instead of spinning for a handoff that will
        // never be published.
        task::disable_smp();
    }
}

u32 online_cpus() { return g_available ? g_cpu_count : 1; }
u32 ready_count() { return __atomic_load_n(&g_ap_ready, __ATOMIC_ACQUIRE); }
u64 shared_counter() { return __atomic_load_n(&g_shared_counter, __ATOMIC_ACQUIRE); }
u32 ipi_count() { return __atomic_load_n(&g_ipi_total, __ATOMIC_ACQUIRE); }
bool test_passed() { return g_test_passed; }
bool available() { return g_available; }

} // namespace smp
