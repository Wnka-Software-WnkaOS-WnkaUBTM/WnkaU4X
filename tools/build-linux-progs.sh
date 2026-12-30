#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build small LSSFWO (Linux Sub-System For WnkaOS) programs for the initrd.
# Requires a host gcc with static glibc (gcc -static and -static-pie).
# All programs are compiled for baseline x86-64 (v1) via gcc-x86-64-v1.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cc="$root/tools/gcc-x86-64-v1"

"$cc" -static    -O2 -o "$root/initrd/programs/linux-hello" "$root/linux-progs/hello.c"
"$cc" -static    -O2 -o "$root/initrd/programs/procinfo"    "$root/linux-progs/procinfo.c"
"$cc" -static    -O2 -o "$root/initrd/programs/devtest"     "$root/linux-progs/devtest.c"
"$cc" -static    -O2 -o "$root/initrd/programs/main"        "$root/linux-progs/main.c"
"$cc" -static    -O2 -Wall -Wextra -Werror -o "$root/initrd/programs/fetch" \
    "$root/linux-progs/fetch.c"
"$cc" -static-pie -O2 -o "$root/initrd/programs/linux-tty"   "$root/linux-progs/tty.c"
# Raw C `_start` is entered directly by the kernel with %rsp 16-byte aligned,
# while GCC assumes a called function's %rsp (8 mod 16).  -mstackrealign adds
# the missing `and $-16, %rsp` before any SSE-based local stores.
"$cc" -static -nostdlib -no-pie -Wl,-e,_start -mstackrealign -O2 \
    -o "$root/initrd/programs/entry-check" "$root/linux-progs/entry-check.c"
# The raw-syscall tests run without glibc's TLS setup, so no stack canary may
# be emitted (%fs:0x28 would fault because the kernel does not install a canary).
"$cc" -static -nostdlib -no-pie -ffreestanding -fno-builtin -fno-stack-protector \
    -mstackrealign -Wl,-e,_start -O2 -o "$root/initrd/programs/abi-hardening" \
    "$root/linux-progs/abi-hardening.c"
"$cc" -static -nostdlib -no-pie -ffreestanding -fno-builtin -fno-stack-protector \
    -mstackrealign -Wl,-e,_start -O2 -o "$root/initrd/programs/fbtest" \
    "$root/linux-progs/fbtest.c"
# Minimal Xlib-compatible shim: a static archive linked only into the first
# graphical Linux client.  It never uses the host X11 libraries.
x11_dir="$root/linux-progs/x11"
mkdir -p "$x11_dir/build"
"$cc" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$x11_dir" -c \
    "$x11_dir/libx11_wnka.c" -o "$x11_dir/build/libx11_wnka.o"
rm -f "$x11_dir/build/libx11_wnka.a"
ar rcs "$x11_dir/build/libx11_wnka.a" "$x11_dir/build/libx11_wnka.o"
"$cc" -static -O2 -I"$x11_dir" -o "$root/initrd/programs/x11-hello" \
    "$root/linux-progs/x11_hello.c" "$x11_dir/build/libx11_wnka.a"
"$cc" -static -std=gnu11 -O2 -Wall -Wextra -Werror -I"$x11_dir" \
    -o "$root/initrd/programs/xserver" "$x11_dir/xserver.c"
"$cc" -static -O2 -Wall -Wextra -Werror -I"$x11_dir" \
    -o "$root/initrd/programs/tinywm" \
    "$x11_dir/tinywm.c" "$x11_dir/build/libx11_wnka.a"
"$cc" -static -O2 -Wall -Wextra -Werror -I"$x11_dir" \
    -o "$root/initrd/programs/wnka-panel" \
    "$x11_dir/wnka_panel.c" "$x11_dir/build/libx11_wnka.a"
"$cc" -static -O2 -Wall -Wextra -Werror -I"$x11_dir" \
    -o "$root/initrd/programs/wm-test" \
    "$x11_dir/wm_test.c" "$x11_dir/build/libx11_wnka.a"
"$cc" -static -O2 -Wall -Wextra -Werror -I"$x11_dir" \
    -o "$root/initrd/programs/wnka-term" \
    "$x11_dir/wnka_term.c" "$x11_dir/build/libx11_wnka.a"
"$cc" -static -O2 -o "$root/initrd/programs/ldssfwo-test" \
    "$root/linux-progs/ldssfwo_test.c"
"$cc" -static -O2 -o "$root/initrd/programs/ldssfwo-rtc-fb-test" \
    "$root/linux-progs/ldssfwo_rtc_fb_test.c"
"$cc" -static -O2 -o "$root/initrd/programs/as-check" "$root/linux-progs/as_check.c"
"$cc" -static -O2 -Wall -Wextra -Werror -o "$root/initrd/programs/socket-test" \
    "$root/linux-progs/socket_test.c"
"$cc" -static -O2 -Wall -Wextra -Werror -o "$root/initrd/programs/pty-echo" \
    "$root/linux-progs/pty_echo.c"
"$cc" -static -O2 -Wall -Wextra -Werror -o "$root/initrd/programs/pty-test" \
    "$root/linux-progs/pty_test.c"
"$cc" -static -O2 -Wall -Wextra -Werror -o \
    "$root/initrd/programs/pty-shell-test" \
    "$root/linux-progs/pty_shell_test.c"

file "$root/initrd/programs/linux-hello" \
     "$root/initrd/programs/procinfo" \
     "$root/initrd/programs/devtest" \
     "$root/initrd/programs/main" \
     "$root/initrd/programs/fetch" \
     "$root/initrd/programs/linux-tty" \
     "$root/initrd/programs/entry-check" \
     "$root/initrd/programs/abi-hardening" \
     "$root/initrd/programs/fbtest" \
     "$root/initrd/programs/x11-hello" \
     "$root/initrd/programs/xserver" \
     "$root/initrd/programs/tinywm" \
     "$root/initrd/programs/wnka-panel" \
     "$root/initrd/programs/wm-test" \
     "$root/initrd/programs/wnka-term" \
     "$root/initrd/programs/ldssfwo-test" \
     "$root/initrd/programs/ldssfwo-rtc-fb-test" \
     "$root/initrd/programs/as-check" \
     "$root/initrd/programs/socket-test" \
     "$root/initrd/programs/pty-echo" \
     "$root/initrd/programs/pty-test" \
     "$root/initrd/programs/pty-shell-test"
