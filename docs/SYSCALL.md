<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# WKernelU4X Syscall Interface

This document describes the system call ABI used by ring-3 programs to talk
to the kernel.  The implementation lives in:

| Path | Purpose |
| --- | --- |
| `kernel/include/user/syscall.h` | Syscall numbers, flags, `Stat`/`Dirent` structs, kernel entry points |
| `kernel/src/user/syscall.cpp` | Kernel implementation: descriptor table, pointer validation, dispatch |
| `kernel/user/syscall.h` | User-space inline wrappers (`syscall::open`, `syscall::read`, ...) |
| `kernel/src/user/user.cpp` | Loads ELF64 programs, enters ring 3, forwards `int 0x80` |
| `kernel/src/arch/x86_64/idt.cpp` | Installs vector `0x80` as a DPL-3 interrupt gate |
| `kernel/src/ldssfwo/` | Linux-style driver registry and the char/mem, RTC and fb0 ports |

The shell command `run <path> [args...]` executes a static ELF64 program from
the VFS with a real `argc/argv`.  When the program finishes, the shell prints
its exit status.

Native C programs normally link against [`WBLibC`](WBLIBC.md), a small
freestanding library built only on this `int 0x80` ABI.  It is separate from
the LSSFWO Linux ABI in section 8: different syscall numbers, different
error convention and different startup code.

---

## 1. Calling convention

A user program calls the kernel with the `int $0x80` instruction:

| Register | Meaning |
| --- | --- |
| `rax` | Syscall number (see the table below) |
| `rdi` | Argument 1 |
| `rsi` | Argument 2 |
| `rdx` | Argument 3 |
| `rax` (after) | Return value |

There are no fourth, fifth, or sixth arguments: every syscall takes at most
three machine words.  Larger values (paths, buffers, structs) are passed as
pointers to user memory.

The kernel does **not** clobber the general-purpose registers other than `rax`.
It does not guarantee `rcx`, `r11`, or flags across the call (the CPU saves
them for the interrupt, but software should treat the call like a normal C
function call and not rely on them).

```asm
; write(1, msg, len)
mov $1, %rax        ; SYS_WRITE
mov $1, %rdi        ; fd = stdout
lea msg(%rip), %rsi ; buffer
mov $5, %rdx        ; length
int $0x80
; result in %rax
```

### Error convention

Every syscall returns a signed 64-bit value in `rax`.

* `0` or a positive value: success (the meaning depends on the call).
* `-1` (all bits set): failure.

There is no `errno` yet.  `open` returns `-1` for a missing file, `read` returns
`-1` for an invalid descriptor, and so on.  The only exception is `getchar`,
which uses `-1` to mean "no key is currently buffered".

Path strings are NUL-terminated and limited to 255 characters plus the
terminator (`vfs::NAME_CAPACITY = 256`).  Longer strings are rejected with
`-1`.

### Pointer validation

Every pointer received from ring 3 goes through
`user::valid_user_range(address, length)`, which checks that the whole range

* lies between `paging::USER_BASE` and `paging::USER_LIMIT`,
* and is actually mapped in the current user page tables.

No syscall dereferences an unchecked user pointer.  I/O calls are additionally
limited to 1 MiB per call (`MAX_IO`).

---

## 2. Syscall table

| # | Name | Arguments (`rdi`, `rsi`, `rdx`) | Returns |
| --- | --- | --- | --- |
| 0 | `SYS_EXIT` | `status` | does not return |
| 1 | `SYS_WRITE` | `fd`, `buffer`, `length` | bytes written, or -1 |
| 2 | `SYS_YIELD` | – | 0 |
| 3 | `SYS_SLEEP` | `milliseconds` | 0 |
| 4 | `SYS_OPEN` | `path`, `flags`, `mode` | fd (>= 3), or -1 |
| 5 | `SYS_CLOSE` | `fd` | 0, or -1 |
| 6 | `SYS_READ` | `fd`, `buffer`, `length` | bytes read, 0 at EOF, or -1 |
| 7 | `SYS_LSEEK` | `fd`, `offset`, `whence` | new offset, or -1 |
| 8 | `SYS_STAT` | `path`, `Stat*` | 0, or -1 |
| 9 | `SYS_MKDIR` | `path` | 0, or -1 |
| 10 | `SYS_UNLINK` | `path` | 0, or -1 |
| 11 | `SYS_RMDIR` | `path` | 0, or -1 |
| 12 | `SYS_CHDIR` | `path` | 0, or -1 |
| 13 | `SYS_GETCWD` | `buffer`, `size` | path length (without NUL), or -1 |
| 14 | `SYS_READDIR` | `dirfd`, `Dirent*`, `size` | 1 entry, 0 at end, or -1 |
| 15 | `SYS_TRUNCATE` | `path`, `length` | 0, or -1 |
| 16 | `SYS_TICKS` | – | milliseconds since boot |
| 17 | `SYS_GETPID` | – | current task id, or -1 |
| 18 | `SYS_GETCHAR` | – | character (0..255), or -1 if empty |

### Reserved file descriptors

| fd | Meaning |
| --- | --- |
| 0 | stdin (reserved; no read syscall is attached to it yet) |
| 1 | stdout (kernel console) |
| 2 | stderr (kernel console) |
| 3..15 | dynamic descriptors returned by `open` (13 slots) |

`SYS_READ` does not accept fd 0.  Keyboard input is available through
`SYS_GETCHAR`.  A program can open at most 13 files or directories at once.

---

## 3. Call details

### `SYS_EXIT` — terminate the program

```
SYS_EXIT(status)
```

Ends the current user program, releases all open descriptors, unmaps the
program's pages, and returns control to the shell, which prints
`exited with status N`.  The status is a signed integer; the shell treats
`128 + signal`-style values (for example `-130` after Ctrl+C) like a normal
status.

### `SYS_WRITE` — write to the console or a file

```
long write(int fd, const void* buffer, usize length)
```

* `fd == 1` or `fd == 2`: writes directly to the kernel console (serial and
  framebuffer) and flushes the console batch.  This works even for a program
  that has no open files.
* `fd >= 3`: writes to the open file.  The descriptor must have been opened
  with write access (`O_WRONLY` or `O_RDWR`).  When `O_APPEND` was used, the
  write always goes to the current end of the file; otherwise it goes to the
  descriptor's offset and advances it.
* Returns the number of bytes written (equal to `length`), or `-1` on error.

The write is mirrored to FAT32 immediately when the file lives on a mounted
disk volume.

### `SYS_YIELD` / `SYS_SLEEP` — scheduling

```
void yield(void)
void sleep(u32 milliseconds)
```

`yield` gives the scheduler a chance to run another kernel task.  `sleep`
marks the current task as sleeping for approximately `milliseconds` and yields;
the PIT (100 Hz by default) counts the delay down.  Both return `0`.

### `SYS_OPEN` — open or create a file or directory

```
int open(const char* path, int flags, int mode)
```

`mode` is accepted for POSIX compatibility and currently ignored.  `path` may
be absolute (`/mnt/p1/file.txt`) or relative to the current directory.

Flags (OR them together):

| Flag | Value | Meaning |
| --- | --- | --- |
| `O_RDONLY` | `0` | read-only |
| `O_WRONLY` | `1` | write-only |
| `O_RDWR` | `2` | read and write |
| `O_CREAT` | `0x0040` | create the file if it is missing |
| `O_TRUNC` | `0x0200` | truncate to zero on open (write access required) |
| `O_APPEND` | `0x0400` | every write goes to the end of the file |
| `O_DIRECTORY` | `0x10000` | fail if the path is not a directory |

Notes:

* `O_CREAT` creates a file, not a directory.  Use `mkdir` for directories.
* Directories can only be opened read-only.  Use `readdir` to enumerate them.
* Opening an existing file with `O_TRUNC` and write access clears it.
* On success `open` returns the lowest free descriptor in `3..15`.

### `SYS_CLOSE` — close a descriptor

```
int close(int fd)
```

Releases the descriptor.  The file itself stays in the VFS (and on disk).
Returns `0`, or `-1` for an invalid descriptor.  All descriptors are closed
automatically when the program exits.

### `SYS_READ` — read from a file

```
long read(int fd, void* buffer, usize length)
```

* Only regular files can be read; a directory descriptor returns `-1`.
* Reads from the descriptor's current offset and advances it.
* Returns the number of bytes transferred, `0` at end of file, or `-1` on
  error (bad fd, write-only fd, unmapped buffer, `length > 1 MiB`).

### `SYS_LSEEK` — move the file offset

```
long lseek(int fd, long offset, int whence)
```

| `whence` | Base |
| --- | --- |
| `SEEK_SET` (0) | beginning of the file |
| `SEEK_CUR` (1) | current offset |
| `SEEK_END` (2) | file size |

Returns the new absolute offset, or `-1` if the result would be negative or
the descriptor is invalid / a directory.  Seeking past the end is allowed;
a following write zero-fills the gap.

### `SYS_STAT` — file metadata

```
int stat(const char* path, Stat* info)
```

Fills a `syscall::Stat` (24 bytes):

```cpp
struct Stat {
    u64 size;      // offset 0: file size in bytes (0 for directories)
    u32 type;      // offset 8: S_IFREG (0x8000) or S_IFDIR (0x4000)
    u32 mode;      // offset 12: type bits plus permissions (0100644 / 040755)
    u32 cluster;   // offset 16: first FAT32 cluster (0 on RamFS)
    u32 links;     // offset 20: always 1
};
```

Returns `0`, or `-1` if the path does not exist or `info` is not writable.

### `SYS_MKDIR` / `SYS_UNLINK` / `SYS_RMDIR`

```
int mkdir(const char* path)
int unlink(const char* path)
int rmdir(const char* path)
```

* `mkdir` creates a directory.  Missing parents are **not** created by this
  syscall; create them one level at a time (`mkdir("/a")`, then
  `mkdir("/a/b")`).  It fails with `-1` if the path already exists.
* `unlink` removes a regular file.  Directory removal uses `rmdir`.
* `rmdir` removes an empty directory only.  A non-empty directory returns
  `-1`; remove its contents first.

All three mirror the change to FAT32 (directory entry plus cluster chain) when
the path is on a mounted volume.

### `SYS_CHDIR` / `SYS_GETCWD`

```
int chdir(const char* path)
long getcwd(char* buffer, usize size)
```

`chdir` changes the process working directory.  Relative paths in every other
syscall are resolved against it.  `getcwd` writes the absolute path including
the trailing NUL and returns the length **without** the NUL.  If `size` is too
small it returns `-1` and leaves the buffer unusable.

### `SYS_READDIR` — enumerate a directory

```
int readdir(int dirfd, Dirent* entry, usize size)
```

`dirfd` must be a directory opened with `open`.  Each call fills one entry and
advances the descriptor's offset:

* returns `1` — an entry was copied;
* returns `0` — end of directory;
* returns `-1` — invalid descriptor, not a directory, or `size` smaller than
  `sizeof(Dirent)`.

```cpp
struct Dirent {
    char name[256];  // offset 0: NUL-terminated entry name, no path
    u32 type;        // offset 256: DT_FILE (1) or DT_DIR (2)
    u32 size;        // offset 260: file size (0 for directories)
    u64 reserved;    // offset 264: zero padding
};                   // sizeof == 272
```

There are no synthetic `.` and `..` entries; the VFS only returns real
children.  Use `chdir("..")` or `getcwd` to navigate upwards.

### `SYS_TRUNCATE` — resize a file

```
int truncate(const char* path, usize length)
```

Shrinks or grows a regular file to `length` bytes.  Growing zero-fills the new
region.  Returns `0`, or `-1` on error.  The change is synced to FAT32 when the
file is disk-backed.  The length is capped at 16 MiB per call.

### `SYS_TICKS` — uptime

```
u64 ticks(void)
```

Returns milliseconds elapsed since the PIT was initialised
(`timer::ticks() * 1000 / timer::frequency()`).  Useful for timeouts and
benchmarks inside a user program.

### `SYS_GETPID` — task id

```
int getpid(void)
```

Returns the id of the kernel task that entered ring 3.  In the current
single-program execution model this is normally `0`; it becomes meaningful
once user programs run as independent tasks.

## 4. Error codes (core/error.h)

New plain `u32` error codes:

| Code | Meaning |
|---|---|
| OK = 0x00 | success |
| PERM = 0x01 | operation not permitted |
| NOENT = 0x02 | no such file or directory |
| IO = 0x05 | input/output error |
| BADF = 0x09 | bad file descriptor |
| NOMEM = 0x0C | out of memory |
| ACCES = 0x0D | permission denied |
| FAULT = 0x0E | bad address |
| BUSY = 0x10 | device or resource busy |
| EXIST = 0x11 | file exists |
| XDEV = 0x12 | cross-device link |
| NODEV = 0x13 | no such device |
| NOTDIR = 0x14 | not a directory |
| ISDIR = 0x15 | is a directory |
| INVAL = 0x16 | invalid argument |
| NFILE = 0x17 | too many open files |
| MFILE = 0x18 | too many open files in system |
| NOSPC = 0x1C | no space left on device |
| ROFS = 0x1E | read-only filesystem |
| RANGE = 0x22 | value too large (ERANGE) |
| NOTEMPTY = 0x27 | directory not empty |
| NOTSUP = 0x5F | operation not supported |

`last_error()` reports the most recent VFS/fat32 failure code; `clear_error()` resets it.

---

## 5. How a syscall is serviced

1. The program executes `int $0x80`.
2. The IDT entry installed by `idt::init()` is a DPL-3 interrupt gate, so the
   CPU switches to the kernel stack saved by `gdt::set_kernel_stack()` and
   enters `isr_128` (`kernel/src/arch/x86_64/isr.S`).
3. `isr_dispatch()` (`kernel/src/arch/x86_64/idt.cpp`) sees vector 128 and calls
   `user::handle_syscall(frame)`.
4. `user::handle_syscall()` forwards the saved register frame to
   `syscall::handle()` in `kernel/src/user/syscall.cpp`.
5. `syscall::handle()` validates arguments, performs the operation through the
   VFS, writes the result back into `frame->rax`, and returns.
6. `isr_common` returns to ring 3.  If the syscall was `SYS_EXIT`, the frame's
   user state has been marked for unwinding and control returns to
   `user::exec()` instead.

All syscalls currently run with interrupts enabled only as the interrupt gate
allows; they are not preemptible and should complete quickly.  Long FAT32
operations (for example a large `write` to a mounted volume) can take a
noticeable amount of time and are performed synchronously.

---

## 6. Adding a new syscall

1. Pick the next free number in `kernel/include/user/syscall.h` and add a
   `constexpr int SYS_*`.
2. Add the user-facing wrapper in `kernel/user/syscall.h`:

   ```cpp
   inline long mycall(long arg) {
       return invoke(SYS_MYCALL, arg);
   }
   ```

3. Add a `do_mycall()` helper in `kernel/src/user/syscall.cpp`, validate every
   user pointer with `user::valid_user_range()`, and return `u64(-1)` on error.
4. Add a `case SYS_MYCALL:` branch in `syscall::handle()`.
5. Document the call in this file (arguments, return value, failure cases).
6. Add a test to `kernel/user/systest.cpp` and run it with
   `run /systest` under QEMU.

Keep the argument list to three register-sized values.  If a call needs more
data, pass a pointer to a plain-old-data struct (`Stat` and `Dirent` are
examples) and define the struct in `kernel/include/user/syscall.h` so both the
kernel and user programs see the same layout.  Keep such structs free of
pointers and virtual functions, and make sure the user and kernel builds use
the same alignment (they currently do: both are x86-64 SysV).

---

## 7. Current limitations

* The native `int 0x80` ABI has no `errno`, `fork`, `exec`, `wait`, pipes,
  sockets, or signals.  Section 8 documents the separate LSSFWO Linux ABI,
  which does provide process creation and pipes; sockets and signals remain
  deferred there too.
* The native ABI runs one user program at a time; `getpid` is always the
  shell's task.  LSSFWO can keep a forked child and a waiting parent resident.
* Maximum 13 open descriptors per program, 1 MiB per read/write call.
* Paths are limited to 255 bytes; the VFS itself holds at most 512 nodes.
* Permissions are reported by `stat` but not enforced: any program can read or
  write any file it can open.
* Mounting, formatting, and partition management are shell commands, not
  syscalls.  A user program cannot call `mount()` or `mkfs()`.
* Data is cached in RAM.  FAT32 writes are mirrored immediately, but the whole
  VFS (including RamFS changes) is volatile and disappears on reboot.
* `SYS_GETCHAR` reads the PS/2 buffer only; there is no COM1 input syscall.

---

## 8. LSSFWO (Linux Sub-System For WnkaOS)

In addition to the native `int 0x80` ABI above, the kernel implements LSSFWO:
the x86-64 Linux `syscall` ABI for static and static-pie glibc programs.  See
[`GLIBC_PORT.md`](GLIBC_PORT.md) for the full status.  Key points:

* Syscall numbers follow the Linux x86-64 table (`write=1`, `fstat=5`,
  `exit_group=231`, ...); arguments are `rdi, rsi, rdx, r10, r8, r9`.
* Errors are returned as `-errno`, and glibc `errno`/TLS use
  `arch_prctl(ARCH_SET_FS)`.
* fd `0` reads the PS/2 keyboard **or** the serial console; `1`/`2` write to the
  console.  `read(0, ...)` is a canonical line-oriented terminal: bytes are
  echoed as they arrive (CR → LF, backspace erases), and the call returns when
  the line is complete.
* `brk`, `mmap`, `munmap` and `mprotect` provide the heap arenas.  ELF images
  still load near `0x400000`, but anonymous mappings come from the upper part
  of the canonical low half (`USER_BASE` .. `USER_LIMIT`).
* `clone`, `fork`, `vfork`, `execve` and `wait4` are real process syscalls, not
  in-process substitutions.  `fork` eagerly copies user pages into a fresh
  PML4 and clones the fd table; `vfork` shares the address space until exec or
  exit.  `execve` enters the new image with Linux process-entry registers, and
  `wait4` reaps the child's status.  `set_tid_address`/`clear_child_tid` are
  wired into child exit.  `CLONE_THREAD`, `CLONE_SIGHAND` and an explicit child
  stack are rejected with `-EINVAL`; threads and signals remain deferred.
* `SYS_FB_INFO` (1000) and `SYS_FB_MAP` (1001) expose the boot GOP framebuffer:
  the first writes `{phys_base, width, height, stride, pixel_format,
  size_bytes}`, the second maps that physical memory at a stable user address
  and optionally returns the address through a user pointer.  The compositor
  is temporarily removed; the console owns the GOP framebuffer directly and
  no surface/window syscalls are exposed.  The static `/x11-hello` client uses
  a small user-space Xlib-style shim over these two syscalls; see
  [`X11.md`](X11.md).
* `getrandom` uses a ChaCha20 DRBG seeded from RDSEED/RDRAND.  With no
  hardware entropy it returns `-ENOSYS` instead of weak bytes.  `GRND_NONBLOCK`
  and `GRND_INSECURE` are accepted; `GRND_RANDOM` is rejected with `-EINVAL`
  because there is no separate blocking pool or entropy accounting.
* `openat` honours `AT_FDCWD` and relative paths against a directory `dirfd`.
  Absolute paths ignore `dirfd`; a bad fd gives `-EBADF`, a non-directory fd
  gives `-ENOTDIR`, an empty path gives `-ENOENT`, and `"file/"` gives
  `-ENOTDIR`.  `..` is clamped at the VFS root.  `absolute_at_path()` in
  `syscall.cpp` is the shared primitive for all `*at()` calls: `mkdirat`,
  `unlinkat` (including `AT_REMOVEDIR`), `newfstatat`, `fchmodat` and
  `utimensat`.  Plain `mkdir`/`rmdir`/`unlink`/`chmod` are their `AT_FDCWD`
  forms, share the same VFS nodes and return `-errno`.
* fd 0/1/2 are real descriptors backed by the console.  `dup`/`dup2`/`dup3`
  and `fcntl(F_DUPFD|F_GETFD|F_SETFD|F_GETFL|F_SETFL)` operate on shared open
  file descriptions, so duplicates share the file offset and status flags and
  `dup2(fd, 1)` redirects `write(1, ...)`.  Each task can own a separate fd
  table; the native ABI keeps using the embedded default table.
* `pipe`/`pipe2` create a 4096-byte ring buffer exposed as two `DeviceOps`
  ends.  `O_NONBLOCK` returns `-EAGAIN`, a full pipe returns a short write,
  closed readers give `-EPIPE`, and a closed writer gives EOF (0).
* VFS nodes carry POSIX `mode` and `atime/mtime/ctime`.  `chmod`/`fchmodat`
  update permissions; `utimensat` accepts explicit times, `UTIME_NOW`,
  `UTIME_OMIT` and a NULL times pointer (busybox `touch`).  Dynamic `/proc`
  and `/dev` shims reject metadata changes.
* `/proc/version` and `/proc/uptime` are read-only dynamic VFS files registered
  by `procfs::init()`: their contents are regenerated on `open`, `stat` and
  `read`, survive root switches, and reject writes/unlink with `-EACCES`/`-EPERM`.
* `/dev/null`, `/dev/zero`, `/dev/random`, `/dev/urandom`, `/dev/tty` and
  `/dev/rtc` are VFS nodes with `DeviceOps` registered by `devices::init()` and
  recreated on root switches.  fds `0/1/2` and `/dev/tty` share one `tty`
  module.  `ioctl` supports `TCGETS`/`TCSETS*` and `TCGETS2`/`TCSETS2*` (glibc
  2.44 uses the `termios2` requests), plus `KDSETMODE` with `KD_GRAPHICS`/
  `KD_TEXT` for framebuffer ownership handoff; `/dev/rtc` supports `RTC_RD_TIME`.
  These are Linux-like ABI shims over existing drivers, not Linux driver ports.
* `time()` and `CLOCK_REALTIME` are anchored to the CMOS RTC and then advance
  with the monotonic timer; `CLOCK_MONOTONIC` remains uptime.
* `run <path> [args...]` passes real `argc/argv` and `AT_EXECFN` to static ELF
  programs, so third-party binaries such as busybox applets can run.
* `write(1|2, ...)` is length-bounded end to end.  `log::write()` used to call
  `console::puts()` and scan for NUL, so a non-terminated user buffer could
  fault at the unmapped page just above the initial stack; it now calls
  `console::write(data, len)`.
* LDSSFWO (Linux Drivers Sub-System For WnkaOS) adds a kernel-side driver
  registry with Linux-like `file_operations`, separate from both LSSFWO and
  KmodD.  The ports cover the `drivers/char/mem.c` subset (`/dev/ldssfwo0`
  and `/dev/ldssfwo1`), CMOS RTC (`/dev/ldssfwo2`) and the standard `/dev/fb0`
  framebuffer.  Normal Linux `open/read/write/lseek/ioctl/close` operate on
  them, and `mmap` on an LDSSFWO fd dispatches to the driver's `mmap` callback.
  Syscalls `1100` (`INFO`), `1101` (`LIST`), `1102` (`OPEN`) and `1103`
  (`IOCTL`) provide discovery and name-based open.  See
  [`LDSSFWO.md`](LDSSFWO.md).
* KmodD is a separate kernel-side loader for WnkaUBTM boot modules.  It uses its
  own WKMOD image format (built with GNU as) and a supervisor-only mapping; no
  Linux `init_module`/`delete_module` syscall is emulated and no LSSFWO syscall
  number is reserved for it.  See [`KMODD.md`](KMODD.md).
* The native ABI is unchanged: existing WKernelU4X programs still use `int 0x80`
  and the same selectors/paths.
