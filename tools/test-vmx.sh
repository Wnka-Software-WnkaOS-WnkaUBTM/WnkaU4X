#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# VT-x regression: WKernelU4X must enable VMX, launch a tiny 64-bit guest and
# receive its VMCALL exit.  Requires a host with nested VMX enabled.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
timeout_bin=${TIMEOUT:-timeout}

# Nested VMX needs KVM and a CPU model that exposes VMX to the guest.
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//' \
    | sed 's/-cpu qemu64,+rdrand/-cpu host,+vmx/')

work=$root/build/test-vmx
rm -rf "$work"
mkdir -p "$work"
media=$work/media.img
vars_copy=$work/OVMF_VARS.fd
log=$work/serial.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
cp -f "$vars" "$vars_copy"

( sleep 12
  printf 'vmm info\r'
  sleep 1
  printf 'vmm selftest\r'
  sleep 5
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 90 "$qemu" -enable-kvm $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -display none -serial mon:stdio -no-reboot >"$log" 2>&1 || true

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

check 'WnkaVMM intel-vmx=available' 'CPU advertises VMX'
check '[vmx] VMXON ok, VMCS loaded' 'VMXON and VMCS setup succeeded'
check 'guest exit reason=18 rax=574e4b41 ok' 'guest VMCALL returned the expected magic'
check '[vmx] VMXOFF' 'VMX left cleanly'
check 'WNKA-VMX SELFTEST PASS' 'vmm selftest reports success'
reject 'WNKA-VMX SELFTEST FAIL' 'no selftest failure was reported'
reject 'KERNEL PANIC' 'no kernel panic'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$log"
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nWNKA-VMX PASS\n'
