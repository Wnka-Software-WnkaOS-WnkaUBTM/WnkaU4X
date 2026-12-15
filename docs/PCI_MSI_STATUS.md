<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# Implementation status (stages 1–12, partially)

## 1. Changed and new files

**New:**
- `kernel/include/device/capability.h`, `kernel/tests/capability_test.cpp`
- `kernel/include/device/msi.h`, `kernel/src/drivers/platform/msi.cpp`
- `kernel/include/device/msix.h`, `kernel/src/drivers/platform/msix.cpp`
- `kernel/include/device/irq.h`, `kernel/src/drivers/platform/irq.cpp`
- `kernel/include/mm/dma.h`, `kernel/src/mm/dma.cpp`
- `kernel/include/drivers/usb.h`, `kernel/include/drivers/usb_hid.h`
- `kernel/src/drivers/usb/usb_uhci.cpp`, `kernel/src/drivers/usb/usb_enum.cpp`, `kernel/src/drivers/usb/usb_descriptor.cpp`, `kernel/src/drivers/usb/usb_hid.cpp`
- `docs/PCI_MSI_STATUS.md`

**Changed:** `include/device/pci.h`, `src/drivers/platform/pci.cpp`, `include/arch/arch.h`,
`src/arch/x86_64/idt.cpp`, `src/arch/x86_64/isr.S`, `include/drivers/apic.h`, `src/drivers/platform/apic.cpp`,
`src/core/shell.cpp`, `src/core/main.cpp`, `src/drivers/input/keyboard.cpp`,
`include/drivers/mouse.h`, `src/drivers/input/mouse.cpp`.

## 2. Architecture

- PCI capability list: a clean walker with a cycle bitmap and 0x40..0xFF bounds.
- MSI/MSI-X are bound to a PCI function (bus/slot/func), with full snapshot/rollback.
- IDT: 64 vectors 0xC0..0xFF, separate dispatch with LAPIC EOI (not PIC).
- `pci_irq`: MSI-X → MSI → INTx selection with a shared PIC-handler table.
- One `dma` API with UHCI/OHCI/EHCI constraints (32-bit, alignment).
- USB: flat structures + function pointer tables (no virtual/RTTI).

## 3. Supported MSI/MSI-X features

- MSI 32/64-bit, MME (aligned vector block), per-vector mask, readback check.
- MSI-X Table/PBA via BAR+offset with bounds checking, u64 addresses, N entries.
- INTx fallback via PIC + PCI Interrupt Disable bit.

## 4. Controllers and limitations

- **UHCI**: implemented (I/O BAR, frame list, control transfer, port reset,
  periodic interrupt IN). 32-bit DMA, 16-byte alignment.
- **OHCI/EHCI**: NOT implemented (only DMA constraints are declared).
- xHCI: deliberately not implemented (by requirement).

## 5. Build results

`make -C kernel` and `make image` (without -j): PASS, -Werror with no warnings.
Host capability-walker test: 11/11 PASS.

## 6. QEMU test results

q35: `msi test` PASS, `msix test` PASS (5 vectors), `irq test` PASS (msix),
`dma test` PASS, `ioapic test` PASS, `selftest` PASS.
pc + PIIX3 UHCI + usb-kbd: UHCI init PASS, `usb enum` PASS (0627:0001),
`hid` init PASS (boot keyboard, EP 0x81).

## 7. Regressions

PIC/timer/keyboard/APIC/IOAPIC/AHCI/sysdev — no behavior changes;
`ioapic test` and `selftest` pass before and after all edits.

## 8. Physical testing

**Not performed.** No feature is claimed to be verified on real hardware.

## 9. Known issues

- The HID interrupt IN TD remains active with NAK in QEMU: delivery of the boot
  report is not confirmed (key injection via QMP produced no report).
- Keyboard/mouse injection code is implemented but not verified with real reports.
- MME > 1 is unverified (all QEMU devices report messages=1/1).
- INTx fallback is not exercised in QEMU (all test devices have MSI-X).
- OHCI/EHCI, USB timeouts/disconnects/reinitialization — not implemented.

## 10. Status breakdown

**Implemented and verified in QEMU:** PCI capabilities, MSI, MSI-X, vector
allocation/LAPIC routing, INTx fallback machinery, DMA API, UHCI control
transfers, USB enumeration, descriptor parser, HID boot init.

**Implemented but unverified:** HID report delivery, keyboard/mouse injection,
MME > 1, INTx mode on a real device.

**Theoretically compatible, unverified:** physical UHCI/OHCI/EHCI, different HID
devices, multiple devices at once.

**Not supported:** OHCI, EHCI, xHCI, hotplug/disconnect recovery,
isochronous transfers, IOMMU.
