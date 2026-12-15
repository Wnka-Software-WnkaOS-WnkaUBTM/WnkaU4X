<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# LSSFWO (Linux Sub-System For WnkaOS)

A minimal glibc ABI layer on WKernelU4X.

## Current status

LSSFWO does not require rebuilding glibc: a sufficient part of the x86-64 Linux
ABI is emulated so that _host_-built static and static-pie glibc programs run on
WKernelU4X.

Working:

- `syscall`/`sysretq` (`MSR_STAR`, `LSTAR`, `CSTAR`, `SFMASK`, EFER.SCE);
  the necessary `int 0x80` ABI is preserved.
- Loading of `ET_EXEC` and `ET_DYN` (static-pie), including `DT_RELA`/`DT_JMPREL`
  and `R_X86_64_RELATIVE`/`IRELATIV`.
- System V initial stack: `argc`, `argv`, `envp`, `auxv` (`AT_PAGESZ`, `AT_BASE`,
  `AT_ENTRY`, `AT_PHDR`, `AT_RANDOM`, `AT_NULL`, uid/gid/hwcap).
- `arch_prctl(ARCH_SET_FS)` via `MSR_FS_BASE`; glibc TLS/`errno` works.
- `brk`, `mmap`, `munmap`, `mprotect`; the ELF image is still loaded in the low
  range starting at `0x400000`, but the `mmap` arena has been moved to the
  upper-half user window `0x4000000000..0x800000000000`. `brk` grows up to
  `MODULE_BASE - 1 MiB`, without entering the loaded-module area. Previously the
  fixed start `0x600000` overwrote code/data of large static ELFs (for example
  GNU `as`) and caused `#GP` when executing the corrupted page. `mmap` additionally
  refuses to hand out already mapped pages and is checked at both ends of the
  mapping in the upper half.
- A subset of Linux syscalls: `read/write/open/openat/close/stat/fstat/
  newfstatat/mkdir/mkdirat/rmdir/unlink/unlinkat/chmod/fchmodat/utimensat/
  lseek/getcwd/getdents64/access/ioctl/fcntl/brk/mmap/mprotect/munmap/nanosleep/
  clock_gettime/time/getrandom/getpid/getppid/getuid/gettid/prctl/futex/
  set_tid_address/clone/fork/vfork/execve/wait4/set_robust_list/rseq/
  prlimit64/exit/exit_group` and others. `mkdir`, `rmdir`, `unlink`, `chmod`,
  and `utimensat` work through the same VFS nodes as native programs;
  `fchmodat`, `mkdirat`, `unlinkat`, `newfstatat`, and `utimensat` use the common
  resolver `absolute_at_path()`. `getcwd` also reads the VFS cwd of the native
  `SYS_GETCWD`, but returns Linux errno: `-ERANGE` for a small buffer, `-EFAULT`
  for an invalid pointer, and `-EINVAL` for zero size. Without it, static glibc
  (including `/as`) got `-ENOSYS` at startup and later crashed in the unwinder
  with `#GP`. `absolute_at_path()` accepts both 64-bit representations of
  `AT_FDCWD` (`0xffffff9c` from glibc and `0xffffffffffffff9c`), so relative
  paths such as `.` work in `newfstatat` as well, not only in `openat`.
- `dup`/`dup2`/`dup3` and `fcntl(F_DUPFD|F_GETFL|F_SETFL)` work with a separate
  open file description: `dup` shares the offset and status flags with the source
  fd, `dup2` can replace `0/1/2` (verified by redirecting `stdout` to a file),
  and `F_DUPFD` allocates the lowest free fd at or above the given number. The
  descriptor table is isolatable (`create_fd_table`/`switch_fd_table`/
  `destroy_fd_table`) and is used by real `clone`/`fork` child processes.
- `pipe`/`pipe2` are implemented with a real 4096-byte ring buffer through
  `DeviceOps`, not a pair of `/dev/null`: line-by-line reads, partial writes,
  `O_NONBLOCK` → `-EAGAIN`, EOF after the writer closes, and `-EPIPE` when there
  is no reader are supported. `O_CLOEXEC` is accepted (exec resets the fd table
  anyway).
- `getrandom` uses a ChaCha20 DRBG seeded from RDSEED/RDRAND: without hardware
  entropy it returns `-ENOSYS` rather than predictable bytes. `openat` supports
  `AT_FDCWD` and relative paths via a directory `dirfd`; absolute paths ignore
  `dirfd`. `GRND_RANDOM` is rejected (`-EINVAL`): there is no separate blocking
  pool; an empty path → `-ENOENT`, `"file/"` → `-ENOTDIR`, and `..` cannot escape
  the VFS root.
- fd `0/1/2` map to the keyboard/serial and the console; serial input normalizes
  CR → LF. `read(0, ...)` now echoes each byte immediately on input (including
  backspace), before the program produces its response. Output via
  `write(1, ...)` is length-limited: `log::write()` previously called
  `console::puts()` and scanned up to NUL, so `busybox basename` with a buffer
  lacking a terminating NUL gave `#PF` on the page above the initial stack.
  It now uses `console::write(data, len)`.
- `/proc/version` and `/proc/uptime` are dynamic read-only VFS nodes: contents
  are generated on `open`/`stat`/`read`, so `fopen`/`fgets`/`fscanf` see current
  data. An attempted write gives `-EACCES`, removal gives `-EPERM`.
- `/dev/null`, `/dev/zero`, `/dev/random`, `/dev/urandom`, `/dev/tty`, and
  `/dev/rtc` are VFS nodes with `DeviceOps`, not hardcoding in `syscall.cpp`.
  Definitions are registered once in `devices::init()` and recreated on
  `switch_root()`, so `openat`/`stat` work with them like normal paths. This is
  a Linux-like ABI wrapper over already existing drivers, not a port of Linux
  drivers.
- fd `0/1/2` and `/dev/tty` use the same `tty` module. `TCGETS`/`TCSETS*` and
  `TCGETS2`/`TCSETS2*` are supported: glibc 2.44 calls exactly `TCGETS2` with a
  44-byte `struct termios2`, so speeds are stored inside the kernel as baud
  rates per second and re-encoded for legacy `TCGETS`. `/dev/rtc` supports
  reading date/time and `RTC_RD_TIME`.
- `time()` and `CLOCK_REALTIME` are tied to the CMOS RTC and then follow the
  monotonic timer; `CLOCK_MONOTONIC` remains uptime. Previously `time()` was
  unsupported and `date` showed 1970.
- `run <path> [args...]` now passes the real `argc/argv` (including `AT_EXECFN`),
  so third-party programs can be started with arguments.
- `clone`/`fork`/`vfork`/`execve`/`wait4` are real process syscalls. `fork`
  eagerly copies user pages into a new PML4 and clones the fd table; `vfork`
  shares the address space until `execve` or exit. `execve` passes the Linux
  process entry registers to the new program, `wait4` collects the child's
  status, and `set_tid_address`/`clear_child_tid` work on exit. `CLONE_THREAD`,
  `CLONE_SIGHAND`, and an explicit child stack are rejected with `-EINVAL`:
  threads and signals remain deferred. Child exit uses the task's built-in
  syscall stack: timer IRQs write a frame via TSS.RSP0 into a different stack
  and no longer overwrite the fake unwind frame.
- `SYS_FB_INFO` (1000) and `SYS_FB_MAP` (1001) expose the GOP framebuffer to
  userspace: the first returns `{phys_base, width, height, stride, pixel_format,
  size_bytes}`, the second maps physical memory at a stable address and also
  writes it to the user pointer. The compositor is temporarily removed, the
  console owns GOP directly; there are no surface/window syscalls.

WBLibC also works separately from LSSFWO — a static C library for the native
`int 0x80` ABI (see [`WBLIBC.md`](WBLIBC.md)). It does not use Linux syscalls and
is not part of the glibc layer: it is a way to write native WKernelU4X programs
without a "second Linux" inside the system.

KmodD also works separately from LSSFWO: a loader for modules that WnkaUBTM
passes via `BootInfo.modules`. It does not emulate Linux `init_module`/
`delete_module`, does not add syscall numbers, and does not change native
`int 0x80` programs or VFS. The `WKMOD` format, build via GNU `as`, and the
regression test are described in [`KMODD.md`](KMODD.md).

Verified programs:

- `initrd/programs/linux-hello` — `gcc -static`, `printf` + `return 0`
  (terminates with `exit_group(0)`).
- `initrd/programs/linux-tty` — `gcc -static-pie`, an interactive console and
  the `LSSFWO Userspace Test Suite` (`suite` / `bench`):
  `malloc`/`calloc`/`realloc`/`free`, `memcpy`/`memmove`/`memcmp`,
  `fopen`/`fread`/`fwrite`, `stat`/`fstat`, `clock_gettime`, `strtol` overflow,
  UTF-8 `count`/`reverse`, and TLS-backed `errno`.
- `initrd/programs/procinfo` — `gcc -static`, reads the generated
  `/proc/version` and `/proc/uptime` via `fopen`/`fgets`/`fscanf("%lf")`.
- `initrd/programs/devtest` — `gcc -static`, checks `/dev/null`, `/dev/zero`,
  `/dev/urandom`, termios ioctl on `/dev/tty`, and `/dev/rtc`.
- `initrd/programs/entry-check` — entry ABI regression test.
- `initrd/programs/fbtest` — raw-syscall test of `SYS_FB_INFO`/`SYS_FB_MAP`:
  GOP geometry and size, invalid pointers, stability of the mapping address,
  and write/read/restore of a pixel.
- `initrd/programs/abi-hardening` — raw-syscall test of `getrandom`/`openat`/
  `/proc` and the full cycle `mkdir → openat(O_CREAT) → write → utimensat →
  chmod → stat → unlink → rmdir`, FD operations (`dup`/`fcntl`/shared offset/
  `stdout` redirection), and `pipe2` (data, EAGAIN, partial write, dup, EOF).
  The build uses `-fno-stack-protector` (no glibc TLS for `%fs:0x28`) and
  `-mstackrealign` (the kernel passes `%rsp` aligned to 16 bytes, as SysV
  requires; GCC expects `rsp % 16 == 8` for a normal C function).
- `initrd/programs/busybox` — a static third-party busybox 1.36.1 binary;
  applets `uname`, `cat`, `wc`, `ls`, `date`, `head`, `tail`, `echo`,
  `basename`, `dirname`, `grep`, `find`, `cp`, `mv`, `rm`, `mkdir`, `touch`,
  `chmod`, `rmdir`, `test`, `true`, `false`, `which`, `vi` are built without a
  dynamic linker and actually run through the LSSFWO ABI. `vi` is the system's
  main editor: `vi`/`edit`/`nano` launch it via `/bin/busybox`, while the
  built-in editor remains available as `wedit`. For `vi`, syscall 7 (`poll`),
  syscall 77 (`ftruncate`), raw termios, and VFS writes were added. `busybox sh`
  runs NOFORK applets (`echo`, `pwd`, `uname`, `mkdir`, `touch`, ...) in the
  shell process: syscalls 79 (`getcwd`), 110 (`getppid`), and 157 (`prctl`)
  are implemented, so `sh` no longer crashes on an unsupported syscall.
  External commands go through real `clone`/`execve`/`wait4`:
  `/sh-fork-test.sh` checks `SH-FORK-OK`, launching `/linux-hello` in the child,
  and `SH-WAIT-OK` in the parent.
- `initrd/programs/as` — static GNU as from binutils 2.47; the source tarball
  is in `third_party/` and `tools/build-as.sh` builds it without network access.
  It is a separate tool in the system: the host assembler from
  `tools/build-kmods.sh` still builds KmodD boot modules on the host side.
- `initrd/programs/as-check` — checks that `/as` produced a real x86-64 ELF64
  `ET_REL` and that its `.text` contains `mov $42,%eax; ret`.
- `initrd/programs/tcc` — static TinyCC 0.9.28rc; `tools/build-tcc.sh` builds it
  from a vendored snapshot without network access. The runtime (`libtcc1.a`,
  `runmain.o` and helper objects) and minimal headers live in `/tcc`.
  Additionally there is a separate minimal static `libc.a` there (sources in
  `initrd/tcc-libc/`) together with `crt1.o`/`crti.o`/`crtn.o`, so a plain
  `tcc -static file.c -o file` links without `-nostdlib`: `printf`/`puts`,
  `read`/`write`, `malloc`/`free` via `brk`, and strings are available.
  `tcc -nostdlib -static -Wl,-e,_start` remains for the raw-syscall demo, and
  `tcc -run` is still used without libc. The `tcc-test` and `tcc-libc-test`
  commands show both modes.
- `initrd/bin` — executables are stored once under `bin/` in the archive, and
  the kernel registers root aliases for them (`/linux-hello`, `/busybox`,
  `/as`, ...). This preserves the old paths without duplicating 11 MiB of
  binaries and without exceeding the loader's 16 MiB initrd limit. The shell
  looks up commands without `/` in `/bin`, so `linux-hello`, `busybox ...`,
  `as ...`, and `tcc ...` work without the `run /...` prefix. Built-in commands
  (`ls`, `cat`, `cp`, ...) take priority over files in `/bin`.

## Three critical startup conditions

1. **`%rdx` on entry to userspace must be zero.** In SysV amd64 this is
   `rtld_fini`. `user_enter` used `%rdx` as an out-parameter for
   `user_saved_kernel_rsp` and left a kernel address in the register. glibc
   registered that address as an `atexit` callback; on exit it went through the
   pointer guard and called `0x25c03e0` (`user_saved_kernel_rsp`) at CPL3 →
   `#PF` with `error=0x15` (P=1, U/S=1, I/D=1), `CR2 = RIP = 0x25c03e0`. That was
   the real cause of the `/linux-hello` crash, not a page-table error. Now
   `user.S` zeroes `%rdx` before `iretq`.

2. **Exit must be consumed exactly once.** Both `syscall_entry` and `isr_common`
   are allowed to unwind the user context. Previously `syscall_entry` jumped to
   `user_unwind` but did not clear `user_exit_pending`; the next timer IRQ did
   it again. A double `user_unwind` corrupted the kernel stack and `%r12`.
   Now both sites use an atomic `lock xchgq` with `user_exit_pending`, so the
   unwind happens exactly once.

Additionally: `sysretq` forms selectors `CS=0x33`, `SS=0x2b`, so valid
descriptors at these indexes were added to the GDT, and the TSS was moved to
`0x38`.

3. **The QEMU CPU must match the ISA required by the static binary.** Host glibc
   2.44 is built with an x86-64-v3 minimum: `readelf -n linux-hello` shows
   `x86 ISA needed: x86-64-baseline, x86-64-v2, x86-64-v3`. At `0x428385` in
   `_dl_aux_init` there is the VEX instruction `c5 f9 ef c0`
   (`vpxor %xmm0,%xmm0,%xmm0`). On a normal QEMU boot without `-cpu max`, CPUID
   does not report XSAVE/AVX, the kernel correctly leaves `CR4=0x668` (bit 18
   OSXSAVE clear) and XCR0 disabled — the VEX instruction raises `#UD`
   (`exception 6`, `error=0`, `rip=0x428385`), hence `exit status 134`. In the
   successful test `-cpu max` was used: `CR4=0x40668`, `XCR0=0x7`, `AVX` in
   `cpuid`. The binaries were byte-for-byte identical (SHA-256 `9424c58e...`),
   so the issue was not the build but two different QEMU configurations: the
   `-cpu max` flag was only in the test script. Now `-cpu max` is set once in
   `QEMUFLAGS` in `Makefile`, and `tools/test-lssfwo.sh` picks up the same flags
   via `print-qemuflags`; the test additionally checks for `AVX` in `cpuid`
   output. The kernel was not changed: CPUID/CR4/XCR0 and page checks remain
   enabled.

## Verification

```sh
sh tools/build-linux-progs.sh   # build test programs
sh tools/build-busybox.sh       # build static busybox
sh tools/build-as.sh            # build static GNU as
sh tools/build-tcc.sh           # build static TinyCC
make test-lssfwo               # boot QEMU, run programs and busybox
make test-linux-abi            # old alias for test-lssfwo
make run-headless              # normal boot with the same QEMUFLAGS (-cpu max)
```

If QEMU is started manually, `-cpu max` (or another CPU with XSAVE/AVX) is
mandatory for static glibc programs: they declare the x86-64-v3 requirement in
ELF themselves.

`tools/test-lssfwo.sh` checks:

- `AVX` in `cpuid` — the CPU matches x86-64-v3;
- `secure: ChaCha20(...)` — the DRBG was seeded from RDSEED/RDRAND;
- `/abi-hardening` — getrandom lengths 1/7/8/9/255/512, canary after a partial
  block, invalid pointer/flags, `openat` with AT_FDCWD, absolute paths, valid/
  invalid dirfd and a dirfd that is a file, plus `mkdir → openat(O_CREAT)
  → utimensat → chmod → stat(mode/mtime) → unlink → rmdir`;
- `entry-rdx-ok` — `%rdx == 0` on entry;
- `fb-info-*`/`fb-map-*` and `FBTEST-OK` — framebuffer ABI: metadata, rejection
  of invalid pointers, idempotent mapping, and an actual pixel write;
- `linux glibc: hello from WKernelU4X` — static glibc reached `write(1)`;
- `Kernel: Linux version` and `Uptime: HH:MM:SS` — glibc read the dynamic
  `/proc/version` and `/proc/uptime`; `proc-write-rejected`/
  `proc-unlink-rejected` confirm that these files cannot be overwritten or
  deleted;
- `DEVTEST-OK` and individual `dev-*-ok` — the `/dev` layer, including direct
  `TCGETS2`, `isatty`/`tcgetattr`/`tcsetattr`, and `RTC_RD_TIME`;
- busybox: `uname -a`, `cat /README.txt`, `wc -l`, `ls`, `ls -l`, `date`,
  `head`, `tail`, `echo`, `basename`, `dirname`, `grep`, `find`, `cp`, `mkdir`,
  `touch`, `chmod`, `ls -l` with mode `0600`, `rm`, `rmdir`, `vi` — a real
  static third-party binary; `vi` saves `/mnt/vi-test.txt` via `poll`/
  `ftruncate`/raw termios/VFS, and the `poll-*-ok` and `ftruncate-*-ok` checks
  cover syscalls 7 and 77 separately;
- `SH-FORK-OK`, `SH-WAIT-OK` and `exited with status 0` — `busybox sh` created
  a child via `fork`, ran an external glibc ELF via `execve`, and waited for it
  via `wait4`; this is separate from the NOFORK path `/sh-test.sh`;
- `getcwd-basic`, `getcwd-small-buffer`, `getcwd-badptr` and `getcwd-zero-size` —
  a raw-syscall check of `getcwd()` with errno, which was missing and broke
  static GNU as;
- `/as --version`, assembling `/as-input.s` into `/mnt/as-test.o` and checking
  with `/as-check` — static GNU as works in the system, and `AS-CHECK-OK`
  confirms a valid ELF64 `ET_REL` with the expected `.text`;
- `tcc -nostdlib -run /tcc-input.c`, `tcc-test`, `tcc-libc-test` and building
  `/mnt/tcc-smoke` followed by `run` — TinyCC executes C in-process, compiles a
  raw-syscall demo, links ordinary C with `/tcc/libc.a`, and creates a static ELF
  through the LSSFWO ABI;
- `linux-hello` and `busybox wc -l /README.txt` (twice) — bare command names
  are found via `/bin` without the `run /` prefix;
- `no unsupported linux syscalls during the suite` — no applet hits `-ENOSYS`;
- `write-non-nul-buffer: ok` — output is length-limited and does not read past
  the end of the user buffer;
- `upper echo-probe` — immediate echo from `read(0, ...)` (before program
  output);
- `ECHO-PROBE` — static-pie glibc read serial stdin and executed the command;
- `LSSFWO-SUITE 10/10` and `LSSFWO-SUITE-OK` — the userspace ABI suite passed
  all checks;
- absence of `KERNEL PANIC`;
- `exited with status 0` for all programs, including busybox applets.

## Limitations

- A real dynamic linker/`PT_INTERP` and shared libraries are not supported;
  only static and static-pie ELF64. `/tcc/libc.a` is a static freestanding
  minimum for the guest TinyCC, not a replacement for system glibc.
- Signals, futex, and real threads are implemented as minimal stubs. `clone`
  creates a separate process with a copy of the address space, but
  `CLONE_THREAD`/`CLONE_SIGHAND` are rejected. `errno` is checked as a TLS
  variable in a single process; TLS independence between threads remains
  unverified.
- No vDSO; `clock_gettime`/`getrandom` go through syscalls. `getrandom` has no
  weak fallback: without RDSEED/RDRAND it returns `-ENOSYS`.
- This is an LSSFWO layer on top of the existing WKernelU4X VFS; the original
  `int 0x80` programs and paths (`/hello`, `/README.txt`, `/cfg/...`) are
  preserved.
