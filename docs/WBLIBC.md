<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# WBLibC — Wnka Basic Library for C

WBLibC is a static C library for the **native** WKernelU4X ABI. It is not a
"second Linux" and not a replacement for LSSFWO: it works only through
`int 0x80` and syscall numbers `0..18`, described in [`SYSCALL.md`](SYSCALL.md).

Why it exists:
- the kernel should be usable for its own programs, not only for host-built
  glibc ELFs under the Linux ABI;
- a native program gets a normal `int main(int, char**)`, `.bss`, and an `exit`
  call without glibc, a dynamic linker, or `PT_INTERP`;
- the Linux layer remains fully independent: `kernel/src/user/syscall.cpp`,
  `linux-progs/`, and `tools/build-linux-progs.sh` are unchanged.

## Boundary with LSSFWO

| | WBLibC | LSSFWO |
| --- | --- | --- |
| Kernel entry point | `int $0x80` | `syscall` / `sysretq` |
| Numbers | `0..18` (native) | Linux x86-64 + `1000/1001` |
| Errors | `-1` | `-errno` |
| Types | `WbStat`, `WbDirent` | `struct Stat`, `Dirent`, and glibc types |
| Loader | WBLibC `crt0.o` | glibc `_start` / static-pie relocation |
| Dependencies | `libwblibc.a` only | host glibc, `linux-progs/` |

Both libraries can coexist in one image, but they share no code, headers, or
ABI wrappers.

## What is included

- `wblibc/include/wblibc.h` — syscall numbers, `open` flags, `WbStat`,
  `WbDirent`, prototypes, and short aliases (`printf`, `puts`, `strlen`, ...).
- `wblibc/src/syscalls.c` — a single `int $0x80` call and wrappers:
  `wb_exit`, `wb_yield`, `wb_sleep`, `wb_open`, `wb_close`, `wb_read`,
  `wb_write`, `wb_lseek`, `wb_stat`, `wb_mkdir`, `wb_unlink`, `wb_rmdir`,
  `wb_chdir`, `wb_getcwd`, `wb_truncate`, `wb_readdir`, `wb_ticks`,
  `wb_getpid`, `wb_getchar`.
- `wblibc/src/string.c` — `wb_strlen`, `wb_strcpy`, `wb_strcmp`,
  `wb_memcpy`, `wb_memset`, `wb_memcmp`.
- `wblibc/src/format.c` — `wb_printf`/`wb_vprintf` with `%s`, `%c`, `%d`, `%i`,
  `%u`, `%x`, `%X`, `%p`, `%%`, and the `l` prefix.
- `wblibc/src/start.S` — `_start`: takes `argc/argv` from the kernel's initial
  stack, clears `.bss`, aligns the stack, calls `main`, then `SYS_EXIT`.
- `wblibc/linker.ld` — fixed load address `0x0000004000000000` and the
  `__wblibc_bss_start` / `__wblibc_bss_end` symbols.

## Build

```sh
make wblibc          # library + demo only
make image           # image with all programs
make test-lssfwo     # full suite, including /wbhello
```

`tools/build-wblibc.sh` builds everything with `-ffreestanding -fno-builtin
-fno-stack-protector -fno-pic -fno-pie -mcmodel=large -mno-sse -mno-red-zone`.
Ready-made artifacts:

- `build/wblibc/libwblibc.a` — the library itself;
- `build/wblibc/crt0.o` — the startup stub;
- `initrd/wblibc/` — a copy of the archive, `crt0.o`, the linker script, and the
  header in the VFS;
- `initrd/programs/wbhello` — an `int main(...)` demo runnable as `run /wbhello`.

Minimal program example:

```c
#include "wblibc.h"

int main(int argc, char** argv) {
    printf("argc=%d argv0=%s\n", argc, argv[0]);
    return 0;
}
```

## Working with the guest TinyCC

Yes, `tcc` can link programs with WBLibC. The image contains ready-made
`/wblibc/crt0.o`, `/wblibc/libwblibc.a`, and `/wblibc/include/wblibc.h`, so the
guest command looks like this:

```sh
tcc -nostdlib -static -Wl,-e,_start -I/wblibc/include \
    -o /mnt/tcc-wblibc /tcc-wblibc-test.c \
    /wblibc/crt0.o /wblibc/libwblibc.a
run /mnt/tcc-wblibc
```

or simply `tcc-wblibc-test` — this command compiles and immediately runs the
demo.

Important: TinyCC has no `-T` support, so it does not apply `wblibc/linker.ld`.
The `__wblibc_bss_start`/`__wblibc_bss_end` symbols in `crt0.o` are declared
**weak**: with a host-GCC build the linker script defines them strongly and
`.bss` is cleared explicitly; when linked through TCC they become zero, the
clearing loop is skipped, and fresh user pages are already zero. A separate
`tcc` build of the library is unnecessary.

## Regression

`tools/test-lssfwo.sh` runs `run /wbhello` and requires:

- `WBLIBC-OK argc=1 argv0=/wbhello` — crt0 reads the initial stack correctly;
- `WBLIBC pid=<...> ticks=<...> hex=1234` — SysV formatting and native syscalls;
- `exited with status 0` — `main` returned 0 and `wb_exit` terminated the
  process.

A separate `TCC-WBLIBC-OK ... hex=abcd` block checks that the guest TinyCC
links `/tcc-wblibc-test.c` with `/wblibc/libwblibc.a` without `-T` and with no
unresolved references.

This test does not use the `syscall` gate and adds no Linux syscalls, so the
marker `no unsupported linux syscalls during the suite` remains accurate.
