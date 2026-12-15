<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# WKernelU4X kernel

A small freestanding x86_64 C++20 kernel for the `wnka_ubtm` UEFI bootloader in
`../bootloader`.  It links as a normal ELF64 executable; the bootloader maps its
`PT_LOAD` segments at `p_paddr` and jumps to `_start`.

## Features

- **BootInfo v5 validation and handoff** from the Rust bootloader.
- **COM1 serial console** and a GOP framebuffer text console (classic 8x16 font,
  light gray text on black by default).
- **Formatted output** (`printf` subset) mirrored to serial and framebuffer.
- **UEFI memory map parsing**, bitmap physical page allocator (up to 4 GiB), and a
  coalescing kernel heap.
- **GDT with 64-bit code/data segments**, IDT with exception stubs, PIC remap,
  PIT at 100 Hz, and a PS/2 keyboard driver with LED control.
- **Additional drivers**: CMOS/RTC (`date`, `time`), CPUID features (`cpuid`),
  hardware RNG (`random`), APIC timer (`apic`), and ACPI/QEMU `poweroff`.
- **Interactive shell** over both the PS/2 keyboard and serial input, with
  command history (Up/Down, Ctrl+P/Ctrl+N), a configurable on/off switch and
  priority-aware scheduling.
- **Priority scheduler** with five levels (idle, low, normal, high, realtime)
  and aging so low priority tasks cannot starve.
- **CPU exception dumps**, panic handler, and reboot support.
- **Kernel page tables** installed from the bootloader's memory map.
- **Two USTAR initrd archives**: the bootloader loads `/initrd.tar` as the
  system root and the optional `/installer.tar`, which the kernel exposes at
  `/installer`.  Both are read through a hierarchical in-memory filesystem
  (`ls`, `cd`, `pwd`, `cat`, `stat`).
- **WSH scripting**: text scripts with `$VAR` expansion and every shell
  command, used by the automated installer (`install`).
- **Process control**: `ps`, `kill`, `kill -a`, `wait`, `prio`, cooperative
  cancellation and background jobs with `&`.
- **Full-screen text editor**: `edit <path>` (aliases `vi`, `nano`) with typed
  text, line operations, VFS load/save and on-screen help.
- **Writable RamFS**: `touch`, `mkdir`, `write`, `append`, and `rm`
  create and modify files at runtime.  Initrd files are copy-on-write, so their
  bytes stay in the archive until the first write.
- **Ring-3 user programs** loaded from static ELF64 images, with a syscall
  interface for console I/O, scheduling, and VFS access (see
  [`docs/SYSCALL.md`](../docs/SYSCALL.md)).

## Layout

```
kernel/
  linker.ld              link address 0x200000, stack inside .bss
  Makefile
  include/
    arch/                arch.h, io.h, paging.h
    boot/                bootinfo.h, kernel.h
    console/             console.h, serial.h, font8x16.h
    core/                types.h, string.h, format.h, log.h, panic.h, error.h
    drivers/             ahci.h, mouse.h, rtc.h, cpu.h, random.h, apic.h
    editor/              editor.h
    fs/                  initrd.h, vfs.h
    mm/                  mm.h
    shell/               shell.h
    task/                task.h
  src/
    boot/                entry.S, main.cpp, panic.cpp, runtime.cpp
    arch/                GDT, IDT, PIC, PIT, paging, reboot, poweroff, ISR stubs
    console/             framebuffer console, COM1 driver
    core/                printf core, logging, string routines, error codes
    editor/              full-screen console text editor
    drivers/             AHCI, PS/2 keyboard, mouse, RTC, CPUID, RNG, APIC
    fs/                  USTAR initrd reader, writable in-memory filesystem
    mm/                  physical page allocator, kernel heap
    shell/               interactive shell
    task/                priority scheduler, process control
    user/                ELF loader, ring-3 entry, syscall dispatcher
  user/                  user-space programs and syscall wrapper header
```

## Build

```sh
make -C kernel
```

This uses the host `g++` in freestanding mode by default.  A cross compiler can
be selected with `make -C kernel CXX=x86_64-elf-g++`.  The output is
`kernel/build/kernel.elf`.

From the repository root, `make image` builds the kernel and the bootloader and
assembles `build/esp.img` containing:

```
/EFI/BOOT/BOOTX64.EFI
/kernel.elf
/initrd.tar
/installer.tar
/boot.cfg
```

`initrd.tar` is a deterministic USTAR archive built from the top-level
`initrd/` directory.  `installer.tar` is built from `installer/` and loaded as
a second archive.  `boot.cfg` selects both:

```
initrd=initrd.tar
initrd2=installer.tar
```

Set `initrd=none` (or `initrd2=none`) to boot without either archive.

Each top-level image build increments `.build-number` and prints
`BUILD #n`.  The counter starts at 100 when the file is missing and survives
`make clean`; remove the file to start over.

`make run` boots it with QEMU/OVMF.  `make run-headless` uses `-display none
-serial stdio` and is suitable for automated tests.  Override `OVMF_CODE` and
`OVMF_VARS` if your distribution stores the firmware elsewhere.

## Firmware and device infrastructure

New subsystems, each in its own module:

- **Shared ACPI** (`src/drivers/platform/acpi.cpp`): RSDT/XSDT enumeration, checksum and
  length validation, FADT and MADT parsing (LAPIC, IOAPIC, interrupt source
  overrides).  `poweroff` reuses it instead of parsing tables again.
- **SMBIOS** (`src/drivers/platform/smbios.cpp`): 2.x/3.x entry points from BootInfo or
  the spec-defined 0xF0000-0xFFFFF region, checksum-validated, parses BIOS,
  system, baseboard, processor and memory-device structures.  Reports absence
  honestly when firmware provides no tables.
- **I/O APIC** (`src/drivers/platform/ioapic.cpp`): MADT discovery, MMIO base/GSI base,
  redirection-table reads/writes, mask and explicit routing helpers.  Uses
  CLI-based access through volatile MMIO pointers (IOREGSEL/IOWIN), never
  re-programs interrupts automatically; PIC stays the active path.  `ioapic`
  prints the real APIC ID, entry count and redirection table.  `ioapic test`
  routes RTC IRQ8 (GSI 8) to IDT vector 64, verifies delivery and LAPIC EOI,
  then restores PIC/RTC/IDT state.
- **ACPI Thermal** (`src/drivers/platform/thermal.cpp`): DSDT/SSDT scanning with a
  **limited, bounded AML subset** (Name/Method, PkgLength, integer constants,
  Return).  `_TMP`, `_CRT`, `_HOT`, `_PSV` are read when present; no general
  AML execution, no loops and a fixed instruction budget.  Reports absence.
- **EDID** (`src/drivers/platform/edid.cpp`): validates the blob supplied by the v5
  BootInfo, parses version, manufacturer, product, preferred timing and CEA
  monitor name.  No direct video-hardware probing; GOP framebuffer is kept.
- **Watchdog** (`src/drivers/platform/watchdog.cpp`): software heartbeat clients, PIT
  deadline checks, monitor/panic modes, repeated-miss confirmation and
  deferred panic from the shell loop.  `watchdog test` simulates an expiry;
  `watchdog hang [ms]` starts a real task that stops kicking its client and
  `watchdog stophang` removes it.  `watchdog panic-test` simulates the shell
  stopping its heartbeat and verifies the deferred panic is armed
  (non-destructive); `watchdog panic-fire` actually invokes the panic handler.
- **`/sys/dev`** (`src/drivers/platform/sysdev.cpp`): unified registry with device IDs,
  types, states, drivers, buses and classes.  Devices are registered from
  existing PCI/ACPI/AHCI/input/APIC/console registries (no duplicated probing),
  drivers are registered and bound explicitly, state transitions are checked,
  and VFS files under `/sys/dev/devices/<name>/` are regenerated after bind,
  unbind, state changes and rescan.  `dev rescan` never duplicates an existing
  device; `dev state <dev> <state>` exercises validated state transitions;
  `dev remove <dev>` deletes the VFS subtree and verifies it disappears.

Initialisation order: CPU/memory → ACPI → SMBIOS/APIC/IOAPIC/thermal/EDID →
PCI and device discovery → driver registration/initialisation → VFS →
`/sys/dev` publication → KmodD module validation/loading → shell.

## Boot ABI

`BootInfo` is byte-for-byte compatible with `bootloader/src/main.rs`:

- magic `0x574E4B41424F4F54` (\"WNKABOOT\"), version 5, size 464 bytes
  (v4 bootloaders are still accepted).
- The entry point is called through the System V AMD64 ABI:
  `extern "C" void _kernel_entry(const wnk::BootInfo* bi)`.
- `memory_map` points to the final UEFI memory map after
  `ExitBootServices`, with `descriptor_size` bytes per entry.
- `framebuffer` is valid when `FLAG_FB_VALID` is set.  The kernel now installs its
  own page tables and maps the framebuffer as plain MMIO.
- The kernel copies `BootInfo`, the CPU info, and the boot stats into its own
  `.bss` before using them.
- `initrd_addr`/`initrd_size` describe the optional system USTAR image;
  `initrd2_addr`/`initrd2_size` describe the optional installer image (v4);
  v5 adds `smbios_entry`/`smbios_len` and a 256-byte EDID blob captured from
  the UEFI EDID protocol.
  The kernel validates both ranges before touching them and boots normally
  when the bootloader passes zero (or stale) values.
- `modules`/`module_count` describe raw blobs supplied through `boot.cfg`
  `module=` lines.  The kernel validates and reserves every module range and
  the name page; KmodD loads only WKMOD images and leaves other kinds alone.
  See [`docs/KMODD.md`](../docs/KMODD.md) for the flat image format, the GNU as
  build and the daemon/shell interface.

The linker script places the image at `0x200000` and page-aligns every
`PT_LOAD`, because the bootloader allocates each segment at its physical
address and rejects unaligned segments.

## Shell commands

`help`, `info`, `cpu`, `mem`, `mmap`, `mods`, `kmod` (`kmodd`), `acpi`, `uptime`, `alloc`, `free`,
`selftest`, `echo`, `clear`, `reboot`, `halt`, `ls`, `cd`, `pwd`, `cat`, `stat`,
`date`, `time`, `led`, `cpuid`, `random`, `apic`, `poweroff`, `touch`, `mkdir`, `write`,
`append`, `cp`, `mv`, `rm`, `run`, `edit` (`vi`,
`nano`), `pci`, `devices`, `disk`, `root`, `mkfs`, `mount`, `umount`, `lsblk`,
`df`, `sh`, `source`, `install`, `spawn`, `tasks` (`ps`), `kill`, `wait`,
`prio`, `history`, `shellcfg`, `config`.

The initial root has a standard layout:

```
/bin/{user,root,sys}
/sys/{dev,lib,drivers}
/log/{user,sys}
/mnt
```

`cp <src> <dst>` copies files and `cp -r <src> <dst>` copies directories; all
filesystem commands work both on the initrd-backed RamFS and on a mounted
FAT32 volume.  `mv` copies and then removes the source, so it also works across
the two filesystems.  `rm`, `rm -r`, and `rm -rf` delete the FAT32 directory
entries and free the cluster chains as well.

`mount` accepts Linux-style device names: `mount sda2`, `mount /dev/sda2`,
`mount p2`, or `mount -p 2`.  `mount sda` (or no argument) mounts the
auto-detected volume as the VFS root.  With a target directory the volume is
mounted *at that path* instead.  Up to 8 volumes can be mounted at the same
time (one as the root plus several directory mounts), on any disk and any
partition:

```
mkdir /mnt/p2 /mnt/other
mount /mnt/p2              # partition number taken from the last component
mount sda2 /mnt/p2         # explicit device + mount point
mount /dev/sda2 /mnt/p2
mount sdb1 /mnt/other      # another disk / partition, mounted simultaneously
umount /mnt/p2
umount                     # detach every mounted FAT32 volume
```

`umount <target>` detaches only that mount point (the VFS root stays where it
is).  `umount` without an argument detaches all volumes.  `root sdaN` is
shorthand for mounting a partition as the root.  `df` lists every mounted
volume with its mount path, size, used and free space.  `mkfs` asks whether to
create the standard `/bin /sys /log /mnt` layout; with `-n N` it creates and
formats all N GPT partitions (partition 1 stays mounted as the root).

Long-running FAT32 operations report progress as percentages: `mkfs` while
zeroing/writing the volume, and `df` while scanning the FAT for free clusters.
The framebuffer console batches its output in the shell and blits once before
blocking for input, which keeps scrolling fast on slow GPUs.

### WSH scripts

Shell scripts use the `.wsh` extension and run with `sh <file>` (alias
`source <file>`).  Every shell command is available; the file is executed one
command per line.

```
# comment
set TARGET sda
set PARTS 2
echo Installing to $TARGET
mkfs -n $PARTS -y -l
root rd
mkdir /mnt/p1
mount ${TARGET}1 /mnt/p1
df
```

- `set NAME value` defines a variable, `unset NAME` removes it, and
  `$NAME` / `${NAME}` are expanded before the command runs (`$$` is a literal
  `$`).  Up to 32 variables are kept in memory.
- `return` / `exit` stop the current script.  Nested scripts are allowed up to
  8 levels deep.
- `mkfs -y` skips the interactive layout question and `-l` requests the
  standard `/bin /sys /log /mnt` layout, so scripts can format without input.
- `disk select <sda|sdaN|index>` chooses the disk used by `mkfs` and
  `disk read/write`.

The installer archive is exposed at `/installer`; `install` runs
`/installer/install.wsh`, which creates a GPT with two FAT32 partitions,
copies the payload to both and leaves them mounted at `/mnt/p1` and `/mnt/p2`.

### Command history

The shell keeps the last 16 commands.  Up/Down (or Ctrl+P/Ctrl+N) recall them;
the PS/2 driver forwards arrows as ANSI `ESC [ A/B`, so keyboard and serial
terminals behave the same.  Consecutive duplicates are not stored.  `history`
prints the buffer.  Editing a recalled line replaces the current one.

### System configuration

The kernel reads layered `key=value` files from `/cfg/sys`:

```
/cfg/sys/system.conf          hostname, boot_log, shell switch
/cfg/sys/shell/shell.conf     disable_shell=0|1
```

Blank lines and `#` comments are ignored.  Boolean values accept `0/1` and
`false/true` (also `no/yes`, `off/on`).  The shared parser lives in
`core/config.cpp`.

`disable_shell=1` boots the kernel without an interactive shell and leaves the
CPU halted after the boot log.  A missing file, or an unknown value, keeps the
shell enabled.

The `config` command works with any of these files:

```
config list
config show /cfg/sys/shell/shell.conf
config get /cfg/sys/shell/shell.conf disable_shell
config bool /cfg/sys/shell/shell.conf disable_shell
config set /cfg/sys/system.conf hostname demo
```

`config set` preserves comments and other keys and rewrites the file through
the VFS; as with every RamFS write, the change is lost on reboot.  Editing
`initrd/cfg/sys/...` in the source tree and running `make image` makes it
permanent.  The source files are packed into `initrd.tar` automatically.

### Additional drivers

- **CMOS/RTC** (`src/drivers/platform/rtc.cpp`): reads date/time from ports 0x70/0x71,
  handles BCD/binary and 12/24-hour modes; `date` and `time` print it.
- **Keyboard LEDs** (`src/drivers/input/keyboard.cpp`): `set_leds()` sends the PS/2
  `0xED` command; `led <num|caps|scroll> <0|1>` changes an indicator, and the
  CapsLock LED follows the key automatically.
- **CPUID** (`src/drivers/platform/cpu.cpp`): `cpuid` prints vendor, brand,
  family/model/stepping and feature flags from leaves 0, 1 and 0x80000002..4.
- **Hardware RNG** (`src/drivers/platform/random.cpp`): `random [n]` uses RDRAND or
  RDSEED when the CPU supports them, with a TSC-seeded xorshift64* fallback
  (QEMU's default CPU has neither instruction).
- **Local APIC** (`src/drivers/platform/apic.cpp`): enables the LAPIC (MSR 0x1B, SVR)
  and calibrates its timer against the PIT; `apic` prints ID, version, base
  address and timer frequency.  The PIT remains the scheduler clock.
- **ANSI SGR colours** (`src/core/console.cpp`): the console parser now
  handles `ESC [ <params> m` (reset, 30-37/40-47, 90-97/100-107, bold,
  reverse).  `color <fg> <bg>` emits a sequence; `color` alone resets.
- **Poweroff** (`src/arch/x86_64/power.cpp`): scans RSDT/XSDT for the FADT, reads
  PM1a_CNT_BLK and writes `SLP_EN | SLP_TYPa(5)`; falls back to the QEMU
  debug-exit port and PCI reset register.  `poweroff` exits QEMU cleanly.

### Shell operators and jobs

The shell understands three separators:

```
cmd1 && cmd2      run cmd2 only if cmd1 succeeded
cmd1 ; cmd2       run both in sequence
cmd1 &            run cmd1 in a background task
```

A command reports success through `g_last_status`; failing file commands and
unknown commands set a non-zero status, so `&&` short-circuits correctly.
`Ctrl+C` requests termination of every background task.  While waiting for
input the high-priority shell sleeps briefly when background jobs exist, so
they are not starved.

The shell runs as task 0 at **high** priority.  `kill <pid>` sets a cooperative
cancellation flag (checked by demo tasks and background commands); `kill -a`
signals all background tasks; `wait <pid>` blocks until a task finishes.

### Text editor

`vi <path>` (aliases `edit`, `nano`) is the primary editor: it runs the static
BusyBox 1.36.1 `vi` applet from `/bin/busybox`, using `poll(2)`, raw termios
ioctls and VFS reads/writes.  Standard vi keys work: `i`/`a` enter insert mode,
`Esc` returns to command mode, `dd`/`yy`/`p` edit lines, `/text` searches, and
`:w`, `:q`, `:wq` save/leave.  Undo (`u`), yank marks, dot-repeat and literal
search are enabled; regex search, signals and window-resize handling are not.

`wedit <path>` keeps the older built-in full-screen editor as a fallback:

- type to insert at the cursor; Enter splits a line; Backspace joins lines;
  Delete removes the character under the cursor;
- arrows, Home/End (`Esc [ H/F` or `Esc [ 1~/4~`) and PageUp/PageDown
  (`Esc [ 5~/6~`) move the cursor;
- `Ctrl+A` / `Ctrl+E` jump to the start/end of a line, `Ctrl+K` deletes to the
  end of the line, Tab inserts four spaces;
- `Ctrl+S` saves, `Ctrl+X` saves and exits, `Ctrl+Q` exits (refused while the
  buffer has unsaved changes).

Both editors use the VFS, so edits to initrd files are RAM only until the image
is rebuilt.  The fallback editor uses the minimal ANSI output parser in
`console.cpp` (`ESC [ row;col H`, `ESC [ 2 J`, `ESC [ 2 K`).

### Task priorities

Tasks have a base priority of `idle`, `low`, `normal`, `high` or `realtime`
(0–4).  The scheduler always runs the highest effective priority and
round-robins between equal levels.  Each waiting task ages by one level every
50 ticks (up to +2), so a low priority task eventually runs even when a higher
priority task never blocks.  A running task at a strictly higher priority is
not preempted by lower ready tasks.

```
spawn              # task A = high, task B = low
tasks              # shows base priority and effective priority
prio 2 high        # change task 2 to high
prio 2             # query it
```

`tasks` also shows the aging state so the hierarchy is visible.
