/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "boot/bootinfo.h"
#include "boot/btin.h"
#include "core/types.h"

// Symmetric multiprocessing brought up through WnkaUBTM's WnkaBTIN v4
// handoff.  APs are parked in 64-bit long mode by the bootloader and released
// by the kernel after the global page tables, GDT and IDT are ready.
namespace smp {

constexpr u8 IPI_VECTOR = 0x50;
// Reserved vector for the per-AP LAPIC scheduler tick.  The PIT stays the
// system clock and keeps driving the BSP scheduler; APs use their local timer.
constexpr u8 SCHED_TIMER_VECTOR = 0x51;

// Per-CPU state reached through %gs.  The first four fields are published to
// the parking APs by WnkaUBTM/WnkaBTIN v4; the rest are the kernel scheduler
// and Linux-ABI state that used to be global.  Offsets are also hardcoded in
// isr.S, user.S and switch.S, so keep this layout stable and update both sides
// together.
struct PerCpu {
    u64 self;                      //   0: virtual address of this structure
    u32 lapic_id;                  //   8
    u32 index;                     //  12
    u64 stack_top;                 //  16: bootloader temporary stack
    u64 current_task;              //  24: Task*, or 0 for the idle task
    u64 switch_pending;            //  32
    u64 switch_from;               //  40: CpuContext*
    u64 switch_to;                 //  48: CpuContext*
    u64 next_cr3;                  //  56
    u64 kernel_stack_top;          //  64: current TSS RSP0
    u64 user_saved_kernel_rsp;     //  72
    u64 user_exit_status;          //  80
    u64 user_exit_pending;         //  88
    u64 syscall_stack_top;         //  96
    u64 linux_user_rsp;            // 104
    u64 exec_pending;              // 112
    u64 exec_entry;                // 120
    u64 exec_stack;                // 128
    u64 fork_child_frame;          // 136
    u64 current_process;           // 144: user::Process*
    u64 active_fd_table;           // 152: syscall::FdTable*
    u64 running;                   // 160: user program active on this CPU
    u64 switch_prev;               // 168: Task* being switched away from
};
static_assert(sizeof(PerCpu) == 176);

inline PerCpu* current_cpu() {
    PerCpu* self = nullptr;
    asm volatile("movq %%gs:0, %0" : "=r"(self));
    return self;
}

inline u32 current_cpu_index() {
    PerCpu* cpu = current_cpu();
    return cpu != nullptr ? cpu->index : 0;
}

inline void set_gs_base(u64 value) {
    asm volatile("wrmsr"
                 :
                 : "c"(static_cast<u32>(0xC0000101u)),
                   "a"(static_cast<u32>(value)),
                   "d"(static_cast<u32>(value >> 32))
                 : "memory");
}

PerCpu& cpu_state(u32 index);
// Installs the boot processor's %gs base before the scheduler runs.  The AP
// path does the same in ap_main() after finding its WnkaCpuInfo slot.
void init_bsp_state();

// Validates WnkaBTIN v4, prepares per-AP GDT/TSS entries and stacks, then
// releases the APs.  When no valid BTIN is present the kernel keeps the
// existing single-core behaviour.  Must be called from the BSP after paging,
// GDT, IDT and the LAPIC are initialised.
void init(const wnk::BootInfo& bi);

// AP entry reached from the bootloader parking loop.  `info` is the physical
// address of the AP's WnkaCpuInfo (identity-mapped in the kernel PML4).  Never
// returns; after the startup test the AP joins the multiprocessor scheduler.
extern "C" WNK_NORETURN void ap_main(void* info);

// Called by the IPI vector 0x50 handler on each receiving CPU.
void on_ipi();

// Results of the bounded startup self-test, consumed by the BSP and exposed
// through /proc for regression checks.
u32 online_cpus();
u32 ready_count();
u64 shared_counter();
u32 ipi_count();
bool test_passed();
bool available();

} // namespace smp
