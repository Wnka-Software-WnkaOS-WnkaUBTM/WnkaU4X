<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# LDSSFWO — Linux Drivers Sub-System For WnkaOS

LDSSFWO is a kernel-side driver framework with Linux-style `file_operations`
semantics. It is **not** a second user ABI: normal `open`, `read`, `write`,
`lseek`, `ioctl`, `mmap` and `close` syscalls keep working. Four extra syscalls
only add driver discovery and opening a registered driver by name.

## Boundaries

| Subsystem | Role | Does not do |
| --- | --- | --- |
| LSSFWO | x86-64 Linux `syscall` ABI for static glibc programs | Native driver registration |
| LDSSFWO | Linux-style driver registry and file operations | Dynamic linker, modules, Linux headers |
| KmodD | WKMOD boot-module loader passed by WnkaUBTM | `init_module`/`delete_module` syscalls |
| WBLibC | Native `int 0x80` C library | Linux syscall numbers and driver ABI |

KmodD and LDSSFWO remain independent. A module may publish a driver through
the kernel registry, but no Linux module syscall is exposed.

## Layout

| Path | Purpose |
| --- | --- |
| `kernel/include/ldssfwo/ldssfwo.h` | Public driver API, ioctl encoding, ABI structs |
| `kernel/src/ldssfwo/ldssfwo.cpp` | Driver/file registry and lifecycle helpers |
| `kernel/src/ldssfwo/drivers/mem_char.cpp` | First port: Linux `drivers/char/mem.c` subset |
| `kernel/src/ldssfwo/drivers/rtc_char.cpp` | Linux `drivers/rtc/rtc-cmos.c` subset |
| `kernel/src/ldssfwo/drivers/fb_char.cpp` | Linux `drivers/video/fbdev` / `/dev/fb0` subset |
| `kernel/include/user/syscall.h` | `SYS_LDSSFWO_*` numbers and user-visible structs |
| `kernel/src/user/syscall.cpp` | syscall dispatch and fd-table integration |
| `linux-progs/ldssfwo_test.c` | Static glibc regression test for the char/mem port |
| `linux-progs/ldssfwo_rtc_fb_test.c` | Static glibc regression test for RTC and fb0 |

## Driver API

A driver supplies a Linux-like `FileOperations` table:

```cpp
struct FileOperations {
    int (*open)(File* file);
    int (*release)(File* file);
    i64 (*read)(File* file, u8* buffer, usize length);
    i64 (*write)(File* file, const u8* buffer, usize length);
    i64 (*ioctl)(File* file, u64 request, u64 argument);
    i64 (*lseek)(File* file, i64 offset, int whence);
    i64 (*mmap)(File* file, u64 address, usize length, u64 offset, u64* out);
};
```

Callbacks return zero, a byte count, or a negative Linux errno. Missing
callbacks report `-ENOSYS` or `-ENOTTY`; the registry never dereferences a
null callback. `File` carries `private_data`, `offset` and access flags, so
`dup()`/`dup2()` share driver state and `close()` runs `release()` exactly once.

## Syscalls

These numbers are outside the Linux table and outside the LSSFWO framebuffer
range (`1000`/`1001`). They use the same x86-64 `syscall` gate as LSSFWO.

| # | Name | Arguments | Returns |
| --- | --- | --- | --- |
| 1100 | `SYS_LDSSFWO_INFO` | `LdssfwoInfo* out` | `0` or `-EFAULT` |
| 1101 | `SYS_LDSSFWO_LIST` | `LdssfwoDriverInfo* out`, `capacity` | driver count or `-EFAULT` |
| 1102 | `SYS_LDSSFWO_OPEN` | `const char* name`, `flags` | fd or `-errno` |
| 1103 | `SYS_LDSSFWO_IOCTL` | `fd`, `request`, `argument` | driver result or `-errno` |

`LdssfwoInfo` is 16 bytes: `{version, driver_count, max_drivers, flags}`.
`LdssfwoDriverInfo` is 48 bytes: a 32-byte name, `major`, `minor`, `flags`,
`reserved` and a 64-bit capability mask. Capability bits are `read=1`,
`write=2`, `ioctl=4`, `lseek=8`, `mmap=16`.

Every user pointer is validated with `user::valid_user_range()` before it is
dereferenced. A zero `capacity` is a valid empty query.

## First port: `drivers/char/mem.c` subset

The first port keeps Linux semantics with native kernel APIs (no Linux
headers, no copied kernel structs). It registers two drivers:

| Driver | Linux major/minor | VFS node | Behavior |
| --- | --- | --- | --- |
| `ldssfwo_null` | 1/3 | `/dev/ldssfwo0` | `read` returns EOF, `write` discards, `lseek` returns 0 |
| `ldssfwo_zero` | 1/5 | `/dev/ldssfwo1` | `read` returns zeros, `write` discards, `lseek` moves the offset |

Both return `-ENOTTY` for ioctl, matching a driver with no ioctl handler. The
existing `/dev/null`, `/dev/zero`, `/dev/rtc` and other shims are untouched;
the LDSSFWO nodes are parallel devices intended to exercise the new driver
model.

## Second port: CMOS RTC

`kernel/src/ldssfwo/drivers/rtc_char.cpp` ports the read-only part of Linux
`drivers/rtc/rtc-cmos.c` over the existing CMOS driver. It registers
`ldssfwo_rtc` (major 10, minor 0) at `/dev/ldssfwo2`:

* `read()` returns the Unix timestamp as a little-endian `u32`.
* `ioctl(RTC_RD_TIME, struct rtc_time*)` fills the Linux `rtc_time` layout.
* `ioctl(RTC_SET_TIME, ...)` returns `-EINVAL` because the CMOS clock is not
  written by this port.
* `lseek()` returns `-ESPIPE`, like a Linux RTC character device.

No Linux header is included in the kernel: the ioctl number is encoded with
LDSSFWO's `_IOC` helpers and the 36-byte `rtc_time` layout is checked with a
`static_assert`.

## Third port: `/dev/fb0`

`kernel/src/ldssfwo/drivers/fb_char.cpp` exposes the GOP framebuffer with Linux
framebuffer semantics. It registers `ldssfwo_fb0` (major 29, minor 0) at the
standard `/dev/fb0` path:

* `FBIOGET_VSCREENINFO` fills a 160-byte `fb_var_screeninfo`; geometry comes
  from the UEFI handoff and 32-bit RGB/BGR channel offsets are derived from the
  GOP pixel format.
* `FBIOGET_FSCREENINFO` fills an 80-byte `fb_fix_screeninfo` with the physical
  framebuffer address, size and line length.
* `FBIOPUT_VSCREENINFO` returns `-EINVAL` because GOP geometry is fixed after
  handoff; `FBIOBLANK` is accepted without changing console state.
* `read`/`write` return a short count at the end of the screen and `lseek`
  addresses a byte-offset window into the framebuffer; `mmap(NULL, length, ...,
  fd, 0)` maps it at the stable LSSFWO user address.

The `mmap` callback is reached from the normal Linux `mmap` syscall when the fd
belongs to an LDSSFWO driver. Anonymous mappings and fds from other subsystems
keep their existing path.

A glibc program can use either path:

```c
int fd = open("/dev/ldssfwo0", O_RDWR);
write(fd, "discard", 7);
int zero = syscall(SYS_LDSSFWO_OPEN, "ldssfwo_zero", O_RDWR);
```

## Regression test

`tools/test-lssfwo.sh` runs `/ldssfwo-test` and `/ldssfwo-rtc-fb-test` and
checks:

- `ldssfwo-info-abi: ok` and `ldssfwo-list-drivers: ok` — discovery ABI;
- `ldssfwo-info-badptr: ok` and `ldssfwo-open-badname: ok` — validated errors;
- `ldssfwo-null-*: ok` — Linux null-device semantics;
- `ldssfwo-zero-*: ok` — Linux zero-device semantics and syscall-based open;
- `ldssfwo-rtc-*: ok` — Linux `rtc_time` and epoch reads;
- `ldssfwo-fb-*: ok` — Linux fb ioctls, byte access and `mmap`;
- `LDSSFWO-OK` and `LDSSFWO-RTC-FB-OK` — all three ports passed.

The suite markers remain `LSSFWO-SUITE 10/10` and `LSSFWO-SUITE-OK`.

## Limitations

- Registration happens at boot, not through a module syscall.
- No `request_irq`, DMA, block layer, tty layer or device-tree port is included.
- The RTC port is read-only; the framebuffer port does not change GOP modes.
- `ioctl` request decoding uses the Linux `_IOC` layout but drivers must
  validate their own argument sizes.
- LDSSFWO does not change the native `int 0x80` ABI or WBLibC.
