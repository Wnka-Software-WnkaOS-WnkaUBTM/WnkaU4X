#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# TinyWM/PTY regression: start the WM with its terminal, open a second terminal
# with F2, then press Ctrl+C in a terminal program and verify the WM/xserver
# survived and can still spawn another terminal.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//')
timeout_bin=${TIMEOUT:-timeout}

work=$root/build/test-tinywm-pty
rm -rf "$work"
mkdir -p "$work"
media=$work/media.img
vars_copy=$work/OVMF_VARS.fd
log=$work/serial.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
cp -f "$vars" "$vars_copy"

(
    ready=0
    i=0
    while [ "$i" -lt 40 ]; do
        i=$((i + 1))
        sleep 1
        if grep -a -q 'disable_shell=0' "$log"; then
            ready=1
            break
        fi
    done
    if [ "$ready" -eq 0 ]; then
        printf 'suite-ready-timeout\r'
    fi
    sleep 1

    printf 'run /tinywm\r'
    sleep 8

    # F2: open a second terminal.  The QEMU monitor injects a real key event
    # that xserver forwards to TinyWM's root-window grab.
    printf '\001c'
    sleep 1
    printf 'sendkey f2\n'
    sleep 1
    printf '\001c'
    sleep 4

    # Run an interactive program in the terminal under the pointer, then ^C.
    printf 'vi\r'
    sleep 3
    printf '\001c'
    sleep 1
    printf 'sendkey ctrl-c\n'
    sleep 1
    printf '\001c'
    sleep 3

    # If TinyWM/xserver died, this F2 can no longer create a window.
    printf '\001c'
    sleep 1
    printf 'sendkey f2\n'
    sleep 1
    printf '\001c'
    sleep 4

    # Repeated F2 must open every window, not only every second one.  A fork
    # that kept the WM's X socket made the server deliver alternating root
    # grabs to the already-open terminal instead of the window manager.
    i=0
    while [ "$i" -lt 3 ]; do
        i=$((i + 1))
        printf '\001c'
        sleep 1
        printf 'sendkey f2\n'
        sleep 1
        printf '\001c'
        sleep 4
    done

    printf '\001c'
    sleep 1
    printf 'sendkey f12\n'
    sleep 1
    printf '\001c'
    sleep 3
    printf 'reboot\r'
    sleep 2
) | "$timeout_bin" 180 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -display none -serial mon:stdio -no-reboot >"$log" 2>&1 || true

fail=0
count() { grep -a -c "$1" "$log" 2>/dev/null || true; }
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

check 'TINYWM-READY' 'TinyWM started'
check 'WNKA-TERM-WINDOW' 'the first PTY terminal mapped a window'
spawns=$(count 'TINYWM-SPAWN terminal')
if [ "${spawns:-0}" -ge 6 ]; then
    printf 'PASS  F2 opened additional terminals (%s spawns)\n' "$spawns"
else
    printf 'FAIL  F2 did not open additional terminals (%s spawns)\n' "$spawns"
    fail=1
fi
titles=$(grep -a 'WNKA-TERM-WINDOW' "$log" | sed -n 's/.*title=//p' |
         tr -d '\r' | tr '\n' ' ')
expected='TERMINAL TERMINAL 2 TERMINAL 3 TERMINAL 4 TERMINAL 5 TERMINAL 6 '
if [ "$titles" = "$expected" ]; then
    printf 'PASS  every F2 created a new titled window\n'
else
    printf 'FAIL  terminal titles skipped or replaced a window: %s\n' "$titles"
    fail=1
fi
reject 'TINYWM-SERVER-GONE' 'TinyWM did not spin on a dead X connection'
check 'TINYWM-QUIT' 'TinyWM still handled F12 after Ctrl+C in a PTY'
reject 'KERNEL PANIC' 'no kernel panic'

if [ "$fail" -ne 0 ]; then
    printf '\n--- serial output ---\n'
    cat "$log"
    printf '\nLog kept in %s\n' "$log"
    exit 1
fi
printf '\nTINYWM-PTY PASS\n'
