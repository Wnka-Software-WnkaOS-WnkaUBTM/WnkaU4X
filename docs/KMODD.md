<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# KmodD

KmodD is the kernel-side loader and daemon for modules passed by WnkaUBTM at
boot.  It is **not** LDSSFWO/LSSFWO and it does not emulate Linux
`init_module`/`delete_module`: the native `int 0x80` ABI, the Linux `syscall`
ABI and the VFS paths are unchanged.

## Handoff from WnkaUBTM

No BootInfo change is needed.  `boot.cfg` already supports up to eight
`module=<filename>` entries; WnkaUBTM loads each file from the ESP root and
passes it in `BootInfo.modules` as a `wnk::ModuleInfo` with an address, size,
name and `kind`.  A `.wkmod` file has `kind == 0`, so KmodD treats it as a
loadable WKMOD image.  `.wpk`/`.img` modules keep their existing `kind` values
and are reported as `other`, not executed.  The shell and `/proc/modules` use
this BootInfo name (the ESP filename), not the informational name stored inside
the WKMOD header.

`make image` puts `kmod_probe.wkmod` and the deliberately corrupt
`kmod_bad.wkmod` on the ESP and adds their `module=` lines to `build/boot.cfg`.

## Building a module

`make kmods` (also part of `make image`) runs `tools/build-kmods.sh`:

```
GNU as  ->  ELF object  ->  GNU ld (modules/kmod.ld)  ->  objcopy -O binary
tools/patch-kmod-checksum.py fills in the FNV-1a checksum
```

`modules/kmod_probe.S` is the reference module.  It uses no libc, no kernel
headers and no relocations against kernel symbols; the only entry point is the
log callback supplied in the context.  Static GNU `as` and TinyCC are also
available as `/as` and `/tcc` (and as bare `as`/`tcc` through `/bin`) inside the
OS, but boot modules are still built on the host because the final WKMOD image
needs `ld` and `objcopy`.

## WKMOD image format

All fields are little-endian.  The image is padded to a multiple of 4096 bytes,
at most 16 KiB.

| Offset | Size | Field |
|-------:|-----:|-------|
| 0      | 8    | magic `WKMOD\0\0\0` |
| 8      | 8    | FNV-1a-64 checksum of the whole image with bytes 8..15 read as zero |
| 16     | 4    | ABI version (currently 1) |
| 20     | 4    | flags (must be 0) |
| 24     | 4    | total size, equal to the file size |
| 28     | 4    | header size (88) |
| 32     | 4    | text offset (0x100) and size |
| 40     | 4    | rodata offset and size |
| 48     | 4    | data offset (0x1000) and size |
| 56     | 4    | init offset |
| 60     | 4    | info offset, 0 when absent |
| 64     | 4    | cleanup offset, 0 when absent |
| 68     | 4    | module name offset |
| 72     | 4    | module name length |
| 76     | 4    | sysdev driver type, or `0xffffffff` for no driver |
| 80     | 2    | driver vendor id (`0xffff` matches any) |
| 82     | 2    | driver device id (`0xffff` matches any) |
| 84     | 4    | reserved (must be 0) |

The fixed flat layout keeps header, code and rodata in the first page and data
in the second.  KmodD copies the blob into a supervisor-only window at
`0x1000000000 + index * 0x10000`, then clears `PTE_WRITE` on the code page
before calling the module (W^X).  The data page stays writable.  No NX, SMEP,
SMAP or reserved-bit check is disabled.

## Module ABI

Every entry point receives a pointer to a 64-byte context in `%rdi`:

| Offset | Size | Field |
|-------:|-----:|-------|
| 0      | 8    | ABI version |
| 8      | 8    | module handle |
| 16     | 8    | `void (*)(const char* text, u64 length)` |
| 24     | 40   | reserved |

The callback uses the System V AMD64 convention: `text` in `%rdi`, `length` in
`%rsi`.  Keep the context pointer in a callee-saved register (`%rbx`) before
setting up those arguments.

* `i64 init(Context*)` must return 0 on success; a non-zero value rejects and
  unloads the module.
* `i64 info(Context*, char* buffer, u64 capacity)` copies its answer into the
  buffer, NUL is appended by KmodD, and the return value is the byte count.
* `void cleanup(Context*)` runs on unload while the code is still mapped.

A module may declare a sysdev driver in its header.  It is registered through
`sysdev::register_module_driver()` only after `init()` succeeds, and unload is
refused while the driver is bound to a device.

## Runtime and introspection

`kmodd::init()` runs after the sysdev registry and VFS are ready.  Boot modules
are loaded synchronously so the shell and `/proc/modules` see a deterministic
state; a high-priority cooperative daemon then owns later work.  Validation
checks every mapped page of the bootloader-provided ranges, bounds the name,
rejects duplicate names, verifies the checksum and entry alignment, and refuses
oversized or unaligned images.

Shell commands:

```
kmod status                 # daemon pid, total/loaded/pending counts
kmod list                   # name, size, state, last result
kmod info <name>            # call the module's info callback
kmod load <name>
kmod unload <name>
```

`kmodd` is an alias for `kmod status`.  Boot-supplied names include the ESP
filename, for example `kmod_probe.wkmod`.  `/proc/modules` is a read-only
dynamic VFS file with one line per module:

```
name size state result
```

## Regression coverage

`make test-lssfwo` checks that:

* the GNU as module loads and its init/info/cleanup callbacks run;
* the corrupt `kmod_bad.wkmod` is rejected with `-22` before any code runs;
* load/unload/reload works and the module driver appears in `dev drivers`;
* `/proc/modules` reports `loaded`, `unloaded` and `failed` states;
* no kernel panic or unsupported Linux syscall occurs during the suite.

Build with `make clean && make test-lssfwo`.  Threads, signals, sockets and
dynamic linking remain outside LSSFWO and are not affected by KmodD.
