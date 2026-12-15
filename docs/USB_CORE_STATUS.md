<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# USB Core / HID — status after the UHCI HCD audit

## Fixed critical bugs (confirmed by test)

| # | Problem | Fix | Confirmation |
|---|---|---|---|
| 1 | `owner` was cleared before the check in `release_interrupt` | ownership is saved before clearing; DMA is freed only for legacy | HID test without double free |
| 3 | Unclear Interrupt semantics | `Transfer::continuous`, `completions` counter, callback without reap | 8-byte report + `'a'` character in the shell |
| 4 | `TD::buffer` received a virtual address | `init_td` takes a physical address; `dma_address` everywhere | HID test |
| 5 | Setup packet on the stack, data as a virtual pointer | both via `dma::alloc(UHCI)` | enumeration + SET_PROTOCOL/IDLE |
| 6 | Actual Length was decoded as `status & 0x7FF` | `(value+1) & 0x7FF` | report len=8 |
| 8 | NAK/Active | re-arm only after ACTIVE is cleared | diagnostics: active→complete |

## Fixed but not fully verified

- **Safe cancellation (2):** QH Halt + wait for ACTIVE to clear + schedule
  rebuild. Cancellation was never explicitly invoked in QEMU.
- **Periodic QH chain (7):** `rebuild_periodic_schedule()` links QHs and does
  not overwrite slots. Tested with one endpoint.
- **Error reasons (9):** `ErrorReason` (STALL/CRC/BABBLE/BUFFER/BITSTUFF/TIMEOUT/CANCEL…)
  added, but real errors were not triggered.
- **Races (10):** spinlock in USB Core; races could not be reproduced on a
  uniprocessor system.
- **Barriers (11):** `mfence` on publication and after completion — correctness
  confirmed by working behavior, but no formal verification was performed.

## Architecture

- `usb::Transfer` / `HcdOps` — unified lifecycle (Control/Bulk/Interrupt), DMA,
  timeouts, callbacks.
- UHCI is a backend (`hcd_submit/hcd_poll/hcd_cancel`); DMA descriptors TD/QH
  remain in the driver.
- `input::Event` — unified Key/Pointer/Gamepad format; HID publishes,
  `input::dispatch()` is the only bridge to the PS/2 API.
- A separate `hid_report::parse()` for a future Report Protocol.
- `/sys/dev`: the USB device is registered as `usb0` (input/active/uhci).

## Tests (all PASS)

q35: `selftest`, `dma test`, `irq test`, `msi test`, `msix test`, `ioapic test`,
`hidreport`, `inputtest`.
pc+PIIX3+usb-kbd: `usb enum` (0627:0001), `dev` (usb0), `hid`,
`hid poll` → report `00 00 04 00 00 00 00 00`, the `'a'` character in the shell,
`usbdiag` → `done=1 err=0`.

## Unverified

- Physical hardware (UHCI/OHCI/EHCI) — not tested.
- Multiple HID devices at once, gamepad, hotplug, cancel/timeout on real errors.
- Report Protocol (Boot Protocol only).
