<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# WnkaOS installer

The installation media is a self-contained 128 MiB FAT image
(`build/esp.img`).  It boots WnkaUBTM, the kernel and `initrd.tar`, and carries
`winst.tar` with everything the target needs.  The kernel mounts `winst.tar`
as a second initrd at `/install_files`, so the installer can stream the
payload to disk without copying large files into the 32 MiB heap.

## Installing from the console shell

```text
install sda -y
```

Without `-y` the installer prints the target size and layout and asks for
`yes`.  After confirmation it can interactively collect accounts in
`level:name:password` form (empty line finishes) and asks for the active user.
The target must be at least 256 MiB; the 128 MiB installation media is
therefore never a valid target.

Create accounts during installation:

```text
install sda -y -u root:alice:rootpass123 -u user:bob:bobpass123 -a alice
```

Options:

- `-y` - do not ask for confirmation.
- `-n N` - split the space after the ESP into `N` equal data partitions
  (`N` = 1..8, default 1).
- `-u level:name:password` - create an account (repeatable, max 8).
- `-a name` - active login user (default: first created account).

`-n` example:

```text
install sda -y -n 2
```

creates `p1` (ESP), `p2` (DATA, system/accounts) and `p3` (DATA2).  This is
the console equivalent of the wizard's "how many partitions" page; the GUI
will pass the same value to `installer::install()`.

`install sda -y` with no `-u` is valid for automated installs; it prints a
warning and the installed system boots without a login prompt.

## Target layout (v1)

| Partition | Size              | Type                        | Filesystem |
|-----------|-------------------|-----------------------------|------------|
| `p1`      | 128 MiB           | EFI System Partition (ESP)  | FAT32      |
| `p2`      | share of remainder| Microsoft basic data (DATA) | FAT32      |
| `p3..pN`  | share of remainder| Microsoft basic data        | FAT32      |

With the default `-n 1` there are only `p1` and `p2`; the remaining space goes
to `p2`.

`p1` starts on a 1 MiB boundary (LBA 2048), matching parted/sgdisk.  The
installed boot path is the standard removable-media path:

```text
/EFI/BOOT/BOOTX64.EFI
```

The ESP also contains `kernel.elf`, `initrd.tar`, `boot.cfg`, `system.info`
and an `INSTALLED` marker.  `p2` is the persistent data volume and also the
installed system root.

`p2` receives:

- `system.info`, `README.txt`, `INSTALLED`, `Documents/`
- `/bin/*` and support trees (`/tcc`, `/wblibc`, `/cfg`, `/etc`) copied from the
  live system during installation (streamed with `vfs::write_file_external()`)
- `/sys/programs.version` marker
- account store under `/sys/users` and the active-user config at
  `/sys/users/config/users/configu.cfg` when `-u` accounts are supplied (see
  [USERS.md](USERS.md))

On boot, `startup::adopt_installed_root()` detects the installed p2 (GPT basic
data partition with the installed marker; raw FAT name `INSTALLED`, exposed by
the VFS as `/installed`, and not on live install media) and mounts it as the
VFS root.  The installed system runs from disk; the ramdisk is not used as the
persistent root.

v1 does not create an NVRAM `Boot####` entry; firmware falls back to the
removable-media path.

## Writing the image

The installer reuses the FAT32/GPT writer in `kernel/src/fs/fat32.cpp`:

1. write a protective MBR and a 128-entry GPT (primary and backup),
2. format `p2`, then `p1`, leaving the ESP mounted,
3. create `EFI/BOOT` and stream the payload files from `/install_files`,
4. write the data-partition marker files,
5. verify sizes, unmount both volumes and report 100%.

Payload files are written with `vfs::write_file_external()`; the source bytes
are the bootloader's `winst.tar` allocation, and `fat32::sync_file()` writes
cluster by cluster.  No heap buffer the size of `initrd.tar` is allocated.

## Tests

```sh
make test-install
```

The regression boots the media in headless QEMU and checks cancellation, the
too-small-target rejection, the full install, the GPT GUIDs/geometry, the ESP
and data contents (byte-identical payload), then boots the installed disk by
itself and verifies that root auto-switches to p2, required programs are
present on the installed disk, and a file written to `p2` survives a reboot.

```sh
make test-users
```

This installs a disk with `-u`/`-a`, reboots the installed system and checks the
auto-switched root, password-only login for the configured active user, prompt
format, `whoami`, active config file, rejection of a wrong password, the
12-character `wss` rule, and the VFS rule that stops `lite-user` from writing
`/sys/users`.

## Real-hardware boot notes

Several fixes were needed for physical machines in addition to QEMU:

- `IA32_PAT` is programmed only when CPUID advertises PAT.
- The early trampoline uses 2 MiB pages (1 GiB pages are optional on x86-64).
- Firmware may enable 5-level paging (`CR4.LA57`) and/or PCID.  The kernel and
  every per-process root are 4-level, so the trampoline clears LA57 through a
  small dual-mode (PML5/PML4) root that maps the transition page in both
  layouts; APs do the same in `ap_boot_stub`.  PCIDE is cleared first so stale
  firmware TLB entries cannot survive the CR3 switch.  This was another cause
  of a black screen right after the kernel handoff on real machines.
- Executable `PT_LOAD` segments of the kernel are allocated as
  `EfiLoaderCode`, not `EfiLoaderData`.  Firmware with NX support may mark
  loader data non-executable; jumping to the trampoline then raised a page
  fault with no output (black screen right after the boot menu).  Data
  segments stay `EfiLoaderData`.
- Page tables and allocator-backed pages are reached through the 4 GiB
  identity map (`PML4[0]`), never through `KERNEL_VMA + phys`.  `KERNEL_VMA`
  is only 2 GiB below the canonical wrap, so the higher-half window can cover
  at most 1 GiB of physical memory; on machines with more than ~2 GiB RAM the
  physical allocator returns high pages and the kernel page-faulted while
  zeroing a page table (`memset` at `cr2 = KERNEL_VMA + ~1.9 GiB`).  Dynamic
  page tables are enabled only after `phys::init()`.  `make test-highmem`
  boots the media with 4 GiB of RAM to catch regressions.
- BootInfo, the memory map, CPU/stats blocks and module tables are requested
  below 4 GiB, and the kernel explicitly maps those ranges plus ACPI/runtime
  firmware regions after switching CR3.
- `initrd2` (`winst.tar`) is reserved in the physical allocator so streaming
  the payload cannot overwrite it.
- The media and the installed system ship with `smp=false` in `boot.cfg` for
  maximum compatibility.  The bootloader also passes a bounded 50 ms timeout
  to MP Services `StartupAllAPs`: firmware implementing the older PI semantics
  treats a non-NULL wait event as the BOOLEAN "wait" flag and would otherwise
  block forever on an AP procedure that parks instead of returning.  A
  timeout leaves the APs running the parking loop, which is the expected
  outcome.  `make image MEDIA_SMP=true` re-enables SMP; `make test-smp` does
  this automatically.

### Boot diagnostics

Boot progress is reported on the serial port (COM1) when `debug=true` is set
in `boot.cfg`.  The temporary coloured framebuffer bars used while bringing up
real hardware have been removed.
