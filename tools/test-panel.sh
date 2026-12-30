#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# wnka-panel regression: verify the auto-started English taskbar, START menu,
# desktop/bar right-click context menus, hover highlight, "New Terminal",
# "About" dialog and "Exit TinyWM" via QEMU monitor mouse input.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//')
timeout_bin=${TIMEOUT:-timeout}

work=$root/build/test-panel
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
    i=0
    while [ "$i" -lt 20 ]; do
        i=$((i + 1))
        sleep 1
        if grep -a -q 'WNKA-PANEL-READY' "$log"; then
            break
        fi
    done
    sleep 2

    # Enter the QEMU monitor.  The monitor mouse starts near (640, 400) on
    # the 1280x800 framebuffer; mouse_move takes relative screen deltas.
    printf '\001c'
    sleep 1

    # Click START at (57, 776) and pick "New Terminal" at (99, 632).
    printf 'mouse_move -583 376\n'
    sleep 1
    printf 'mouse_button 1\n'
    sleep 1
    printf 'mouse_button 0\n'
    sleep 2
    printf 'mouse_move 42 -144\n'
    sleep 1
    printf 'mouse_button 1\n'
    sleep 1
    printf 'mouse_button 0\n'
    sleep 2

    # Right-click the free desktop at (999, 198), hover "About" at (1049, 238).
    printf 'mouse_move 900 -432\n'
    sleep 1
    printf 'mouse_button 2\n'
    sleep 1
    printf 'mouse_button 0\n'
    sleep 2
    printf 'mouse_move 50 40\n'
    sleep 2
    printf 'screendump %s/hover.ppm\n' "$work"
    sleep 1
    printf 'mouse_button 1\n'
    sleep 1
    printf 'mouse_button 0\n'
    sleep 2
    printf 'screendump %s/about.ppm\n' "$work"
    sleep 1

    # Close the About dialog with its X box at (771, 323).
    printf 'mouse_move -278 85\n'
    sleep 1
    printf 'mouse_button 1\n'
    sleep 1
    printf 'mouse_button 0\n'
    sleep 2
    printf 'screendump %s/closed.ppm\n' "$work"
    sleep 1

    # Click START again and choose "Exit TinyWM" at (99, 728).
    printf 'mouse_move -714 451\n'
    sleep 1
    printf 'mouse_button 1\n'
    sleep 1
    printf 'mouse_button 0\n'
    sleep 2
    printf 'mouse_move 42 -46\n'
    sleep 1
    printf 'mouse_button 1\n'
    sleep 1
    printf 'mouse_button 0\n'
    sleep 2
    printf 'quit\n'
) | "$timeout_bin" 180 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -display none -serial mon:stdio -no-reboot >"$log" 2>&1 || true

for needle in 'TINYWM-PANEL-READY' 'WNKA-PANEL-READY' \
              'WNKA-PANEL-ACTION New Terminal' 'TINYWM-SPAWN terminal' \
              'WNKA-PANEL-MENU' 'WNKA-PANEL-ACTION About' \
              'WNKA-PANEL-ACTION Exit TinyWM' 'TINYWM-QUIT'; do
    if ! grep -a -q "$needle" "$log"; then
        printf 'PANEL-FAIL missing %s\n' "$needle"
        exit 1
    fi
done

python3 - "$work" <<'PY'
import sys
from PIL import Image

work = sys.argv[1]
hover = Image.open(f'{work}/hover.ppm')
about = Image.open(f'{work}/about.ppm')
closed = Image.open(f'{work}/closed.ppm')

# Hovering "About" paints a 238x34 blue highlight row in the popup menu.
blue = sum(1 for y in range(0, 756) for x in range(0, 1280)
           if hover.getpixel((x, y)) == (16, 64, 168))
if blue < 5000:
    print(f'PANEL-FAIL hover highlight blue={blue}')
    sys.exit(1)
# About dialog has a blue title bar and dark blue body.
if about.getpixel((500, 315)) != (16, 76, 184):
    print('PANEL-FAIL about dialog header missing')
    sys.exit(1)
# After closing, the dialog area shows the teal desktop again.
if closed.getpixel((500, 315)) != (0, 128, 128):
    print('PANEL-FAIL about dialog did not close')
    sys.exit(1)
PY

printf 'PANEL-TEST-OK\n'
