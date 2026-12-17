#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Regression test for the UEFI -> WnkaUBTM -> WnkaBTIN v4 -> kernel SMP chain.
# Boots the same image twice: once with four logical CPUs (APs parked in long
# mode and released by the kernel) and once with one CPU (legacy handoff).
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}

make -C "$root" MEDIA_SMP=true image >/dev/null
cp -f "$vars" "$root/build/OVMF_VARS.fd"

fail=0
check() {
    if grep -a -q -e "$2" "$1"; then
        printf 'PASS  %s\n' "$3"
    else
        printf 'FAIL  %s\n' "$3"
        fail=1
    fi
}

run_case() {
    smp=$1
    out=$2
    flags=$(printf '%s' "$qemuflags" | sed "s/-smp [0-9][0-9]*/-smp $smp/")
    ( printf 'exit\r'; sleep 2 ) | \
        timeout 90 "$qemu" $flags -display none -serial stdio -no-reboot \
        >"$out" 2>&1 || true
}

out4=$(mktemp)
out1=$(mktemp)
trap 'rm -f "$out4" "$out1"' EXIT

run_case 4 "$out4"
run_case 1 "$out1"

check "$out4" 'WnkaUBTM 0\.0\.5v Direct' 'bootloader reports version 0.0.5v Direct'
if grep -a -q '0\.0\.4v' "$out4"; then
    printf 'FAIL  no stale 0.0.4v bootloader version\n'
    fail=1
else
    printf 'PASS  no stale 0.0.4v bootloader version\n'
fi
check "$root/initrd/etc/system.info" '^Version: 0\.02\.3v$' \
      'image metadata reports version 0.02.3v'
check "$out4" 'WnkaBTIN v4: 4 cpus' 'WnkaUBTM published WnkaBTIN v4 with four CPUs'
check "$out4" 'AP 1 online: lapic_id=' 'AP 1 entered the kernel'
check "$out4" 'AP 2 online: lapic_id=' 'AP 2 entered the kernel'
check "$out4" 'AP 3 online: lapic_id=' 'AP 3 entered the kernel'
ids=$(grep -a -o 'AP [123] online: lapic_id=[0-9][0-9]*' "$out4" \
      | sed 's/.*lapic_id=//' | sort -u | wc -l)
if [ "$ids" -eq 3 ]; then
    printf 'PASS  each AP logged a distinct LAPIC ID\n'
else
    printf 'FAIL  each AP logged a distinct LAPIC ID\n'
    fail=1
fi
check "$out4" '3/3 APs ready, counter=3000/3000: PASS' \
      'AP spinlock counter test produced the exact expected total'
check "$out4" 'IPI deliveries: 3/3: PASS' 'IPI vector 0x50 reached every AP'
check "$out4" 'SMP-OK' 'four-core startup self-test passed'
check "$out4" 'multiprocessor scheduling enabled on 4 CPUs' \
      'all four CPUs joined the scheduler'
check "$out4" 'SCHED-SMP-OK' 'pinned tasks ran on all four CPUs'
for cpu in 0 1 2 3; do
    check "$out4" "\\[sched\\] pinned task ran on CPU $cpu (expected $cpu)" \
          "pinned task reported CPU $cpu"
done
check "$out4" '\[sched\] pinned tasks completed on 4/4 CPUs: PASS' \
      'scheduler self-test counted all four CPUs'
if grep -a -q 'SCHED-FAIL' "$out4"; then
    printf 'FAIL  no scheduler failure with -smp 4\n'
    fail=1
else
    printf 'PASS  no scheduler failure with -smp 4\n'
fi
if grep -a -q 'KERNEL PANIC' "$out4"; then
    printf 'FAIL  no kernel panic with -smp 4\n'
    fail=1
else
    printf 'PASS  no kernel panic with -smp 4\n'
fi

check "$out1" 'WnkaUBTM 0\.0\.5v Direct' \
      'bootloader reports version 0.0.5v Direct with -smp 1'
check "$out1" 'single-core mode' 'legacy single-core handoff with -smp 1'
check "$out1" '1 online CPU' 'kernel reports one online CPU with -smp 1'
check "$out1" 'SCHED-OK' 'single-core scheduler regression passed with -smp 1'
if grep -a -q 'SCHED-FAIL' "$out1"; then
    printf 'FAIL  no scheduler failure with -smp 1\n'
    fail=1
else
    printf 'PASS  no scheduler failure with -smp 1\n'
fi
if grep -a -q 'SMP-OK' "$out1"; then
    printf 'FAIL  no AP startup attempted with -smp 1\n'
    fail=1
else
    printf 'PASS  no AP startup attempted with -smp 1\n'
fi

if [ "$fail" -ne 0 ]; then
    printf '\n--- -smp 4 serial output ---\n'
    cat "$out4"
    printf '\n--- -smp 1 serial output ---\n'
    cat "$out1"
    exit 1
fi
printf '\nSMP PASS\n'
