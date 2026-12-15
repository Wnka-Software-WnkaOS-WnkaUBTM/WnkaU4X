#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Regression test for booting on machines with more than 2 GiB of RAM.
#
# The physical allocator allocates from the top of usable memory downwards.
# With 4 GiB in QEMU it hands out pages above 1 GiB, which used to fault in
# paging::alloc_table(): page tables and user pages were reached through
# `KERNEL_VMA + phys`, but the higher-half window is only 1 GiB (KERNEL_VMA is
# 2 GiB below the canonical wrap).  The fix accesses allocator pages through
# the 4 GiB identity map instead.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
# Keep the machine/CPU options but force 4 GiB of RAM.
flags=$(printf '%s\n' "$qemuflags" | sed 's/-m [0-9][0-9]*/-m 4096/')
out=$(mktemp)
trap 'rm -f "$out"' EXIT

make -C "$root" image >/dev/null
cp -f "$vars" "$root/build/OVMF_VARS.fd"

( printf 'exit\r'; sleep 2 ) | \
    timeout 90 "$qemu" $flags -display none -serial stdio -no-reboot \
    >"$out" 2>&1 || true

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

check "$out" 'WNKA_UBTM\|WnkaUBTM' 'bootloader starts with 4 GiB of RAM'
check "$out" 'physical memory managed, heap ready' 'kernel finishes memory setup'
check "$out" 'wnka:/>' 'shell prompt reached with 4 GiB of RAM'
reject "$out" 'KERNEL PANIC' 'no kernel panic with 4 GiB of RAM'
reject "$out" 'PAGE_FAULT' 'no page fault with 4 GiB of RAM'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$out"
    exit 1
fi
printf '\nHIGHMEM PASS\n'
