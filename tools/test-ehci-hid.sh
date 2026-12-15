#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# EHCI HID regression test: boot a scratch copy of the media with an ICH9
# EHCI controller, a full-speed USB keyboard and a USB mouse, drive the mouse
# and keyboard through the QEMU monitor, and check that interrupt-IN reports
# are delivered through the EHCI periodic schedule.
#
# The PS/2 controller is disabled so injected keys can only reach the guest
# through the USB HID path. The main build/esp.img and build/OVMF_VARS.fd are
# never opened read-write: both are copied into build/test-ehci-hid/ first.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
# Keep CPU/machine options only; storage and pflash devices are created below
# so the test never writes to the normal images. Disable the PS/2 controller
# so the injected keys have to travel over EHCI.
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//' |
       sed 's/ -machine q35/ -machine q35,i8042=off/')
timeout_bin=${TIMEOUT:-timeout}

work=$root/build/test-ehci-hid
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

( sleep 9
  printf 'usb enum\r'
  sleep 2
  printf 'hid\r'
  sleep 2
  # `hid watch` owns the interrupt endpoint for the window, so reports are
  # logged instead of being consumed by the shell's getchar() auto-poll.
  printf 'hid watch 8000\r'
  sleep 1
  # Switch the stdio mux to the QEMU monitor, press a key and move the mouse.
  printf '\001c'
  sleep 1
  printf 'sendkey a 1000\n'
  sleep 1
  printf 'mouse_move 12 5\n'
  sleep 1
  printf 'mouse_button 1\n'
  sleep 1
  printf '\001c'
  sleep 4
  # Keys injected while watching also reach the shell line editor; erase
  # them before issuing the final command.
  printf '\177\177\177\177'
  sleep 1
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 120 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -device ich9-usb-ehci1,id=ehci0 \
    -device usb-kbd,bus=ehci0.0 \
    -device usb-mouse,bus=ehci0.0 \
    -display none -serial mon:stdio -no-reboot >"$log" 2>&1 || true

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
check "$log" '\[usb\] port [0-9]*: 0627:0001' \
      'the USB keyboard was enumerated through EHCI'
check "$log" '\[hid\] boot keyboard' 'the keyboard was initialized as boot HID'
check "$log" '\[hid\] boot mouse' 'the mouse was initialized as boot HID'
check "$log" '\[hid\] report [0-9]* len=8: 00 00 04' \
      'an interrupt-IN key report was delivered through EHCI'
check "$log" '\[hid\] report [0-9]* len=4: 0[0-9a-f] ' \
      'an interrupt-IN mouse report was delivered through EHCI'
check "$log" 'watch: [1-9][0-9]* report' \
      'the periodic schedule delivered reports during the watch window'
reject "$log" 'KERNEL PANIC' 'no kernel panic during EHCI HID test'
reject "$log" 'control .* timed out' 'no control transfer timed out'
reject "$log" 'cannot read initial descriptor' 'initial 8-byte descriptor was read'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$log"
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nEHCI HID PASS\n'
