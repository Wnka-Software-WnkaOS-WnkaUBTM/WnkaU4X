#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Live-media OOBE regression: a fresh boot must not ask to create an account
# and must not consume the first typed command as an answer to such a prompt.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//')
timeout_bin=${TIMEOUT:-timeout}

work=$root/build/test-live-oobe
rm -rf "$work"
mkdir -p "$work"
media=$work/media.img
vars_copy=$work/OVMF_VARS.fd
log=$work/serial.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
cp -f "$vars" "$vars_copy"

( sleep 12
  printf 'echo LIVE-OOBE-SMOKE\r'
  sleep 2
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 90 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -display none -serial mon:stdio -no-reboot >"$log" 2>&1 || true

fail=0
reject() {
    if grep -a -q -e "$1" "$log"; then
        printf 'FAIL  %s\n' "$2"
        fail=1
    else
        printf 'PASS  %s\n' "$2"
    fi
}
check() {
    if grep -a -q -e "$1" "$log"; then
        printf 'PASS  %s\n' "$2"
    else
        printf 'FAIL  %s\n' "$2"
        fail=1
    fi
}

reject 'Create account now?' 'live media does not show the OOBE account prompt'
reject '=== WnkaOS OOBE' 'live media does not enter OOBE'
check 'live media: skipping OOBE' 'live media announces the skipped OOBE'
check 'LIVE-OOBE-SMOKE' 'the first typed command reaches the shell'
reject 'KERNEL PANIC' 'no kernel panic'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$log"
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nLIVE-OOBE PASS\n'
