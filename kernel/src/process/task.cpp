/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "task/task.h"
#include "arch/arch.h"
#include "arch/paging.h"
#include "console/serial.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/spinlock.h"
#include "core/string.h"
#include "drivers/apic.h"
#include "mm/mm.h"
#include "smp/smp.h"
#include "user/user.h"

extern "C" void task_switch_context(task::CpuContext* old_ctx, task::CpuContext* new_ctx);
extern "C" void task_kickoff(void);
extern "C" u8 __stack_bottom[];
extern "C" u8 __stack_top[];

namespace {

constexpr usize MAX_TASKS = 100000;

// Aging: every AGING_INTERVAL ticks a waiting task gains one effective
// priority level, up to AGING_CAP levels.  The ceiling is deliberately one
// level: a waiting Normal task can tie the High shell and still run, while an
// Idle flood can rise only to Low and never outranks BusyBox or the shell.
constexpr u32 AGING_INTERVAL = 50;
constexpr u32 AGING_CAP = 1;

// Fresh tasks start with a default FXSAVE image: x87 control word 0x037F and
// MXCSR 0x1F80 (all SSE exceptions masked, round to nearest).
void init_fx(task::CpuContext& context) {
    memset(context.fx, 0, sizeof(context.fx));
    *reinterpret_cast<u16*>(context.fx + 0) = 0x037F;
    *reinterpret_cast<u32*>(context.fx + 24) = 0x1F80;
    context.fs_base = 0;
}

void init_process_fields(task::Task& t) {
    t.ppid = 0;
    t.vfork_child = 0;
    t.user_process = nullptr;
    t.fd_table = nullptr;
    t.clear_child_tid = 0;
    t.auto_reap = true;
    t.is_user_task = false;
    t.owns_process = true;
    t.owns_fd_table = true;
    t.shell_attached = false;
    t.shell_in_fd = -1;
    t.shell_out_fd = -1;
    t.shell_pty = nullptr;
    t.shell_program_running = false;
    t.cpu_affinity = -1;
    t.last_cpu = -1;
    t.last_run = 0;
    t.syscall_stack = nullptr;
    t.syscall_stack_top = 0;
    t.linux_user_rsp = 0;
    t.user_saved_kernel_rsp = 0;
    t.user_exit_status = 0;
    t.user_exit_pending = 0;
    t.fork_frame = 0;
    t.exec_entry = 0;
    t.exec_stack = 0;
    t.exec_pending = 0;
}

task::Task g_tasks[MAX_TASKS];
// Task 0 starts on the bootloader stack, but ring-3 entries need a TSS RSP0
// that belongs to it.  A static stack is available before heap::init().
alignas(16) u8 g_task0_stack[task::KERNEL_STACK_SIZE];

// Every processor owns an idle task outside the regular task array.  It is
// never returned by find()/ps and never migrates, so current() is always valid
// on an AP even before its first real task is dispatched.
constexpr usize IDLE_COUNT = static_cast<usize>(gdt::MAX_CPUS);
task::Task g_idle_tasks[IDLE_COUNT];
alignas(16) u8 g_idle_stacks[IDLE_COUNT][task::KERNEL_STACK_SIZE];
task::Task* g_current_task[IDLE_COUNT];

SpinLock g_task_lock;
volatile u64 g_sched_enabled = 0;
volatile u64 g_sched_aborted = 0;
volatile u32 g_online_cpus = 1;
bool g_initialized = false;
volatile bool g_allow_boot_stack_preempt = false;

// Bitmap of used task slots: bit i set means g_tasks[i] is allocated.
// Walking only used slots keeps scheduler/tick O(used) instead of O(100k).
constexpr usize TASK_WORDS = (MAX_TASKS + 63) / 64;
u64 g_task_used[TASK_WORDS];
usize g_used_count = 0;

// Approximate number of tasks assigned to each CPU.  New work is placed on the
// least-loaded online processor and stays pinned there; this keeps the boot
// processor from inheriting every background job without ever resuming a task
// on a different CPU mid-flight.  The shell task itself is counted on CPU 0 and
// the BSP carries a large extra bias, so ordinary floods (including 100-200
// jobs) land on the APs and the interactive shell keeps a private core.  Only
// once every AP is this far ahead does the balance start using CPU 0 again.
u32 g_cpu_load[IDLE_COUNT];
constexpr u32 BSP_LOAD_BIAS = 50;

u8 effective_priority(const task::Task& t) {
    const u32 base = static_cast<u32>(t.priority);
    u32 value = base + t.wait_ticks / AGING_INTERVAL;
    if (value > base + AGING_CAP) value = base + AGING_CAP;
    if (value > task::PRIORITY_MAX) value = task::PRIORITY_MAX;
    return static_cast<u8>(value);
}

void refresh_effective(task::Task& t) {
    t.effective_priority = effective_priority(t);
}

bool eligible(const task::Task& t, u32 cpu) {
    return t.cpu_affinity < 0 || static_cast<u32>(t.cpu_affinity) == cpu;
}

// Returns the online CPU with the fewest assigned tasks.  The caller assigns
// the new task to this CPU and pins it there, so load is naturally spread over
// the APs while the interactive shell keeps the boot processor.
u32 least_loaded_cpu() {
    const u32 online = __atomic_load_n(&g_online_cpus, __ATOMIC_ACQUIRE);
    if (online <= 1) return 0;
    const u32 limit = online < IDLE_COUNT ? online : IDLE_COUNT;
    u32 best = 0;
    u32 best_cost = __atomic_load_n(&g_cpu_load[0], __ATOMIC_RELAXED) +
                    BSP_LOAD_BIAS;
    for (u32 cpu = 1; cpu < limit; ++cpu) {
        const u32 cost = __atomic_load_n(&g_cpu_load[cpu], __ATOMIC_RELAXED);
        if (cost < best_cost) {
            best = cpu;
            best_cost = cost;
        }
    }
    return best;
}

// Adjusts the per-CPU assigned-task counters.  Called for every task that is
// published or released, under g_task_lock on the create path; the release
// path may run from a different CPU, so the counters are updated atomically.
void account_task(task::Task& t, bool add) {
    const int cpu = t.cpu_affinity;
    if (cpu < 0 || cpu >= static_cast<int>(IDLE_COUNT)) return;
    if (add) {
        __atomic_fetch_add(&g_cpu_load[cpu], 1u, __ATOMIC_RELAXED);
        return;
    }
    u32 current = __atomic_load_n(&g_cpu_load[cpu], __ATOMIC_RELAXED);
    while (current > 0) {
        if (__atomic_compare_exchange_n(&g_cpu_load[cpu], &current,
                                        current - 1u, false,
                                        __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
            break;
        }
    }
}

bool is_current_anywhere(const task::Task* t) {
    const u64 address = reinterpret_cast<u64>(t);
    for (usize i = 0; i < IDLE_COUNT; ++i) {
        if (g_current_task[i] == t) return true;
        // stage_switch() publishes the incoming task as current before the
        // actual stack switch, so the outgoing task is only reachable through
        // switch_prev during that window.  Its stack is still executing the
        // switch and must not be freed by another CPU's reaper.
        if (smp::cpu_state(static_cast<u32>(i)).switch_prev == address) {
            return true;
        }
    }
    return false;
}

task::Task* current_task_local() {
    const u32 cpu = smp::current_cpu_index();
    return cpu < IDLE_COUNT ? g_current_task[cpu] : nullptr;
}

// Allocates the ring-3 syscall stack lazily.  The top 128 bytes stay reserved
// for the fork-exit unwind frame; syscall frames are pushed below them.
bool prepare_syscall_stack(task::Task& t) {
    t.syscall_stack = static_cast<u8*>(
        heap::kzalloc(task::SYSCALL_STACK_SIZE));
    if (t.syscall_stack == nullptr) return false;
    t.syscall_stack_top = reinterpret_cast<u64>(
        t.syscall_stack + task::SYSCALL_STACK_SIZE - 128);
    return true;
}

void release_task_stacks(task::Task& t) {
    delete[] t.kernel_stack;
    t.kernel_stack = nullptr;
    t.kernel_rsp_top = 0;
    heap::kfree(t.syscall_stack);
    t.syscall_stack = nullptr;
    t.syscall_stack_top = 0;
}

// Monotonic dispatch clock.  Equal-priority fairness uses the task that ran
// least recently instead of an index cursor: a high-priority kernel job (for
// example the KmodD daemon waking every few ticks) must not reset the rotation
// and pin the same low-index tasks forever.
u64 g_dispatch_seq = 0;

// Selects the next task for one CPU: highest effective priority wins, least
// recently dispatched among equals.  When `keep_higher` is set (timer
// preemption) the current task keeps the CPU if it is strictly higher priority
// than every ready task.  Called with g_task_lock held.
task::Task* pick_next(u32 cpu, task::Task* current, bool keep_higher) {
    bool found = false;
    bool have_candidate = false;
    u8 best = 0;
    u64 best_last_run = 0;
    usize candidate = MAX_TASKS;

    ++g_dispatch_seq;
    const u64 now = g_dispatch_seq;

    // One pass over the used-slot bitmap selects the best priority and its
    // least-recently-run candidate at the same time.  A higher priority found
    // later invalidates the candidate collected for the previous level, so a
    // high priority task in a later bitmap word still wins.  This keeps every
    // timer tick proportional to the number of live tasks, not to MAX_TASKS.
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            if (i >= MAX_TASKS) break;
            if (g_tasks[i].state != task::TaskState::Ready ||
                !eligible(g_tasks[i], cpu)) {
                continue;
            }
            const u8 p = effective_priority(g_tasks[i]);
            if (!found || p > best) {
                best = p;
                found = true;
                have_candidate = false;
                candidate = MAX_TASKS;
            }
            if (p != best) continue;
            const u64 last = g_tasks[i].last_run;
            if (!have_candidate || last < best_last_run ||
                (last == best_last_run && i < candidate)) {
                candidate = i;
                best_last_run = last;
                have_candidate = true;
            }
        }
    }
    if (!found || !have_candidate) return nullptr;

    if (keep_higher && current != nullptr && current->state == task::TaskState::Running &&
        eligible(*current, cpu) && effective_priority(*current) > best) {
        return nullptr;
    }

    g_tasks[candidate].last_run = now;
    return &g_tasks[candidate];
}

// Marks a slot as used (or unused) in the bitmap.
void set_used(usize index, bool used) {
    const usize word = index / 64;
    const usize bit = index % 64;
    const u64 mask = static_cast<u64>(1) << bit;
    if (used) {
        if ((g_task_used[word] & mask) == 0) {
            g_task_used[word] |= mask;
            ++g_used_count;
        }
    } else {
        if ((g_task_used[word] & mask) != 0) {
            g_task_used[word] &= ~mask;
            --g_used_count;
        }
    }
}

// Finds the lowest free slot by scanning the used-slot bitmap one machine word
// at a time.  The old linear walk over MAX_TASKS made every fork() touch all
// 100000 entries; with hundreds of tasks that dominated syscall latency.
usize find_free_slot() {
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 free_bits = ~g_task_used[w];
        if (w == 0) free_bits &= ~static_cast<u64>(1); // slot 0 is the shell
        if (w == TASK_WORDS - 1 && (MAX_TASKS % 64) != 0) {
            free_bits &= (static_cast<u64>(1) << (MAX_TASKS % 64)) - 1;
        }
        if (free_bits != 0) {
            return w * 64 + static_cast<usize>(__builtin_ctzll(free_bits));
        }
    }
    return MAX_TASKS;
}

// The idle loop runs on APs whenever no task is ready for their CPU.  A local
// APIC tick wakes the hlt and gives the scheduler another chance.
void idle_entry(void*) {
    for (;;) {
        task::schedule();
        asm volatile("hlt" : : : "memory");
    }
}

void init_idle_task(task::Task& t, u32 cpu, u8* stack) {
    memset(&t, 0, sizeof(t));
    init_process_fields(t);
    init_fx(t.context);
    t.pid = -static_cast<task::Pid>(cpu) - 1;
    t.state = task::TaskState::Running;
    t.kernel_stack = stack;
    t.kernel_rsp_top = reinterpret_cast<u64>(stack + task::KERNEL_STACK_SIZE);
    t.priority = task::Priority::Idle;
    t.effective_priority = 0;
    t.cr3 = paging::kernel_root();
    t.cpu_affinity = static_cast<int>(cpu);
    t.last_cpu = static_cast<int>(cpu);
    t.syscall_stack_top = 0;

    // Prime the same frame task_kickoff consumes for a freshly created task,
    // so switching back to idle after preemption resumes this loop.
    u64* rsp = reinterpret_cast<u64*>(t.kernel_rsp_top);
    *(--rsp) = static_cast<u64>(cpu);
    *(--rsp) = reinterpret_cast<u64>(&idle_entry);
    *(--rsp) = reinterpret_cast<u64>(task_kickoff);
    t.context.rsp = reinterpret_cast<u64>(rsp);
}

// Switches the per-CPU Linux ABI state as part of a task switch.  Tasks are
// pinned to one CPU, but several of them share that CPU, so each task's
// address space, TLS base, syscall frame and descriptor table must be swapped
// in on every dispatch.
void prepare_switch(task::Task* from, task::Task* to) {
    if (from != nullptr) user::save_task_state(from);
    if (to != nullptr) user::load_task_state(to);
    smp::current_cpu()->next_cr3 = to->cr3 != 0 ? to->cr3 : paging::kernel_root();
}

// Commits a selected task as current and stages the switch.  Must be called
// with g_task_lock held and local interrupts disabled.  For an IRQ tick the
// real switch is performed by isr_common after the handler returns; otherwise
// the caller performs it once the lock has been released.  Returns true only
// if a different task was actually staged.
bool stage_switch(task::Task* next, bool from_irq) {
    const u32 cpu = smp::current_cpu_index();
    smp::PerCpu* state = smp::current_cpu();
    task::Task* prev = g_current_task[cpu];
    // Selecting the task that is already running is not a switch.  Report it
    // to the caller so it does not perform task_switch_context() with the
    // stale switch_from/switch_to pair left by an earlier dispatch: restoring
    // a previous resume point on top of the current stack corrupts the return
    // path (this is how an idle/wait wake race turned into an iretq to a bogus
    // kernel address).
    if (prev == next) return false;

    const bool prev_idle = prev == &g_idle_tasks[cpu];
    // Do NOT publish the outgoing task as Ready here.  Its callee-saved
    // context (notably the resume stack pointer) is not saved until
    // task_switch_context runs, and on SMP another CPU could otherwise pick it
    // up and resume a stale or half-written frame.  task_publish_switch_prev()
    // marks it runnable from inside the switch, after the save has completed.
    (void)prev_idle;
    next->state = task::TaskState::Running;
    next->wait_ticks = 0;
    next->last_cpu = static_cast<int>(cpu);
    refresh_effective(*next);
    prepare_switch(prev, next);
    // A task returning to ring 3 needs its syscall/interrupt stack installed
    // as TSS.RSP0.  Kernel tasks keep using their regular kernel stack.
    const u64 kernel_top =
        (next->is_user_task && state->syscall_stack_top != 0)
            ? state->syscall_stack_top
            : next->kernel_rsp_top;
    if (kernel_top != 0) gdt::set_kernel_stack(kernel_top);

    state->current_task = reinterpret_cast<u64>(next);
    state->switch_from = reinterpret_cast<u64>(
        prev != nullptr ? &prev->context : &g_idle_tasks[cpu].context);
    state->switch_to = reinterpret_cast<u64>(&next->context);
    state->switch_prev = reinterpret_cast<u64>(prev);
    g_current_task[cpu] = next;

    if (from_irq) state->switch_pending = 1;
    return true;
}

// Boot-time scheduler regression state: one pinned task per online CPU.
struct SchedProbe {
    volatile u64 used_cpu;
    volatile u64 done;
};
SchedProbe g_sched_probe[IDLE_COUNT];

void sched_probe_entry(void* arg) {
    const u32 expected = static_cast<u32>(reinterpret_cast<u64>(arg));
    SchedProbe& probe = g_sched_probe[expected];
    __atomic_store_n(&probe.used_cpu, static_cast<u64>(task::cpu_id()), __ATOMIC_RELEASE);

    // Real CPU work for a few scheduler ticks.  yield() lets other pinned
    // tasks on the same processor share the CPU without ending the probe.
    const u64 start = timer::ticks();
    u64 spins = 0;
    while (timer::ticks() - start < 3) {
        ++spins;
        if ((spins & 0x3FFFu) == 0) task::yield();
    }
    __atomic_store_n(&probe.done, 1ull, __ATOMIC_RELEASE);
}

} // namespace

extern "C" {

// Called from task_switch_context immediately after the outgoing task's
// callee-saved context has been written to its Task, and before the incoming
// task starts executing.  Publishing at this exact point closes the SMP race
// where another CPU could resume a task whose saved frame was still being
// built.  The call itself runs on the incoming task's stack, so the outgoing
// stack is not touched after its context is saved.
void task_publish_switch_prev(void) {
    smp::PerCpu* state = smp::current_cpu();
    task::Task* prev = reinterpret_cast<task::Task*>(state->switch_prev);
    if (prev == nullptr) return;

    // Per-CPU idle tasks are not run-queue entries; they resume implicitly
    // when their processor has nothing else to run.
    for (usize i = 0; i < IDLE_COUNT; ++i) {
        if (prev == &g_idle_tasks[i]) {
            state->switch_prev = 0;
            return;
        }
    }

    spinlock_lock(&g_task_lock);
    // Clear the in-flight marker only after the switch has completed and while
    // holding the scheduler lock, so the reaper's is_current_anywhere() check
    // cannot observe the gap between clearing it and publishing the state.
    state->switch_prev = 0;
    // Sleepers, zombies and already-ready tasks keep their chosen state.  Only
    // a task that was running and was preempted becomes runnable again.
    if (prev->state == task::TaskState::Running) {
        prev->wait_ticks = 0;
        prev->state = task::TaskState::Ready;
    }
    spinlock_unlock(&g_task_lock);
}

// Called by task_kickoff when a task's entry function returns.
void task_exit_stub(void) {
    task::exit(0);
    // exit() either switches to the per-CPU idle task or resumes a different
    // task at its own schedule() call site.  Falling through here would mean a
    // dead task's stack kept executing; park it instead of running garbage.
    asm volatile("cli" : : : "memory");
    for (;;) asm volatile("hlt" : : : "memory");
}

} // extern "C"

namespace task {

void init() {
    smp::init_bsp_state();

    for (usize i = 0; i < MAX_TASKS; ++i) {
        g_tasks[i].pid = static_cast<Pid>(i);
        g_tasks[i].state = TaskState::Unused;
        g_tasks[i].kernel_stack = nullptr;
        g_tasks[i].kernel_rsp_top = 0;
        g_tasks[i].exit_code = 0;
        g_tasks[i].is_user = false;
        g_tasks[i].sleep_ticks = 0;
        g_tasks[i].priority = Priority::Normal;
        g_tasks[i].wait_ticks = 0;
        g_tasks[i].effective_priority = static_cast<u32>(Priority::Normal);
        g_tasks[i].cr3 = 0;
        g_tasks[i].kill_requested = false;
        g_tasks[i].entry_arg = nullptr;
        init_process_fields(g_tasks[i]);
        init_fx(g_tasks[i].context);
    }

    for (usize cpu = 0; cpu < IDLE_COUNT; ++cpu) g_cpu_load[cpu] = 0;

    // Task 0 is the primary kernel task (Boot/Shell) and stays on the BSP.
    g_tasks[0].pid = 0;
    g_tasks[0].state = TaskState::Running;
    g_tasks[0].is_user = false;
    g_tasks[0].priority = task::Priority::High;
    g_tasks[0].effective_priority = static_cast<u32>(task::Priority::High);
    g_tasks[0].cr3 = paging::kernel_root();
    g_tasks[0].kernel_stack = g_task0_stack;
    g_tasks[0].kernel_rsp_top = reinterpret_cast<u64>(
        g_task0_stack + task::KERNEL_STACK_SIZE);
    g_tasks[0].cpu_affinity = 0;
    g_tasks[0].last_cpu = 0;
    set_used(0, true);
    // Count the shell as load on the boot processor so new background work
    // prefers an AP instead of piling onto the interactive core.
    g_cpu_load[0] = 1;

    for (usize cpu = 0; cpu < IDLE_COUNT; ++cpu) {
        init_idle_task(g_idle_tasks[cpu], static_cast<u32>(cpu),
                       g_idle_stacks[cpu]);
        g_current_task[cpu] = &g_idle_tasks[cpu];
    }
    g_current_task[0] = &g_tasks[0];
    smp::current_cpu()->current_task = reinterpret_cast<u64>(&g_tasks[0]);
    gdt::set_kernel_stack(g_tasks[0].kernel_rsp_top);

    g_initialized = true;
}

Task* current() { return current_task_local(); }

u32 cpu_id() { return smp::current_cpu_index(); }

Task* create(void (*entry)()) {
    return create(entry, Priority::Idle);
}

Task* create(void (*entry)(), Priority priority) {
    spinlock_lock(&g_task_lock);
    const usize i = find_free_slot();
    if (i >= MAX_TASKS) {
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }

    Task* t = &g_tasks[i];
    // Reserve the slot in the bitmap before touching it: another CPU may be
    // creating a task at the same time and must not pick the same index.
    set_used(i, true);
    t->pid = static_cast<Pid>(i);
    t->state = TaskState::Reserved;
    t->exit_code = 0;
    t->is_user = false;
    t->sleep_ticks = 0;
    t->priority = priority;
    t->wait_ticks = 0;
    t->effective_priority = static_cast<u32>(priority);
    t->cr3 = 0;
    t->kill_requested = false;
    t->entry_arg = nullptr;
    init_process_fields(*t);
    // Place the task on the least-loaded online CPU and pin it there.  This
    // spreads background work off the boot processor while avoiding cross-CPU
    // resumption of a half-saved context; create_on_cpu() is the explicit
    // hard-pinned variant.
    t->cpu_affinity = static_cast<int>(least_loaded_cpu());
    t->last_cpu = t->cpu_affinity;

    if (!prepare_syscall_stack(*t)) {
        t->state = TaskState::Unused;
        set_used(i, false);
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }
    t->kernel_stack = new u8[KERNEL_STACK_SIZE];
    if (t->kernel_stack == nullptr) {
        release_task_stacks(*t);
        t->state = TaskState::Unused;
        set_used(i, false);
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }
    t->kernel_rsp_top = reinterpret_cast<u64>(
        t->kernel_stack + KERNEL_STACK_SIZE);

    // Initial frame consumed by `ret` in task_switch_context:
    //   rsp -> task_kickoff (return address)
    //   rsp+8 -> entry (popped into %rdi by task_kickoff)
    u64* rsp = reinterpret_cast<u64*>(t->kernel_rsp_top);
    *(--rsp) = 0; // arg slot (unused by void(*)() entries)
    *(--rsp) = reinterpret_cast<u64>(entry);
    *(--rsp) = reinterpret_cast<u64>(task_kickoff);

    t->context.rsp = reinterpret_cast<u64>(rsp);
    t->context.rbp = 0;
    t->context.rbx = 0;
    t->context.r12 = 0;
    t->context.r13 = 0;
    t->context.r14 = 0;
    t->context.r15 = 0;
    init_fx(t->context);

    t->state = TaskState::Ready;
    account_task(*t, true);
    spinlock_unlock(&g_task_lock);
    return t;
}

Task* create(void (*entry)(void*), void* arg, Priority priority) {
    // Shell-launched background work is migratable: an AP can run it without
    // blocking the boot processor's interactive shell.
    return create_on_cpu(entry, arg, 0xFFFFFFFFu, priority);
}

Task* create_on_cpu(void (*entry)(void*), void* arg, u32 cpu, Priority priority) {
    // Stack layout consumed by task_kickoff:
    //   (%rsp)   -> task_kickoff (return address)
    //   +8       -> entry
    //   +16      -> arg
    spinlock_lock(&g_task_lock);
    const usize i = find_free_slot();
    if (i >= MAX_TASKS) {
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }

    Task* t = &g_tasks[i];
    set_used(i, true);
    t->pid = static_cast<Pid>(i);
    t->state = TaskState::Reserved;
    t->exit_code = 0;
    t->is_user = false;
    t->sleep_ticks = 0;
    t->priority = priority;
    t->wait_ticks = 0;
    t->effective_priority = static_cast<u32>(priority);
    t->cr3 = 0;
    t->kill_requested = false;
    t->entry_arg = arg;
    init_process_fields(*t);
    t->cpu_affinity = cpu == 0xFFFFFFFFu
                          ? static_cast<int>(least_loaded_cpu())
                          : static_cast<int>(cpu);
    t->last_cpu = t->cpu_affinity;

    if (!prepare_syscall_stack(*t)) {
        t->state = TaskState::Unused;
        set_used(i, false);
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }
    t->kernel_stack = new u8[KERNEL_STACK_SIZE];
    if (t->kernel_stack == nullptr) {
        release_task_stacks(*t);
        t->state = TaskState::Unused;
        set_used(i, false);
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }
    t->kernel_rsp_top = reinterpret_cast<u64>(
        t->kernel_stack + KERNEL_STACK_SIZE);

    u64* rsp = reinterpret_cast<u64*>(t->kernel_rsp_top);
    *(--rsp) = reinterpret_cast<u64>(arg);
    *(--rsp) = reinterpret_cast<u64>(entry);
    *(--rsp) = reinterpret_cast<u64>(task_kickoff);

    t->context.rsp = reinterpret_cast<u64>(rsp);
    t->context.rbp = 0;
    t->context.rbx = 0;
    t->context.r12 = 0;
    t->context.r13 = 0;
    t->context.r14 = 0;
    t->context.r15 = 0;
    init_fx(t->context);

    t->state = TaskState::Ready;
    account_task(*t, true);
    spinlock_unlock(&g_task_lock);
    return t;
}

// Reserves a task slot and kernel stack but leaves the context unprimed.  The
// fork path builds a syscall epilogue frame on that stack so the child resumes
// inside syscall_entry with rax = 0, exactly like a real fork return.
Task* allocate(Priority priority) {
    spinlock_lock(&g_task_lock);
    const usize i = find_free_slot();
    if (i >= MAX_TASKS) {
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }

    Task* t = &g_tasks[i];
    set_used(i, true);
    t->pid = static_cast<Pid>(i);
    // The caller fills in the context after this returns; publishing the
    // task as Ready here would let a timer or another CPU run it with an
    // unprimed stack, returning into whatever follows the stack block.
    t->state = TaskState::Reserved;
    t->exit_code = 0;
    t->is_user = false;
    t->sleep_ticks = 0;
    t->priority = priority;
    t->wait_ticks = 0;
    t->effective_priority = static_cast<u32>(priority);
    t->cr3 = 0;
    t->kill_requested = false;
    t->entry_arg = nullptr;
    init_process_fields(*t);
    // Fork children start on the least-loaded CPU and stay pinned there, so a
    // busy pipeline spreads over the APs without the parent losing its core.
    t->cpu_affinity = static_cast<int>(least_loaded_cpu());
    t->last_cpu = t->cpu_affinity;
    if (!prepare_syscall_stack(*t)) {
        t->state = TaskState::Unused;
        set_used(i, false);
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }
    t->kernel_stack = new u8[KERNEL_STACK_SIZE];
    if (t->kernel_stack == nullptr) {
        release_task_stacks(*t);
        t->state = TaskState::Unused;
        set_used(i, false);
        spinlock_unlock(&g_task_lock);
        return nullptr;
    }
    t->kernel_rsp_top = reinterpret_cast<u64>(
        t->kernel_stack + KERNEL_STACK_SIZE);
    t->context.rsp = t->kernel_rsp_top;
    t->context.rbp = 0;
    t->context.rbx = 0;
    t->context.r12 = 0;
    t->context.r13 = 0;
    t->context.r14 = 0;
    t->context.r15 = 0;
    init_fx(t->context);

    account_task(*t, true);
    spinlock_unlock(&g_task_lock);
    return t;
}

// Releases a zombie only after its parent consumed the wait status.  A task
// that is still current on some CPU, or whose context switch has not finished,
// owns the stack it is parked on, so it is never reaped underneath that CPU.
bool reap(Pid pid) {
    spinlock_lock(&g_task_lock);
    Task* t = find(pid);
    if (t == nullptr || t->state != TaskState::Zombie || t->pid == 0 ||
        is_current_anywhere(t)) {
        spinlock_unlock(&g_task_lock);
        return false;
    }
    release_task_stacks(*t);
    account_task(*t, false);
    set_used(static_cast<usize>(t->pid), false);
    t->state = TaskState::Unused;
    spinlock_unlock(&g_task_lock);
    return true;
}

// Wakes a task blocked in wait4/vfork without changing a running task.
bool wake(Pid pid) {
    spinlock_lock(&g_task_lock);
    Task* t = find(pid);
    const bool ok = t != nullptr && t->state == TaskState::Sleeping;
    if (ok) {
        t->state = TaskState::Ready;
        t->sleep_ticks = 0;
    }
    spinlock_unlock(&g_task_lock);
    return ok;
}

bool kill(Pid pid) {
    if (pid == 0) return false; // the shell/boot task cannot be killed
    spinlock_lock(&g_task_lock);
    Task* t = find(pid);
    const bool ok = t != nullptr;
    if (ok) {
        t->kill_requested = true;
        if (t->state == TaskState::Sleeping) {
            t->state = TaskState::Ready;
            t->sleep_ticks = 0;
        }
    }
    spinlock_unlock(&g_task_lock);
    return ok;
}

void kill_all() {
    spinlock_lock(&g_task_lock);
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            if (i == 0) continue; // the shell/boot task cannot be killed
            if (g_tasks[i].state != TaskState::Unused) {
                g_tasks[i].kill_requested = true;
                if (g_tasks[i].state == TaskState::Sleeping) {
                    g_tasks[i].state = TaskState::Ready;
                    g_tasks[i].sleep_ticks = 0;
                }
            }
        }
    }
    spinlock_unlock(&g_task_lock);
}

bool kill_pending() {
    Task* cur = current();
    if (cur == nullptr || !cur->kill_requested) return false;
    cur->kill_requested = false;
    return true;
}

bool alive(Pid pid) {
    Task* t = find(pid);
    if (t == nullptr) return false;
    return t->state == TaskState::Ready || t->state == TaskState::Running ||
           t->state == TaskState::Sleeping;
}

bool other_ready() {
    const u32 cpu = smp::current_cpu_index();
    Task* cur = current_task_local();
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            if (cur != nullptr && &g_tasks[i] == cur) continue;
            if (g_tasks[i].state == TaskState::Ready && eligible(g_tasks[i], cpu))
                return true;
        }
    }
    return false;
}

void sleep_ticks(u32 ticks) {
    Task* cur = current();
    if (cur == nullptr || ticks == 0) return;
    if (!other_ready()) {
        asm volatile("hlt" : : : "memory");
        return;
    }
    cur->sleep_ticks = ticks;
    cur->state = TaskState::Sleeping;
    schedule();
    // If no switch happened, restore our state so we can keep running.
    if (cur->state == TaskState::Sleeping) cur->state = TaskState::Running;
}

void exit(int code) {
    Task* cur = current();
    cur->exit_code = code;
    cur->state = TaskState::Zombie;

    // glibc's fork() asks for CLONE_CHILD_CLEARTID.  Clear it in the dying
    // process's own page tables before the address space is reaped.
    user::clear_child_tid(cur);

    // A vfork parent is suspended until the child either exits or execs.
    if (cur->ppid > 0) wake(cur->ppid);
    else wake(0);

    schedule();
    asm volatile("cli" : : : "memory");
    if (current_task_local() != cur || cur->state != TaskState::Zombie) {
        asm volatile("sti" : : : "memory");
        return;
    }

    // No other task was ready on this CPU.  Leave the zombie's stack before
    // parking: a task that remains current can never be reaped, and on SMP an
    // AP would otherwise keep a dead task pinned forever.
    spinlock_lock(&g_task_lock);
    const u32 cpu = smp::current_cpu_index();
    smp::PerCpu* state = smp::current_cpu();
    bool to_idle = cpu < IDLE_COUNT && g_current_task[cpu] == cur;
    if (to_idle) to_idle = stage_switch(&g_idle_tasks[cpu], false);
    spinlock_unlock(&g_task_lock);

    if (to_idle) {
        task_switch_context(reinterpret_cast<CpuContext*>(state->switch_from),
                            reinterpret_cast<CpuContext*>(state->switch_to));
    }
    asm volatile("sti" : : : "memory");
    if (!to_idle) {
        for (;;) asm volatile("hlt" : : : "memory");
    }
}

void yield() { schedule(); }

// Called from the BSP PIT handler and from each AP's LAPIC timer.  Does NOT
// switch stacks here: it only selects the next task and raises the per-CPU
// pending flag; isr_common performs the switch after the interrupt is handled.
void tick() {
    if (!g_initialized) return;

    // A user program may have asked to terminate during this interrupt.  The
    // interrupt epilogue will unwind it instead of resuming it, so staging a
    // task switch here would publish the next task's Linux ABI state (notably
    // user_saved_kernel_rsp) and abandon the switch without restoring it.
    if (smp::current_cpu()->user_exit_pending != 0) return;

    // `kill -a` can request termination of a user program running on another
    // CPU.  The flag is checked here because a ring-3 infinite loop never
    // returns to the kernel to call task::kill_pending() itself.
    Task* running = current_task_local();
    if (running != nullptr && running->pid != 0 && running->is_user_task &&
        running->kill_requested) {
        running->kill_requested = false;
        user::terminate(-15);
        return;
    }

    spinlock_lock(&g_task_lock);

    // One pass handles both timers: wake expired sleepers and age runnable
    // tasks.  Splitting this into two full scans doubled the per-tick cost
    // once the task table grew to 100k slots.
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            Task& t = g_tasks[i];
            if (t.state == TaskState::Sleeping && t.sleep_ticks > 0) {
                --t.sleep_ticks;
                if (t.sleep_ticks == 0) {
                    t.state = TaskState::Ready;
                    t.wait_ticks = 0;
                }
            }
            if (t.state == TaskState::Ready) {
                if (t.wait_ticks < 0xFFFFFFFFu) ++t.wait_ticks;
            } else {
                t.wait_ticks = 0;
            }
            refresh_effective(t);
        }
    }

    // Kernel jobs are fire-and-forget; Linux child tasks keep their exit
    // status until a parent consumes it with wait4().
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            if (g_tasks[i].state == TaskState::Zombie && g_tasks[i].auto_reap &&
                !is_current_anywhere(&g_tasks[i])) {
                release_task_stacks(g_tasks[i]);
                account_task(g_tasks[i], false);
                set_used(i, false);
                g_tasks[i].state = TaskState::Unused;
            }
        }
    }

    const u32 cpu = smp::current_cpu_index();
    Task* running_now = current_task_local();
    bool skip_switch = false;
    if (running_now != nullptr && running_now->pid == 0 &&
        !__atomic_load_n(&g_allow_boot_stack_preempt, __ATOMIC_ACQUIRE)) {
        u64 rsp = 0;
        asm volatile("mov %%rsp, %0" : "=r"(rsp));
        const u64 bottom = reinterpret_cast<u64>(__stack_bottom);
        const u64 top = reinterpret_cast<u64>(__stack_top);
        skip_switch = rsp >= bottom && rsp < top;
    }
    Task* next = skip_switch ? nullptr : pick_next(cpu, running_now, true);
    if (next != nullptr && !stage_switch(next, true)) {
        // A remote wake can flip the running shell from Sleeping to Ready
        // while it still owns this CPU.  pick_next() then returns it; that is
        // not a switch, and isr_common must not run a stale staged context.
        if (running_now != nullptr) running_now->state = TaskState::Running;
    }
    spinlock_unlock(&g_task_lock);
}

// Cooperative switch (yield/exit): safe only outside interrupt handlers.
// Interrupts stay disabled until after task_switch_context returns so a timer
// cannot overwrite this CPU's staged switch state between unlock and switch.
void schedule() {
    if (!g_initialized) return;

    asm volatile("cli" : : : "memory");
    spinlock_lock(&g_task_lock);
    const u32 cpu = smp::current_cpu_index();
    smp::PerCpu* state = smp::current_cpu();
    Task* running_now = current_task_local();
    bool skip_switch = false;
    if (running_now != nullptr && running_now->pid == 0 &&
        !__atomic_load_n(&g_allow_boot_stack_preempt, __ATOMIC_ACQUIRE)) {
        u64 rsp = 0;
        asm volatile("mov %%rsp, %0" : "=r"(rsp));
        const u64 bottom = reinterpret_cast<u64>(__stack_bottom);
        const u64 top = reinterpret_cast<u64>(__stack_top);
        skip_switch = rsp >= bottom && rsp < top;
    }
    Task* next = skip_switch ? nullptr : pick_next(cpu, running_now, false);
    bool switched = false;
    if (next != nullptr) switched = stage_switch(next, false);
    spinlock_unlock(&g_task_lock);

    if (switched) {
        task_switch_context(reinterpret_cast<CpuContext*>(state->switch_from),
                            reinterpret_cast<CpuContext*>(state->switch_to));
    } else if (next != nullptr && running_now != nullptr) {
        // pick_next() returned the task that is already running after a remote
        // wake raced with this CPU.  It never left the CPU, so keep its state
        // consistent and resume it in place instead of restoring stale context.
        running_now->state = TaskState::Running;
    }
    asm volatile("sti" : : : "memory");
}

void enable_smp(u32 cpu_count) {
    if (cpu_count == 0) cpu_count = 1;
    g_online_cpus = cpu_count;
    __atomic_store_n(&g_sched_enabled, 1ull, __ATOMIC_RELEASE);
    log::printf("[sched] multiprocessor scheduling enabled on %u CPUs\n",
                static_cast<unsigned>(cpu_count));
}

void disable_smp() {
    __atomic_store_n(&g_sched_aborted, 1ull, __ATOMIC_RELEASE);
}

WNK_NORETURN void secondary_idle() {
    const u32 cpu = smp::current_cpu_index();
    if (cpu >= IDLE_COUNT) {
        // No per-CPU slot: stay parked rather than corrupt another CPU.
        for (;;) asm volatile("hlt" : : : "memory");
    }
    Task& idle = g_idle_tasks[cpu];
    g_current_task[cpu] = &idle;
    gdt::set_kernel_stack(idle.kernel_rsp_top);
    smp::current_cpu()->current_task = reinterpret_cast<u64>(&idle);

    // No hlt here: APs do not receive the BSP's PIT IRQ before their local
    // timer is armed, so a hlt could sleep past the handoff forever.  The BSP
    // publishes exactly one of the two flags immediately after the bounded
    // startup checks finish.
    while (__atomic_load_n(&g_sched_enabled, __ATOMIC_ACQUIRE) == 0 &&
           __atomic_load_n(&g_sched_aborted, __ATOMIC_ACQUIRE) == 0) {
        asm volatile("pause" : : : "memory");
    }
    if (__atomic_load_n(&g_sched_aborted, __ATOMIC_ACQUIRE) != 0) {
        for (;;) asm volatile("hlt" : : : "memory");
    }
    apic::start_scheduler_timer(smp::SCHED_TIMER_VECTOR, timer::frequency());
    idle_entry(nullptr);
    __builtin_unreachable();
}

void smp_selftest() {
    const u32 cpus = __atomic_load_n(&g_online_cpus, __ATOMIC_ACQUIRE);
    memset(g_sched_probe, 0, sizeof(g_sched_probe));
    __atomic_store_n(&g_allow_boot_stack_preempt, true, __ATOMIC_RELEASE);

    for (u32 cpu = 0; cpu < cpus && cpu < IDLE_COUNT; ++cpu) {
        task::Task* t = create_on_cpu(&sched_probe_entry,
                                      reinterpret_cast<void*>(static_cast<u64>(cpu)),
                                      cpu, Priority::Normal);
        if (t == nullptr) {
            serial::puts("SCHED-SMP-FAIL\n");
            return;
        }
    }

    const u64 start = timer::ticks();
    u64 done = 0;
    while (done < cpus && timer::ticks() - start < 500) {
        done = 0;
        for (u32 cpu = 0; cpu < cpus; ++cpu) {
            done += __atomic_load_n(&g_sched_probe[cpu].done, __ATOMIC_ACQUIRE);
        }
        asm volatile("hlt" : : : "memory");
    }

    bool ok = done == cpus;
    u32 correct = 0;
    for (u32 cpu = 0; cpu < cpus; ++cpu) {
        const u64 used = __atomic_load_n(&g_sched_probe[cpu].used_cpu, __ATOMIC_ACQUIRE);
        if (used == cpu) ++correct;
        log::printf("[sched] pinned task ran on CPU %llu (expected %u)\n",
                    static_cast<unsigned long long>(used),
                    static_cast<unsigned>(cpu));
    }
    ok = ok && correct == cpus;
    log::printf("[sched] pinned tasks completed on %u/%u CPUs: %s\n",
                correct, cpus, ok ? "PASS" : "FAIL");
    __atomic_store_n(&g_allow_boot_stack_preempt, false, __ATOMIC_RELEASE);
    if (ok && cpus > 1) serial::puts("SCHED-SMP-OK\n");
    else if (ok) serial::puts("SCHED-OK\n");
    else serial::puts("SCHED-FAIL\n");
}

Task* find(Pid pid) {
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            if (g_tasks[i].state != TaskState::Unused && g_tasks[i].pid == pid) {
                return &g_tasks[i];
            }
        }
    }
    return nullptr;
}

void publish_ready(Task* t) {
    if (t == nullptr) return;
    spinlock_lock(&g_task_lock);
    if (t->state == TaskState::Reserved) {
        t->wait_ticks = 0;
        t->state = TaskState::Ready;
    }
    spinlock_unlock(&g_task_lock);
}

bool set_priority(Pid pid, Priority priority) {
    spinlock_lock(&g_task_lock);
    Task* t = find(pid);
    const bool ok = t != nullptr;
    if (ok) {
        t->priority = priority;
        refresh_effective(*t);
    }
    spinlock_unlock(&g_task_lock);
    return ok;
}

Priority program_priority(const char* path) {
    if (path == nullptr) return Priority::Idle;
    const char* base = path;
    for (const char* p = path; *p != '\0'; ++p) {
        if (*p == '/') base = p + 1;
    }
    // BusyBox applets are launched through the busybox binary (vi included);
    // they are interactive tools and keep the normal priority.  Every other
    // program inherits the idle default so background floods cannot starve
    // the shell.
    if (strcmp(base, "busybox") == 0) return Priority::Normal;
    return Priority::Idle;
}

Task* find_zombie_child(Pid parent, Pid pid) {
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            Task& t = g_tasks[i];
            if (t.is_user_task && t.ppid == parent &&
                t.state == TaskState::Zombie &&
                (pid <= 0 || t.pid == pid)) {
                return &t;
            }
        }
    }
    return nullptr;
}

bool claim_zombie_child(Pid parent, Pid pid, ZombieClaim& out) {
    spinlock_lock(&g_task_lock);
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            Task& t = g_tasks[i];
            if (t.is_user_task && t.ppid == parent &&
                t.state == TaskState::Zombie &&
                (pid <= 0 || t.pid == pid) &&
                !is_current_anywhere(&t)) {
                out.pid = t.pid;
                out.exit_code = t.exit_code;
                out.owns_process = t.owns_process;
                out.owns_fd_table = t.owns_fd_table;
                out.user_process = t.user_process;
                out.fd_table = t.fd_table;
                t.owns_process = false;
                t.owns_fd_table = false;
                t.user_process = nullptr;
                t.fd_table = nullptr;
                // Reap the slot while we hold the scheduler lock so no other
                // waiter can observe the same zombie after its resources were
                // detached.
                release_task_stacks(t);
                account_task(t, false);
                set_used(static_cast<usize>(t.pid), false);
                t.state = TaskState::Unused;
                spinlock_unlock(&g_task_lock);
                return true;
            }
        }
    }
    spinlock_unlock(&g_task_lock);
    return false;
}

bool has_child(Pid parent) {
    for (usize w = 0; w < TASK_WORDS; ++w) {
        u64 bits = g_task_used[w];
        while (bits != 0) {
            const usize i = w * 64 + __builtin_ctzll(bits);
            bits &= bits - 1;
            const Task& t = g_tasks[i];
            if (t.is_user_task && t.ppid == parent &&
                t.state != TaskState::Unused) {
                return true;
            }
        }
    }
    return false;
}

const char* priority_name(Priority priority) {
    switch (priority) {
        case Priority::Idle:     return "idle";
        case Priority::Low:      return "low";
        case Priority::Normal:   return "normal";
        case Priority::High:     return "high";
        case Priority::Realtime: return "realtime";
    }
    return "?";
}

bool parse_priority(const char* text, Priority& out) {
    if (text == nullptr) return false;
    if (strcmp(text, "0") == 0 || strcmp(text, "idle") == 0) {
        out = Priority::Idle;
    } else if (strcmp(text, "1") == 0 || strcmp(text, "low") == 0) {
        out = Priority::Low;
    } else if (strcmp(text, "2") == 0 || strcmp(text, "normal") == 0) {
        out = Priority::Normal;
    } else if (strcmp(text, "3") == 0 || strcmp(text, "high") == 0) {
        out = Priority::High;
    } else if (strcmp(text, "4") == 0 || strcmp(text, "rt") == 0 ||
               strcmp(text, "realtime") == 0) {
        out = Priority::Realtime;
    } else {
        return false;
    }
    return true;
}

Task* at(usize index) {
    return index < MAX_TASKS ? &g_tasks[index] : nullptr;
}

usize count() {
    return MAX_TASKS;
}

} // namespace task
