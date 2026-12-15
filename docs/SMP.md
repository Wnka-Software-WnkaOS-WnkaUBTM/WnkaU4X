<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# SMP boot chain (WnkaBTIN v4)

The kernel does not start application processors itself.  The complete chain is:

```
UEFI -> WnkaUBTM -> AP parking in 64-bit long mode -> WnkaBTIN v4 -> kernel
```

## WnkaUBTM responsibilities

Before the final `GetMemoryMap()` and `ExitBootServices()`, WnkaUBTM:

1. Looks up UEFI PI **MP Services** (`uefi::proto::pi::mp::MpServices`).
2. Allocates one `EfiLoaderData` block containing the `WnkaBtInfo` header,
   one 64-byte `WnkaCpuInfo` per logical processor and a 16 KiB temporary
   stack for every AP.  Slots are fixed at `index * 16 KiB`, so the
   allocation covers all `MAX_CPUS` slots regardless of how many CPUs the
   current firmware reports.
3. Calls `StartupAllAPs(false, ap_parking_procedure, ctx, Some(event), None)`
   — nonblocking, with an `EFI_EVENT`, before boot services are exited.
4. Publishes the physical address and total size through BootInfo v6
   (`btin_addr`, `btin_size`).

The AP callback runs in long mode with the firmware identity mapping still
active.  It claims a unique descriptor slot with an atomic increment, executes
`cli`, switches `RSP` to its `temp_stack_top`, and polls `goto_address` with
`pause`.  Once the kernel publishes a nonzero `goto_address`, the AP loads
`kernel_cr3` and jumps to `goto_address` with its `WnkaCpuInfo*` in `RDI`.
The AP never returns to UEFI.

EDK2's MpInitLib normally handles `ExitBootServices` by waking every AP with
INIT-SIPI-SIPI and moving it into the firmware's OS handoff loop, which would
discard the parked callback.  WnkaUBTM therefore registers its own
`SIGNAL_EXIT_BOOT_SERVICES` notification last: EDK2 dispatches EBS callbacks in
reverse registration order, so this callback runs before the firmware AP
relocation and enters the kernel directly.  The firmware reset callback never
runs, and the APs stay in the WnkaUBTM long-mode parking loop until the kernel
publishes their release mailboxes.  The final memory map is captured and copied
into `EfiLoaderData` before the handoff.

If MP Services is absent, fewer than two processors are enabled, or
`boot.cfg` contains `smp=off`, WnkaUBTM leaves `smp_enabled = 0` and
`cpu_count = 1`.  This is a normal single-core boot, not an error.

## Kernel responsibilities

`smp::init()` runs after paging, GDT, IDT and the BSP LAPIC are ready.  It:

- requires `WnkaBTIN` magic/version 4 and a plausible size and CPU count;
  an explicitly invalid block is rejected instead of silently downgrading to
  one CPU;
- installs a private TSS descriptor and `RSP0` for every AP (the BSP TSS is
  Busy after `ltr` and cannot be shared);
- loads each AP's GDT/IDT and per-CPU `GS` base and enables its local APIC;
  the APIC timer stays masked until the AP is handed to the scheduler;
- increments `ap_ready_count` atomically after the startup counter test;
- sends IPI vector `0x50` to every AP and verifies delivery.

The BSP waits with a bounded five-second timeout.  A missing or hung AP is
reported as `SMP-FAIL` but never blocks the boot forever.

## Startup self-test

Every AP increments a single 64-bit counter 1000 times under
`SpinLock` (`__atomic_test_and_set` + `pause`, with `pushfq`/`popfq` flag
preservation).  With three APs the exact expected total is 3000.  The BSP
checks the total, the ready count and the IPI delivery count, then emits
`SMP-OK` or `SMP-FAIL`.  Each AP also logs its LAPIC ID.

## Multiprocessor scheduling

After `SMP-OK` the kernel publishes one handoff flag.  Each AP enters a private
idle task, arms its local APIC timer on vector `0x51` at the PIT frequency and
starts serving the shared run queue.  The PIT remains the single system clock
and keeps driving the boot processor; the AP timer only requests preemption.
The timer interrupt handler calls `task::tick()`, and the actual stack switch
still happens in `isr_common` after the LAPIC EOI.

Scheduler state that used to be global is now reached through the per-CPU
`GS` base: current task, staged switch pointers, `CR3`, TSS `RSP0`, Linux
syscall frame, address space and file descriptor table.  Each CPU has its own
TSS and idle stack.  Tasks created with `task::create()` and fork children are
placed on the least-loaded online processor and pinned there, so their Linux
syscall stack, resume frame and exit state never migrate between CPUs;
`create_on_cpu()` is the explicit hard-pinned variant.  A dispatch that selects
the task already running (a remote wake can race with a blocking shell) is not
treated as a switch, so a stale staged context is never restored.  If any
startup check fails, `SMP-FAIL` is emitted and the released APs are parked
instead of entering an unverified scheduler state.

The boot-time scheduler regression creates one pinned task per online CPU.
Each task records `task::cpu_id()`, performs a few ticks of real work and
reports completion.  The boot processor waits with a bounded timeout and emits
`SCHED-SMP-OK`, `SCHED-OK` (single CPU) or `SCHED-FAIL`.

## Regression coverage

- `make test-lssfwo` boots the shared `QEMUFLAGS` image with `-smp 4` and
  asserts the WnkaBTIN v4 handoff, all AP entries with distinct LAPIC IDs, the
  exact counter total, IPI delivery, `SMP-OK`, four-CPU scheduling and
  `SCHED-SMP-OK`.
- `make test-smp` boots the image twice: with four CPUs and with one CPU.
  The four-CPU case must report four-CPU scheduling and `SCHED-SMP-OK`.
  The `-smp 1` case must report single-core mode, one online CPU, `SCHED-OK`
  and must not attempt AP startup.
- All boot logs remain timestamped through the existing serial logger, which
  is now protected by its own spinlock so concurrent AP output cannot
  interleave mid-line.
