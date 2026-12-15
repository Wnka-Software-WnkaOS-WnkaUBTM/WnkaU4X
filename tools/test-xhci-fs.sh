#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# xHCI full-speed regression test: same flow as test-xhci.sh, but the QEMU
# keyboard is forced to USB 1.1 full speed (usb_version=1). This exercises the
# slot speed code, 8-byte EP0 max packet, Evaluate Context after the first
# descriptor and the FS interrupt interval used by real USB 2.0 keyboards.
#
# The main build/esp.img and build/OVMF_VARS.fd are never opened read-write:
# both are copied into build/test-xhci-fs/ first.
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

work=$root/build/test-xhci-fs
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
# High-speed mass storage forces a real control-transfer chain and bulk
# endpoints; the keyboard exercises HID interrupt-IN on the same controller.
dd if=/dev/zero of="$stick" bs=1024 count=1024 status=none

( sleep 10
  printf 'xhci test\r'
  sleep 2
  printf 'xhci\r'
  sleep 2
  printf 'xhci ports\r'
  sleep 2
  printf 'usb\r'
  sleep 2
  printf 'usb enum\r'
  sleep 4
  printf 'usb\r'
  sleep 2
  printf 'hid\r'
  sleep 2
  # Ctrl-A c switches the QEMU stdio mux from the guest console to the
  # monitor. While the guest runs `hid watch`, press a key on the emulated
  # keyboard and switch back; the watch window logs the interrupt-IN report
  # (key-down has usage 0x04 for 'a') before the shell resumes its normal
  # getchar() auto-poll.
  printf 'hid watch 4000\r'
  sleep 1
  printf '\001c'
  sleep 1
  printf 'sendkey a 1000\n'
  sleep 1
  printf '\001c'
  sleep 4
  # The injected 'a' also reaches the shell line editor; erase it before
  # issuing the final command.
  printf '\177\177\177'
  sleep 1
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 120 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -device qemu-xhci,id=xhci,p3=0 \
    -drive "if=none,id=stick,format=raw,file=$stick" \
    -device usb-storage,drive=stick,bus=xhci.0 \
    -device usb-kbd,bus=xhci.0,usb_version=1 \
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

check "$log" '\[xhci\] pci0:' 'xHCI driver claimed the PCI function'
check "$log" 'ready at 0x' 'xHCI controller is ready'
check "$log" 'ports=[1-9][0-9]* slots=[1-9][0-9]*' \
      'xHCI reports usable ports and device slots'
check "$log" '\[xhci\] selftest: PASS' 'capability/HCSPARAMS2 self-test passed'
check "$log" '\[xhci\] port [0-9]*: connected=yes' \
      'an xHCI root port reports a connected device'
check "$log" '\[xhci\] port [0-9]*: slot [0-9]* address [0-9]*' \
      'Enable Slot + Address Device succeeded'
check "$log" 'speed=full mps0=8' \
      'a full-speed device was addressed with an 8-byte EP0'
check "$log" '\[usb\] port [0-9]*: 0627:' \
      'the full-speed USB keyboard was enumerated through xHCI'
check "$log" '\[usb\] port [0-9]*: 46f4:0001' \
      'the high-speed mass-storage device was enumerated through xHCI'
check "$log" '\[hid\] boot keyboard' 'the keyboard was initialized as boot HID'
check "$log" '\[hid\] [1-9][0-9]* boot device(s) initialized' \
      'at least one boot HID device was initialized'
check "$log" '\[hid\] report [0-9]* len=8: 00 00 04' \
      'an interrupt-IN key report was delivered through usb::Transfer'
check "$log" 'usb: xHCI at MMIO' 'the generic USB view sees the xHCI controller'
reject "$log" 'KERNEL PANIC' 'no kernel panic during xHCI test'
reject "$log" 'reset did not self-clear' 'HCRST self-cleared'
reject "$log" 'controller did not start' 'controller started after reset'
reject "$log" 'cannot read initial descriptor' 'initial 8-byte descriptor was read'
reject "$log" 'set address failed' 'Address Device completed'
reject "$log" 'no configuration descriptor' 'configuration descriptor was read'
reject "$log" 'configure endpoint failed' 'HID interrupt endpoint was configured'
reject "$log" 'control .* timed out' 'no control transfer timed out'
reject "$log" 'command [0-9]* timed out' 'no command timed out'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$log"
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nXHCI PASS\n'
