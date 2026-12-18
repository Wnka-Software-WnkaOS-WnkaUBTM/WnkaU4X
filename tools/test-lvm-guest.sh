#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Boot Tiny Core 17.1 (Linux 6.18.35) and verify the WnkaLVM guest endpoint.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
timeout_bin=${TIMEOUT:-timeout}
work=${LVM_GUEST_WORK:-$root/build/lvm-guest}
log=$work/serial.log
mkdir -p "$work"

sh "$root/tools/build-lvm-guest.sh" >"$work/build.log" 2>&1

( sleep 45 ) | "$timeout_bin" 90 "$qemu" \
    -machine q35 -cpu qemu64,+rdrand -smp 2 -m 1024 \
    -kernel "$work/boot/vmlinuz64" \
    -initrd "$work/overlay.cpio.gz" \
    -append "console=ttyS0,115200 panic=-1" \
    -display none -serial stdio -no-reboot >"$log" 2>&1 || true

fail=0
check() {
    if grep -a -F -q -- "$1" "$log"; then
        printf 'PASS  %s\n' "$2"
    else
        printf 'FAIL  %s\n' "$2"
        fail=1
    fi
}
reject() {
    if grep -a -F -q -- "$1" "$log"; then
        printf 'FAIL  %s\n' "$2"
        fail=1
    else
        printf 'PASS  %s\n' "$2"
    fi
}

check 'Linux version 6.18.35-tinycore64' 'guest runs Linux 6.18.35'
check '[wnkalvm] guest protocol endpoint ready (/dev/wnkalvm)' 'guest endpoint loaded'
check 'WNKALVM-GUEST-TEST PASS' 'guest protocol smoke test passed'
check 'WNKALVM-GUEST-BOOT-DONE' 'guest init script completed'
reject 'WNKALVM-GUEST-TEST FAIL' 'no guest smoke test failure'
reject 'FAILED to insmod' 'module loaded without failure'
reject 'Kernel panic' 'no kernel panic'

if readelf -n "$work/wnkalvm_guest_test" 2>/dev/null | grep -a -E 'x86 ISA needed:.*x86-64-v[234]' >/dev/null; then
    printf 'FAIL  guest test binary does not require x86-64-v2/v3\n'
    fail=1
else
    printf 'PASS  guest test binary does not require x86-64-v2/v3\n'
fi
if readelf -n "$work/wnkalvm_guest.ko" 2>/dev/null | grep -a -E 'x86 ISA needed:.*x86-64-v[234]' >/dev/null; then
    printf 'FAIL  guest module does not require x86-64-v2/v3\n'
    fail=1
else
    printf 'PASS  guest module does not require x86-64-v2/v3\n'
fi

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    tail -80 "$log"
    printf '\n--- build output ---\n'
    tail -40 "$work/build.log"
    exit 1
fi
printf '\nLVM-GUEST PASS\n'
