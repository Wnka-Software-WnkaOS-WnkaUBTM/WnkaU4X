/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "arch/arch.h"

namespace task {

using Pid = i32;

enum class TaskState {
    Unused,
    // Slot is owned by a task that is still being constructed (fork builds its
    // context after allocate()), so the scheduler must not select it yet.
    Reserved,
    Ready,
    Running,
    Zombie,
    Sleeping,
};

// Priority hierarchy: higher values run first.  Tasks at the same level are
// dispatched round robin; waiting tasks gain at most one level, so an Idle
// background flood can never outrank BusyBox (Normal) or the shell (High).
enum class Priority : u8 {
    Idle = 0,
    Low = 1,
    Normal = 2,
    High = 3,
    Realtime = 4,
};

constexpr u8 PRIORITY_MAX = static_cast<u8>(Priority::Realtime);

struct CpuContext {
    u64 rsp;
    u64 r15;
    u64 r14;
    u64 r13;
    u64 r12;
    u64 rbx;
    u64 rbp;
    // Per-task TLS base.  glibc keeps errno and the stack canary in FS-relative
    // memory, so switching address spaces without restoring MSR_FS_BASE would
    // silently mix two processes' TLS.
    u64 fs_base;
    // FXSAVE area (XMM registers + MXCSR).  Kept 16-byte aligned as required
    // by fxsave/fxrstor; switch.S addresses it at offset 64.
    alignas(16) u8 fx[512];
};

static_assert(__builtin_offsetof(CpuContext, fx) == 64);

constexpr usize KERNEL_STACK_SIZE = 32 * 1024;
constexpr usize SYSCALL_STACK_SIZE = 32 * 1024;

struct Task {
    Pid pid;
    TaskState state;
    CpuContext context;
    u8* kernel_stack;
    u64 kernel_rsp_top;
    int exit_code;
    bool is_user;
    u64 sleep_ticks;
    Priority priority;
    // Consecutive timer ticks spent Ready without running (one aging step).
    u32 wait_ticks;
    u32 effective_priority;
    // Address space root (physical address of PML4); 0 = kernel space only.
    // Prepared for per-process address space isolation.
    u64 cr3;
    // Cooperative cancellation flag set by task::kill().  Tasks should call
    // task::kill_pending() in their main loop; the shell checks it at every
    // prompt (it is never killable itself).
    bool kill_requested;
    // Argument passed to create(void (*)(void*), void*, Priority).
    void* entry_arg;
    // -1 = runnable anywhere (fallback only), >=0 = assigned to that CPU
    // index.  Ordinary tasks are assigned to the least-loaded CPU when they
    // are created and stay there, so the boot processor keeps the shell while
    // background work spreads across the APs.
    int cpu_affinity;
    // CPU that last dispatched this task (informational, shown by ps/tasks).
    // Unlike cpu_affinity it does not constrain where the task may run.
    int last_cpu;
    // Dispatch sequence number of the last time this task was selected.  Used
    // for least-recently-run round robin among equal priorities.
    u64 last_run;

    // --- Linux process state -------------------------------------------------
    task::Pid ppid;
    task::Pid vfork_child;   // parent is blocked until this task exits/execs
    void* user_process;      // opaque user::Process*, nullptr for kernel tasks
    void* fd_table;          // opaque syscall::FdTable*, nullptr = default
    u64 clear_child_tid;     // CLONE_CHILD_CLEARTID user pointer
    bool auto_reap;          // kernel jobs are reaped by the timer; user tasks aren't
    bool is_user_task;
    bool owns_process;       // false for CLONE_VM/vfork children (shared space)
    bool owns_fd_table;      // false for CLONE_FILES/vfork children

    // Set by SYS_WNKA_SHELL: this task runs the in-kernel WnShellUX session
    // with its input/output bound to the PTY inherited from wnka-term.
    bool shell_attached;
    int shell_in_fd;
    int shell_out_fd;
    // PTY whose slave is bound to this shell.  A Ctrl+C written to that PTY's
    // master must stop only the program this shell is currently running.
    void* shell_pty;
    bool shell_program_running;

    // Saved ring-3 state, copied to/from the legacy globals on each switch.
    // The 16 KiB stack is heap-allocated only for tasks that actually run
    // Linux programs; keeping it inline would make a 100k-slot task table
    // exceed the kernel's linked address space.
    u8* syscall_stack;
    u64 syscall_stack_top;
    u64 linux_user_rsp;
    u64 user_saved_kernel_rsp;
    u64 user_exit_status;
    u64 user_exit_pending;
    u64 fork_frame;      // copied LinuxFrame for a child's first resume
    u64 exec_entry;
    u64 exec_stack;
    u64 exec_pending;
};

static_assert(sizeof(Task) <= 1024,
              "Task must stay small enough for a 100k-entry task table");

void init();
Task* current();
Task* at(usize index);
usize count();
// Tasks that do not request a priority start at Idle: only the explicitly
// requested levels (interactive shell, BusyBox applets, realtime work) may
// preempt the system.  create() and allocate() place new work on the
// least-loaded online CPU so background jobs stay off the boot processor.
Task* create(void (*entry)());
Task* create(void (*entry)(), Priority priority);
// Variant that passes an opaque argument to the entry point.  Useful for
// background shell commands that need their own command string.
Task* create(void (*entry)(void*), void* arg, Priority priority);
// Reserves a slot/stack for a task whose entry frame is built by the caller
// (used by fork to resume inside the syscall epilogue).
Task* allocate(Priority priority);
// Publishes a fully constructed Reserved task to the run queue.  Called by
// fork after the child's resume frame and process state are complete.
void publish_ready(Task* task);
// Same as create(void*, void*, Priority) but pins the task to one CPU.  Used
// by the boot-time scheduler regression to prove every AP runs real work.
Task* create_on_cpu(void (*entry)(void*), void* arg, u32 cpu, Priority priority);
Task* find(Pid pid);
bool set_priority(Pid pid, Priority priority);
// Priority for a program path when the task does not choose one explicitly:
// BusyBox applets (including vi) run at Normal; every other program runs at
// Idle so background work cannot starve the interactive shell.
Priority program_priority(const char* path);
const char* priority_name(Priority priority);
bool parse_priority(const char* text, Priority& out);
// Direct child queries used by wait4(); they walk the used-slot bitmap
// instead of scanning all MAX_TASKS entries for every system call.
Task* find_zombie_child(Pid parent, Pid pid);
bool has_child(Pid parent);

struct ZombieClaim {
    Pid pid = 0;
    int exit_code = 0;
    bool owns_process = false;
    bool owns_fd_table = false;
    void* user_process = nullptr;
    void* fd_table = nullptr;
};
// Atomically finds a matching zombie child and detaches its owned resources so
// the caller can free them exactly once before reaping the task slot.
bool claim_zombie_child(Pid parent, Pid pid, ZombieClaim& out);

// Multiprocessor scheduler controls.
// AP entry after the SMP startup self-test.  Installs the per-CPU idle task,
// arms the local APIC scheduler tick and never returns.
WNK_NORETURN void secondary_idle();
// Enables multiprocessor scheduling after the AP startup checks have passed.
void enable_smp(u32 cpu_count);
// Keeps released APs parked when the startup checks fail; they are never
// silently downgraded to an untracked scheduler state.
void disable_smp();
// Boot-time regression: spawn one pinned task per online CPU and verify that
// each one executed on the processor it was assigned to.
void smp_selftest();
// CPU index of the currently running task's processor.
u32 cpu_id();

// Process control.
bool kill(Pid pid);            // cooperative kill request; pid 0 is protected
void kill_all();               // request kill on every task except pid 0
bool kill_pending();           // true if the current task was asked to stop
bool alive(Pid pid);           // true while the task is runnable/sleeping
bool reap(Pid pid);            // frees a zombie after wait4 consumed its status
bool wake(Pid pid);            // wakes a task blocked in wait4/vfork
void sleep_ticks(u32 ticks);   // kernel-level timed sleep (not the syscall)
bool other_ready();            // another task is Ready to run

void exit(int code);
void yield();
void schedule();

// Called from the PIT IRQ: selects the next task and requests a switch,
// which isr_common performs after the interrupt is fully handled.
void tick();

} // namespace task
