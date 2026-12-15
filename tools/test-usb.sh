#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# USB regression test: boot a scratch copy of the media, attach a UHCI
# controller and a QEMU USB keyboard, then exercise enumeration and HID boot
# protocol setup from the shell.
#
# The main build/esp.img and build/OVMF_VARS.fd are never opened read-write:
# both are copied into build/test-usb/ first.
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

work=$root/build/test-usb
rm -rf "$work"
mkdir -p "$work"

media=$work/media.img
vars_copy=$work/OVMF_VARS.fd
log=$work/serial.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
if [ -f "$root/build/OVMF_VARS.fd" ]; then
    cp -f "$root/build/OVMF_VARS.fd" "$vars_copy"
else
    cp -f "$vars" "$vars_copy"
fi

# q35 + an explicit PIIX-style UHCI pair. The keyboard sits on port 1.
# A second interrupt endpoint on the same controller would need per-device
# endpoint contexts (the current HCD keys them by endpoint address only), so
# the automated test covers the keyboard; mouse support remains limited.
( sleep 9
  printf 'usb\r'
  sleep 2
  printf 'usb enum\r'
  sleep 3
  printf 'usb\r'
  sleep 2
  printf 'hid\r'
  sleep 2
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 90 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -device ich9-usb-uhci1,id=uhci0 \
    -device usb-kbd,bus=uhci0.0 \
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

check "$log" '\[uhci\] pci0:' 'UHCI driver claimed the PCI function'
check "$log" 'ready at' 'UHCI controller is ready'
check "$log" 'connected=yes' 'a USB port reports a connected device'
check "$log" '\[usb\] port 0: device connected' \
      'enumeration sees the device on port 0'
check "$log" '\[uhci\] pci0:3\.0 ready at 0x6060' \
      'the real UHCI function owns I/O 0x6060'
check "$log" '04d9\|0627' 'the QEMU USB keyboard vendor id was read'
check "$log" '\[hid\] boot keyboard' 'the keyboard was initialized as boot HID'
check "$log" '\[hid\] [1-9][0-9]* boot device(s) initialized' \
      'at least one boot HID device was initialized'
reject "$log" 'KERNEL PANIC' 'no kernel panic during USB test'
reject "$log" 'reset did not halt controller' 'no failed reset was reported'
reject "$log" '\[uhci\] pci0:31\.3' 'UHCI probe rejected the SMBus function'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$log"
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nUSB PASS\n'
