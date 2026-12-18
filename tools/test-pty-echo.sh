#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# PTY echo regression: after BusyBox vi is stopped with Ctrl+C inside the
# kernel's attached WnShellUX, typed characters must be echoed again and the
# editor's stale screen must be cleared.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//')
timeout_bin=${TIMEOUT:-timeout}

work=$root/build/test-pty-echo
rm -rf "$work"
mkdir -p "$work"
media=$work/media.img
vars_copy=$work/OVMF_VARS.fd
log=$work/serial.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
cp -f "$vars" "$vars_copy"

( sleep 12
  printf 'run /bin/pty-shell-test\r'
  sleep 25
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 120 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -display none -serial mon:stdio -no-reboot >"$log" 2>&1 || true

fail=0
check() {
    if grep -a -q -e "$1" "$log"; then
        printf 'PASS  %s\n' "$2"
    else
        printf 'FAIL  %s\n' "$2"
        fail=1
    fi
}
reject() {
    if grep -a -q -e "$1" "$log"; then
        printf 'FAIL  %s\n' "$2"
        fail=1
    else
        printf 'PASS  %s\n' "$2"
    fi
}

check 'PTY-SHELL-TEST-RESULT reaped=1 status=0' 'PTY shell survived vi and Ctrl+C'
check 'PTY-SHELL-TEST-CLEAR-OK' 'the stale vi screen is cleared'
check 'PTY-SHELL-TEST-ECHO-OK' 'typed input is echoed after vi Ctrl+C'
reject 'PTY-SHELL-TEST-FAIL' 'no PTY shell regression message'
reject 'KERNEL PANIC' 'no kernel panic'

if [ "$fail" -ne 0 ]; then
    printf '\n--- result ---\n'
    grep -a 'PTY-SHELL-TEST-' "$log" | tail -20 || true
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nPTY-ECHO PASS\n'
