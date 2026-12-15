#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# EHCI stage-1 regression test: boot a scratch copy of the media with an
# ICH9 EHCI controller and a high-speed USB mass-storage device, then check
# PCI probe, MMIO mapping, BIOS handoff, reset and root-port reporting.
#
# The main build/esp.img and build/OVMF_VARS.fd are never opened read-write:
# both are copied into build/test-ehci/ first.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
# Keep CPU/machine options only; storage and pflash devices are created below
# so the test never writes to the normal images.
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//')
timeout_bin=${TIMEOUT:-timeout}

work=$root/build/test-ehci
rm -rf "$work"
mkdir -p "$work"

media=$work/media.img
vars_copy=$work/OVMF_VARS.fd
stick=$work/stick.img
log=$work/serial.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
if [ -f "$root/build/OVMF_VARS.fd" ]; then
    cp -f "$root/build/OVMF_VARS.fd" "$vars_copy"
else
    cp -f "$vars" "$vars_copy"
fi
# A high-speed device so the device attaches directly to the EHCI root port
# instead of being routed through a UHCI companion.
dd if=/dev/zero of="$stick" bs=1024 count=1024 status=none

( sleep 9
  printf 'ehci\r'
  sleep 2
  printf 'pci\r'
  sleep 3
  printf 'ehci reset 0\r'
  sleep 3
  printf 'usb enum\r'
  sleep 3
  printf 'usb\r'
  sleep 2
  printf 'ehci\r'
  sleep 2
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 90 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -device ich9-usb-ehci1,id=ehci0 \
    -drive "if=none,id=stick,format=raw,file=$stick" \
    -device usb-storage,drive=stick,bus=ehci0.0 \
    -display none -serial stdio -no-reboot >"$log" 2>&1 || true

fail=0
check() {
    if grep -a -q -e "$2" "$1"; then
        printf 'PASS  %s\n' "$3"
    else
        printf 'FAIL  %s\n' "$3"
        fail=1
    fi
}
reject() {
    if grep -a -q -e "$2" "$1"; then
        printf 'FAIL  %s\n' "$3"
        fail=1
    else
        printf 'PASS  %s\n' "$3"
    fi
}

check "$log" '\[ehci\] pci0:' 'EHCI driver claimed the PCI function'
check "$log" 'ready at 0x' 'EHCI controller is ready'
check "$log" 'ports=[1-9][0-9]*' 'EHCI reports at least one root port'
check "$log" '\[ehci\] port 0: connected=yes' \
      'EHCI root port 0 reports a connected device'
# QEMU's EHCI model does not implement the PORTSC speed field (it stays 00),
# so only the enabled transition is checked here. Real hardware reports it.
check "$log" 'port 0: connected=yes enabled=yes' \
      'port reset enabled the attached mass-storage device'
check "$log" '\[usb\] port 0: 46f4:0001 addr=1' \
      'EHCI control transfers enumerated the device and set address 1'
check "$log" 'usb: EHCI at MMIO' 'the generic USB view sees the EHCI controller'
reject "$log" 'KERNEL PANIC' 'no kernel panic during EHCI test'
reject "$log" 'reset did not self-clear' 'HCRESET self-cleared'
reject "$log" 'reset did not halt controller' 'controller halted after reset'
reject "$log" 'controller did not start' 'controller started after reset'
reject "$log" 'BIOS did not release USB ownership' 'BIOS released USB ownership'
reject "$log" 'cannot read initial descriptor' 'initial 8-byte descriptor was read'
reject "$log" 'set address failed' 'SET_ADDRESS completed'
reject "$log" 'no configuration descriptor' 'configuration descriptor was read'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$log"
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nEHCI PASS\n'
