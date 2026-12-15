<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# xHCI HCD — Stage 1: audit and safe initialization (after additional audit)

## Status

**The controller is NOT started.** USBCMD.RUN is not set, doorbells, the event
ring, and DCBAAP are not programmed into hardware, and no BIOS handoff,
enumeration, or HID is performed.

## Additional audit fixes

1. `decode_scratchpad_count()`: Low = bits 31:27, High = bits 25:21,
   SPR (bit 26) is ignored. Formula `((value >> 21) & 0x1F) << 5 |
   ((value >> 27) & 0x1F)`, maximum 1023.
2. The scratchpad is fully prepared: pointer array `MaxScratchpad*8`, separate
   4 KiB pages, physical addresses written into the array,
   `DCBAA[0] = scratchpad_phys`.
3. All DMA structures are zeroed manually (`phys::alloc_pages` does not zero):
   DCBAA, the scratchpad array, and every page.
4. PCI Bus Master is **not enabled** at the audit stage (the command write was
   removed).
5. The full PCI class tuple `0x0C / 0x03 / 0x30` is checked.
6. HCIVERSION is checked against the range `0x0096..0x0110`; HCCPARAMS2 is read
   only when `CAPLENGTH > 0x1C`, and an availability flag is recorded.
7. MMIO: `map_device` identity-maps into the current page tables; `is_mapped()`
   is checked at both ends of the range, ptr = physical BAR.
8. `release_dma()` frees all partially allocated resources on any probe error
   (pointer array, pages, DCBAA).
9. HCSPARAMS2 decode self-test: 0, 1, 32, 33, 1023, SPR only, and SPR+High —
   7/7 PASS (`xhci test`).

## Second additional audit (4 items)

1. **CAPLENGTH order:** only dword 0x00 (CAPLENGTH + HCIVERSION) is read first,
   `0x20 <= CAPLENGTH <= BAR size` and the HCIVERSION range are checked; the
   remaining capability registers are read **only after** that. HCCPARAMS2 is
   available when `CAPLENGTH > 0x1C && HCIVERSION >= 0x0100` (checked in the
   self-test).
2. **Scratchpad:** separate constraints with `alignment = 4096` are used for the
   pages; additionally `(phys & 4095) == 0` and `dma::address_ok()` are checked.
   Addresses of all pages are written into the pointer array, `DCBAA[0]` =
   the physical address of that array.
3. **MMIO:** `bar_range_valid()` guards `bar_phys + bar_size` against 64-bit
   overflow; before reading registers, `is_mapped()` is checked on **every page**
   of the whole BAR (not only the ends).
4. **DMA:** DCBAA and the Scratchpad Pointer Array are checked for 64-byte
   alignment via `dma::address_ok()`; all addresses are checked against the
   valid AC64 range (`max_address` = 4 GiB when AC64=0).

Result: `xhci test` — decode + gating + BAR range ok (7 decode cases).

## Kernel interfaces consulted

- `device/device.h`, `device/driver.h` — class `Other` + prog-if 0x30 check.
- `device/pci.h` — `read_config`, `config_read16`, `bar_get()` (u64 base/size,
  64-bit BAR, safe size probe).
- `arch/paging.h` — `map_device(u64, usize)`, `is_mapped()`.
- `mm/dma.h` — `Constraints{max_address, alignment, coherent}`, `Buffer.phys`,
  `Buffer.dma_address`, `Buffer.virt`; physical address = DMA address (no IOMMU).
- `drivers/usb_transfer.h` — `HcdOps{submit, poll, cancel}` (not registered yet).
- `drivers/apic.h`, `device/msi.h`, `device/msix.h`, `device/irq.h` — MSI/MSI-X/INTx
  fallback, to be used in the interrupter stage.
- `arch/x86_64/idt.cpp` — 64 MSI vectors 0xC0..0xFF, LAPIC EOI.

## Implemented

- `include/drivers/usb_xhci.h`, `src/drivers/usb/usb_xhci.cpp`.
- Detection: PCI class 0x0C / subclass 0x03 / prog-if 0x30.
- BAR0 via `pci::bar_get` (64-bit BARs above 4 GiB supported), size check
  0x20..64 MiB, `paging::map_device`, `is_mapped`.
- Reads of CAPLENGTH, HCIVERSION, HCSPARAMS1/2/3, HCCPARAMS1, DBOFF, RTSOFF,
  HCCPARAMS2 (if CAPLENGTH >= 0x20).
- Checks: CAPLENGTH >= 0x20, HCIVERSION != 0, slots/intrs/ports > 0,
  scratchpad <= 1024, DBOFF/RTSOFF within MMIO bounds and 32-byte aligned.
- AC64/BNC/ECP from HCCPARAMS1. 64-bit DMA is **not assumed**: with AC64=0 the
  limit is 4 GiB; with AC64=1 the limit is 64-bit, but the physical allocator
  still returns addresses <4 GiB.
- Extended capabilities: USB Legacy Support search (ID=1, next=bits 15:8),
  BIOS/OS owned semaphore read (bits 16/24). **No handoff is performed.**
- Separate DMA context: DCBAA `(MaxSlots+1)*8`, scratchpad `MaxScratchpad*8`,
  alignment 64, physical addresses; buffers are allocated but not written to
  hardware.
- Shell command `xhci` (read-only and print).

## QEMU result (q35 + `-device qemu-xhci`)

```
pci0:3.0 1b36:000d other, claimed by 'xhci'
BAR0 = 0xc000000000 (64-bit), size = 0x4000
version=0x0100 caplength=0x40 hccparams1=0x00087001
slots=64 intrs=16 ports=8 scratchpad=0
dboff=0x2000 rtsoff=0x1000 ac64=yes bnc=no ecp=no
hccparams2=available (0x00000000)
legacy=no bios_owned=no os_owned=no
DMA: dcbaa=0x3d878000 scratchpad=0x0 align=64
state: AUDITED ONLY (controller not started)
xhci test: HCSPARAMS2 decode ok (7 cases)
```

## Verification

- `make -C kernel`, `make image` — PASS (sequential, `-Werror`).
- `xhci` in QEMU — PASS, controller found and audited.
- `xhci test` — PASS, 7/7 HCSPARAMS2 cases.
- Regressions: `msi test`, `msix test`, `ioapic test` — PASS.
- UHCI+HID regression: `usb enum`, `hid`, `hid poll` → report `00 00 04 ...`,
  the `'a'` character in the shell — PASS.

## Unverified

- On real hardware: Intel Haswell and any other real xHCI — no testing was done.
- BIOS ownership handoff on a system with legacy support.
- 32-bit DMA with AC64=0 on a real controller.
- Scratchpad > 0 (in QEMU `MaxScratchpad=0`).

## Plan for following stages

1. Handoff (BIOS → OS semaphore) with timeout and checks.
2. Disable Legacy SMIs, controller reset, CNR wait.
3. DCBAAP, SCRATCHPAD_ARRAY, Event Ring (ERST/ERDP), Interrupter.
4. MSI/MSI-X via `pci_irq::enable` + IDT vector.
5. Run/Stop, Command Ring, doorbells.
6. Enumeration (slot enable, address, device descriptor, configuration).
7. HID via the common `usb::Transfer` Core.
8. Regressions and tests on real hardware.

## BIOS ownership handoff stage plan (NOT implemented, requires separate approval)

1. Find the USB Legacy Support extended capability (ID=1) via
   `HCCPARAMS1[31:16] << 2`.
2. If `HC_BIOS_OWNED` is set: write `HC_OS_OWNED` to USBLEGSUP, wait for
   `HC_BIOS_OWNED` to clear with a timeout (typically up to 1 s).
3. If BIOS does not respond within the timeout — leave the controller not
   started, report an error, and do not touch hardware.
4. Save USBLEGCTLSTS, then disable SMIs with the `XHCI_LEGACY_DISABLE_SMI`
   bits, leaving the required bits (1:3, 5:12, 17:19).
5. Check that `HC_OS_OWNED` is still set, and only then proceed to reset/CNR.
6. No doorbells/Run until all checks complete.
