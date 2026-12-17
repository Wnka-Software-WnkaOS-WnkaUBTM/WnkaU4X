#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Integration regression test for LSSFWO (Linux Sub-System For WnkaOS).
#
# It boots the image in headless QEMU and checks:
#   - /abi-hardening: getrandom(), openat() dirfd semantics, mkdir/chmod/
#                     utimensat, dup/dup2/fcntl, pipe2 ring buffer and getcwd()
#   - /entry-check: %rdx (rtld_fini) is NULL on user entry
#   - /wbhello:     WBLibC native C library: crt0, printf, strings, int 0x80
#   - /fbtest:      raw SYS_FB_INFO/SYS_FB_MAP geometry, mapping and pixel write
#   - /x11-hello:   static Xlib client talks the X11 wire protocol over
#                   AF_UNIX to the userspace /xserver, maps two z-ordered
#                   windows on the composited GOP surface, verifies pixels,
#                   buffering, Expose events, XCopyArea/XGetImage/XPutImage,
#                   blocks console redraws, reads keyboard events via
#                   XPending/XNextEvent/XLookupString, and closes on
#                   Ctrl+Esc or Ctrl+C
#   - /socket-test: AF_UNIX SOCK_STREAM socketpair/poll/shutdown, pathname and
#                   abstract listeners, connect/accept across fork(), and
#                   getsockname/getpeername
#   - /pty-test:    kernel pseudo-terminals: /dev/ptmx, /dev/pts/N, canonical
#                   line discipline, echo, ONLCR output and shared winsize
#   - /ldssfwo-test: LDSSFWO discovery syscalls and Linux char/mem.c subset
#                   (/dev/null and /dev/zero) as parallel LDSSFWO drivers
#   - /ldssfwo-rtc-fb-test: Linux rtc-cmos and /dev/fb0 driver ports with the
#                   rtc_time/FB ioctl ABIs and framebuffer mmap
#   - /linux-hello: static glibc reaches write(1) and exit_group(0)
#   - /procinfo:    static glibc reads generated /proc/version and /proc/uptime
#   - /fetch:       static glibc WnkaU4X system fetch: /etc/os-release, uname,
#                   gethostname, sysinfo, /proc/cpuinfo and TIOCGWINSZ
#   - /devtest:     static glibc exercises /dev/null, /dev/zero, /dev/urandom,
#                   /dev/tty termios ioctls and /dev/rtc
#   - /busybox:     third-party static binary: uname, cat, wc, ls, date,
#                   head, tail, echo, basename, dirname, grep, find, cp,
#                   mkdir, touch, chmod, rm, rmdir and vi through the same ABI
#   - vi:           bare command runs BusyBox vi, saves /mnt/vi-test.txt via
#                   poll(2), raw termios and VFS write
#   - /as:          static GNU as assembles /as-input.s into /mnt/as-test.o;
#                   /as-check then validates the ELF object through LSSFWO
#   - /tcc:         static TinyCC runs /tcc-input.c in-process, `tcc-test`
#                   compiles /tcc-test.c, and `tcc-libc-test` links against
#                   the minimal static /tcc/libc.a and launches its ELF
#   - WBLibC+TCC:   `tcc-wblibc-test` compiles /tcc-wblibc-test.c against
#                   /wblibc/libwblibc.a and launches the native ELF
#   - /bin:         bare command names (linux-hello, busybox wc, tcc) are
#                   found through the shell PATH instead of `run /...`
#   - busybox sh:   NOFORK applets run in-process (getcwd/getppid/prctl);
#                   external ELF commands use fork/execve/wait4
#   - /linux-tty:   static-pie glibc reads from the serial console and exits
#                   (read(0) echoes bytes as they arrive, before program output)
#
# The last two also exercise sysretq followed by a timer IRQ from CPL3; that
# used to fault with #GP(0x30) when CS pointed at the TSS descriptor.  Input
# starts with a cpuid readiness probe: the static GNU as makes the initrd much
# larger, so a fixed initial sleep can miss shell startup on a cold cache.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
# Use the very same QEMU configuration as `make run`; the previous copies
# diverged and hid ABI failures that ordinary boots would show.
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}

make -C "$root" image MEDIA_SMP=true >/dev/null
cp -f "$vars" "$root/build/OVMF_VARS.fd"

out=$(mktemp)
trap 'rm -f "$out"' EXIT

(
    # A clean build writes a larger initrd (the static GNU as), so a fixed
    # initial delay can miss shell startup on a cold cache.  Wait for the
    # shell config line instead of guessing a sleep value; this also works
    # with the baseline qemu64 CPU, which deliberately has no AVX.
    ready=0
    i=0
    while [ "$i" -lt 40 ]; do
        i=$((i + 1))
        sleep 1
        if grep -a -q 'disable_shell=0' "$out"; then
            ready=1
            break
        fi
    done
    if [ "$ready" -eq 0 ]; then
        printf 'suite-ready-timeout\r'
    fi
    sleep 1
    # A fresh live image starts with the first-boot OOBE prompt.  Skip it
    # explicitly so the first real command is not consumed as the answer.
    if grep -a -q 'Create account now?' "$out"; then
        printf 'n\r'
        sleep 1
    fi
    printf 'random 1\r'
    sleep 1
    printf 'kmod status\r'
    sleep 1
    printf 'kmod list\r'
    sleep 1
    printf 'kmod info kmod_probe.wkmod\r'
    sleep 1
    printf 'cat /proc/modules\r'
    sleep 1
    printf 'dev drivers\r'
    sleep 1
    printf 'kmod unload kmod_probe.wkmod\r'
    sleep 1
    printf 'cat /proc/modules\r'
    sleep 1
    printf 'kmod list\r'
    sleep 1
    printf 'kmod load kmod_probe.wkmod\r'
    sleep 1
    printf 'kmod info kmod_probe.wkmod\r'
    sleep 1
    printf 'run /abi-hardening\r'
    sleep 3
    printf 'run /entry-check\r'
    sleep 3
    printf 'run /wbhello\r'
    sleep 2
    printf 'run /fbtest\r'
    sleep 3
    printf 'run /x11-hello\r'
    sleep 3
    printf 'q\r'
    sleep 2
    printf '\033'
    sleep 2
    printf 'run /x11-hello\r'
    sleep 3
    printf 'q\r'
    sleep 2
    printf '\003'
    sleep 2
    printf 'run /socket-test\r'
    sleep 4
    printf 'run /pty-test\r'
    sleep 4
    printf 'run /ldssfwo-test\r'
    sleep 3
    printf 'run /ldssfwo-rtc-fb-test\r'
    sleep 4
    printf 'run /linux-hello\r'
    sleep 3
    printf 'run /procinfo\r'
    sleep 3
    printf 'fetch\r'
    sleep 3
    printf 'run /devtest\r'
    sleep 3
    printf 'run /as --version\r'
    sleep 2
    printf 'run /as -o /mnt/as-test.o /as-input.s\r'
    sleep 3
    printf 'run /as-check /mnt/as-test.o\r'
    sleep 2
    printf 'tcc -nostdlib -run /tcc-input.c\r'
    sleep 2
    printf 'tcc-test\r'
    sleep 3
    printf 'tcc-libc-test\r'
    sleep 3
    printf 'tcc-wblibc-test\r'
    sleep 4
    printf 'tcc -nostdlib -static -Wl,-e,_start -o /mnt/tcc-smoke /tcc-input.c\r'
    sleep 2
    printf 'run /mnt/tcc-smoke\r'
    sleep 2
    printf 'linux-hello\r'
    sleep 2
    printf 'busybox wc -l /README.txt\r'
    sleep 2
    printf 'run /busybox uname -a\r'
    sleep 1
    printf 'run /busybox cat /README.txt\r'
    sleep 1
    printf 'run /busybox wc -l /README.txt\r'
    sleep 1
    printf 'run /busybox ls /\r'
    sleep 1
    printf 'run /busybox ls -l /README.txt\r'
    sleep 1
    printf 'run /busybox ls -l .\r'
    sleep 1
    printf 'run /busybox date\r'
    sleep 1
    printf 'run /busybox head -n 5 /README.txt\r'
    sleep 1
    printf 'run /busybox tail -n 2 /README.txt\r'
    sleep 1
    printf 'run /busybox echo bb-echo-ok\r'
    sleep 1
    printf 'run /busybox basename /zz-basename-probe\r'
    sleep 1
    printf 'run /busybox dirname /zz-dirname-probe/file\r'
    sleep 1
    printf 'run /busybox grep WKernelU4X /README.txt\r'
    sleep 1
    printf 'run /busybox find /cfg -name system.conf\r'
    sleep 1
    printf 'run /busybox cp /README.txt /mnt/bbtest-README.txt\r'
    sleep 1
    printf 'run /busybox wc -l /mnt/bbtest-README.txt\r'
    sleep 1
    printf 'run /busybox mkdir /bb-fs\r'
    sleep 1
    printf 'run /busybox touch /bb-fs/touched\r'
    sleep 1
    printf 'run /busybox chmod 600 /bb-fs/touched\r'
    sleep 1
    printf 'run /busybox ls -l /bb-fs/touched\r'
    sleep 1
    printf 'run /busybox rm /bb-fs/touched\r'
    sleep 1
    printf 'run /busybox rmdir /bb-fs\r'
    sleep 1
    # Bare `vi` must dispatch to BusyBox vi, not the built-in fallback.  Type
    # text in insert mode, leave it with ESC, then :wq to write through VFS.
    printf 'vi /mnt/vi-test.txt\r'
    sleep 2
    printf 'iVI-BB-OK\033'
    sleep 1
    printf ':wq\r'
    sleep 2
    printf 'run /busybox cat /mnt/vi-test.txt\r'
    sleep 1
    # ash used to die on unsupported getcwd/getppid.  NOFORK applets still
    # execute in-process; this script covers that path separately from the
    # real fork/execve/wait4 test below.
    printf 'run /busybox sh /sh-test.sh\r'
    sleep 3
    # External commands must use real clone/execve/wait4, not an in-process
    # substitution.  /linux-hello is a host-built glibc ELF.
    printf 'run /busybox sh /sh-fork-test.sh\r'
    sleep 5
    printf 'run /linux-tty\r'
    sleep 2
    printf 'upper '
    sleep 1
    printf 'echo-probe\r'
    sleep 3
    printf 'suite\r'
    sleep 8
    printf 'exit\r'
    sleep 2
) | timeout 240 "$qemu" $qemuflags \
    -display none -serial stdio -no-reboot >"$out" 2>&1 || true

fail=0
check() {
    if grep -a -q -e "$1" "$out"; then
        printf 'PASS  %s\n' "$2"
    else
        printf 'FAIL  %s\n' "$2"
        fail=1
    fi
}

# Fetch tools colourise their labels; strip SGR escapes before matching them.
check_plain() {
    if sed -e 's/\x1b\[[0-9;]*m//g' "$out" | grep -a -q -e "$1"; then
        printf 'PASS  %s\n' "$2"
    else
        printf 'FAIL  %s\n' "$2"
        fail=1
    fi
}

# Host-side guard: every static Linux program must require only x86-64 v1.
# `x86 ISA used` may still list higher levels for libgcc's CPU-dispatched
# helpers; `x86 ISA needed` is the actual runtime requirement.
elf_fail=0
for path in "$root"/initrd/programs/*; do
    [ -f "$path" ] || continue
    file "$path" | grep -a -q ELF || continue
    notes=$(readelf -n "$path" 2>/dev/null | grep -a 'x86 ISA needed' || true)
    if printf '%s\n' "$notes" | grep -a -q -E 'x86-64-v[234]'; then
        printf 'FAIL  %s still requires %s\n' "$(basename "$path")" \
            "$(printf '%s\n' "$notes" | sed 's/^ *//')"
        elf_fail=1
    fi
done
if [ "$elf_fail" -eq 0 ]; then
    printf 'PASS  static programs require only x86-64-baseline\n'
else
    fail=1
fi
# WnkaUBTM parks APs in long mode via UEFI MP Services before ExitBootServices;
# the kernel releases them from WnkaBTIN v4 and runs a spinlock counter test.
check 'WnkaUBTM 0\.0\.5v Direct' 'bootloader reports version 0.0.5v Direct'
if grep -a -q '0\.0\.4v' "$out"; then
    printf 'FAIL  no stale 0.0.4v bootloader version\n'
    fail=1
else
    printf 'PASS  no stale 0.0.4v bootloader version\n'
fi
check 'WnkaBTIN v4: 4 cpus' 'WnkaUBTM published WnkaBTIN v4 with four CPUs'
for ap in 1 2 3; do
    check "\[smp\] AP $ap online: lapic_id=" "AP $ap entered the kernel LAPIC handoff"
done
ids=$(grep -a -o 'AP [123] online: lapic_id=[0-9][0-9]*' "$out" 2>/dev/null \
      | sed 's/.*lapic_id=//' | sort -u | wc -l)
if [ "$ids" -eq 3 ]; then
    printf 'PASS  each AP logged a distinct LAPIC ID\n'
else
    printf 'FAIL  each AP logged a distinct LAPIC ID\n'
    fail=1
fi
check '3/3 APs ready, counter=3000/3000: PASS' \
      'AP spinlock counter test produced the exact expected total'
check 'IPI deliveries: 3/3: PASS' 'BSP IPI vector 0x50 reached every AP'
check 'SMP-OK' 'WnkaBTIN v4 SMP startup self-test passed'
check 'multiprocessor scheduling enabled on 4 CPUs' \
      'all four CPUs joined the scheduler'
check 'SCHED-SMP-OK' 'pinned tasks ran on their assigned CPUs'
for cpu in 0 1 2 3; do
    check "\\[sched\\] pinned task ran on CPU $cpu (expected $cpu)" \
          "pinned task reported CPU $cpu"
done
check '\[sched\] pinned tasks completed on 4/4 CPUs: PASS' \
      'scheduler self-test counted all four CPUs'
if grep -a -q 'SCHED-FAIL' "$out"; then
    printf 'FAIL  no scheduler failure marker\n'
    fail=1
else
    printf 'PASS  no scheduler failure marker\n'
fi
# Regression: duplicating every executable into /bin pushed initrd.tar past the
# bootloader's 16 MiB payload cap, so it was silently skipped and every guest
# program disappeared.  Executables now live once under bin/ with root aliases.
check '-> InitRD: initrd.tar' 'bootloader loaded the LSSFWO initrd'
check "\[KmodD\] loaded 'kmod_probe\.wkmod'" 'KmodD loaded the GNU as boot module'
check "\[KmodD\] rejected 'kmod_bad\.wkmod': invalid WKMOD image" \
      'KmodD rejected the corrupt boot module'
check 'WKMOD-INIT OK' 'module init ran through the supplied log callback'
check 'WKMOD-CLEANUP ok' 'module cleanup ran on unload'
check 'KmodD daemon pid' 'KmodD daemon task is running'
check 'WKMOD-INFO ok' 'module info callback writes to the shell buffer'
check 'kmod_probe\.wkmod 8192 loaded 0' '/proc/modules reports the loaded module'
check 'kmod_probe\.wkmod 8192 unloaded 0' '/proc/modules reports the unloaded module'
check 'kmod_bad\.wkmod 8192 failed -22' '/proc/modules reports the rejected module'
check 'type=other .*v=1234 d=5678' 'module driver registered through sysdev'
# print_fixed() used to emit one log::printf("%c") per byte, so every CPU ID
# character got its own "[S.FFFF] " prefix.  The whole field must be one write.
check 'CPU vendor      : GenuineIntel' 'boot CPU vendor is one timestamped field'
check 'CPU brand       : QEMU' 'boot CPU brand is one timestamped field'
check 'secure: ChaCha20(' 'getrandom DRBG seeded from hardware entropy'
for name in getrandom-len-1 getrandom-len-7 getrandom-len-8 getrandom-len-9 \
            getrandom-len-255 getrandom-len-512 getrandom-badptr \
            getrandom-badflags getrandom-grnd-random-unsupported \
            getrandom-grnd-nonblock getrandom-grnd-insecure getrandom-zero; do
    check "$name: ok" "$name"
done
for name in openat-absolute-bad-dirfd openat-at-fdcwd openat-relative-bad-dirfd \
            openat-empty-path openat-trailing-slash-file openat-dotdot-clamped \
            open-directory openat-relative-dirfd openat-relative-dotdot-dirfd \
            openat-absolute-valid-dirfd open-file openat-nondir-dirfd \
            proc-open-read proc-version-content proc-write-rejected \
            proc-unlink-rejected mkdir-basic openat-create-in-new-dir \
            utimensat-basic chmod-basic stat-mode-and-time unlink-basic \
            rmdir-basic fd-open-basic fd-open-rdwr dup-basic fcntl-getfl \
            fcntl-dupfd dup-shares-offset dup-console dup2-redirect-stdout \
            dup2-stdout-content dup-badfd dup2-badfd dup3-same-fd \
            pipe2-basic pipe2-flags pipe2-empty-eagain pipe2-data pipe2-dup \
            pipe2-partial-write pipe2-full-eagain pipe2-eof pipe2-badflags \
            poll-regular-file poll-bad-fd poll-badptr poll-empty-timeout-zero \
            poll-pipe-ready poll-pipe-setup \
            ftruncate-open ftruncate-shrink ftruncate-grow ftruncate-badfd \
            ftruncate-readonly \
            getcwd64-basic getppid-parent prctl-name-roundtrip \
            prctl-unknown-option \
            mmap-upper-half-address mmap-upper-half-access munmap-upper-half \
            write-non-nul-buffer getcwd-basic getcwd-small-buffer \
            getcwd-badptr getcwd-zero-size newfstatat-dot-zeroext-fdcwd; do
    check "$name: ok" "$name"
done
check 'abi-hardening-ok' 'LSSFWO hardening suite'
check 'entry-rdx-ok' 'user entry clears %rdx (rtld_fini)'
wb_section=$(sed -n '/run \/wbhello/,/run \/fbtest/p' "$out")
if printf '%s\n' "$wb_section" | grep -a -q 'WBLIBC-OK argc=1 argv0=/wbhello' &&
   printf '%s\n' "$wb_section" | grep -a -q 'WBLIBC pid=[0-9][0-9]* ticks=[0-9][0-9]* hex=1234' &&
   printf '%s\n' "$wb_section" | grep -a -q 'exited with status 0'; then
    printf 'PASS  WBLibC native C library runs through crt0 and int 0x80\n'
else
    printf 'FAIL  WBLibC native C library runs through crt0 and int 0x80\n'
    fail=1
fi
for name in fb-info-metadata fb-info-badptr fb-map-out fb-map-idempotent \
            fb-map-badptr fb-map-pixel-write; do
    check "$name: ok" "$name"
done
check 'FBTEST-OK' 'LSSFWO framebuffer info/map ABI suite'
check 'X11-SHIM-OK display=[0-9][0-9]*x[0-9][0-9]* depth=32' \
      'X11 client connects to the userspace server'
check 'X11-WINDOW-MAPPED window=[0-9][0-9]* geometry=80,60,640,360' \
      'Linux client creates and maps a real window'
check 'X11-DRAW-OK title=X11 ON WKERNELU4X glyphs=28' \
      'Linux client draws a framed panel with Xlib calls'
check 'X11-PIXEL-OK fill=1a3a6a border=2a7fff text=7ee787' \
      'drawn pixels are really present in the framebuffer'
check 'X11-ZORDER-OK top=3a2b5a' \
      'second window is composited above the first'
check 'X11-OVERLAY-OK hidden=3a2b5a' \
      'overlapping pixels belong to the top window'
check 'X11-EXPOSE-OK window=[0-9][0-9]*' \
      'mapping a window reports an Expose event'
check 'X11-BUFFER-OK hidden=1a3a6a visible=ff0000' \
      'offscreen drawing reaches the screen only on XFlush'
check 'X11-COPY-OK pixel=ff0000' \
      'XCopyArea moves pixels between window buffers'
check 'X11-IMAGE-OK get=20x10' \
      'XGetImage reads a window buffer'
check 'X11-PUTIMAGE-OK pixel=ff0000' \
      'XPutImage writes an XImage into a window'
check 'X11-CLEAR-OK pixel=2b1f3a' \
      'XClearArea restores the window background'
check 'X11-LOWER-OK hidden=1a3a6a' \
      'XLowerWindow hides a window behind another one'
check 'X11-RAISE-OK shown=3a2b5a' \
      'XRaiseWindow brings a window to the front'
check 'X11-MOVE-OK from=420,220 to=580,360' \
      'XMoveWindow uses parent-relative coordinates'
check 'X11-RESIZE-OK 100x60' \
      'XResizeWindow reallocates the offscreen buffer'
check 'X11-CONSOLE-BLOCKED-OK cursor=5,11' \
      'console redraws are blocked while the window is visible'
check 'X11-INPUT-READY press Q then ENTER' \
      'graphic client asks for keyboard input'
check 'X11-INPUT-OK key=q lookup=q' \
      'XNextEvent and XLookupString decode a key press'
check 'X11-PENDING-OK count=[1-9][0-9]*' \
      'XPending sees the next key without blocking'
check 'X11-INPUT-RETURN-OK' \
      'Enter terminates the keyboard input loop'
check 'X11-WAITING-FOR-CLOSE press Ctrl+Esc or Ctrl+C' \
      'graphics client waits for a close key'
check 'X11-CLOSE-KEY key=ctrl-esc' \
      'Ctrl+Esc closes the graphics client'
check 'X11-CLOSE-KEY key=ctrl-c' \
      'Ctrl+C closes the graphics client'
check 'X11-CONSOLE-RESTORED-OK pixel=000000' \
      'console clears the screen after the client exits'
check 'X11-HELLO-OK first Linux graphical program' \
      'first static Linux graphical program ran to completion'
if grep -a -q 'X11-[A-Z-]*-FAIL' "$out"; then
    printf 'FAIL  no X11 failure markers\n'
    fail=1
else
    printf 'PASS  no X11 failure markers\n'
fi
check 'SOCKET-TEST-OK pair=1 poll=1 shutdown=1 listen=1 accept=1 abstract=1' \
      'AF_UNIX stream sockets, poll, shutdown and fork/accept'
check 'PTY-TEST-PASS pty=0 path=/dev/pts/0' \
      'kernel pty: ptmx/pts, canonical input, echo, ONLCR and winsize'
for name in ldssfwo-info-abi ldssfwo-info-badptr ldssfwo-list-drivers \
             ldssfwo-open-badname ldssfwo-dev-null-open \
             ldssfwo-null-write-discard ldssfwo-null-read-eof \
             ldssfwo-null-lseek ldssfwo-null-ioctl ldssfwo-null-close \
             ldssfwo-sys-open-zero ldssfwo-zero-read \
             ldssfwo-zero-write-discard ldssfwo-zero-lseek \
             ldssfwo-zero-ioctl ldssfwo-zero-close ldssfwo-close-badfd; do
    check "$name: ok" "$name"
done
check 'LDSSFWO-OK' 'LDSSFWO Linux character driver port suite'
for name in ldssfwo-rtc-open ldssfwo-rtc-read-time ldssfwo-rtc-read-epoch \
            ldssfwo-rtc-set-rejected ldssfwo-rtc-close ldssfwo-fb-open \
            ldssfwo-fb-var-info ldssfwo-fb-fix-info ldssfwo-fb-put-rejected \
            ldssfwo-fb-blank ldssfwo-fb-bad-ioctl ldssfwo-fb-lseek-bad \
            ldssfwo-fb-read-write ldssfwo-fb-short-read \
            ldssfwo-fb-short-write ldssfwo-fb-read-at-end \
            ldssfwo-fb-mmap ldssfwo-fb-mmap-pixel \
            ldssfwo-fb-munmap ldssfwo-fb-close; do
    check "$name: ok" "$name"
done
check 'LDSSFWO-RTC-FB-OK' 'LDSSFWO Linux RTC and framebuffer driver ports'
check 'linux glibc: hello from WKernelU4X' 'static glibc writes to stdout'
check 'Kernel: Linux version' '/proc/version reads through glibc fopen/fgets'
check 'Uptime: [0-9][0-9]:[0-9][0-9]:[0-9][0-9]' \
      '/proc/uptime parses %lf and formats HH:MM:SS'
check_plain 'OS        : WnkaU4X (build) ppav (pre-pre-alpha-version)' \
            'fetch reports WnkaU4X ppav build'
check_plain 'Bootloader: WnkaUBTM' 'fetch reports WnkaUBTM bootloader'
check_plain 'Kernel    : Linux 6\.1\.0-wnka' 'fetch reads uname'
check_plain 'Host      : wnka' 'fetch reads gethostname'
if sed -e 's/\x1b\[[0-9;]*m//g' "$out" | grep -a -q 'WnkaOS 0\.0[12]v'; then
    printf 'FAIL  stale WnkaOS version label is still present\n'
    fail=1
else
    printf 'PASS  no stale WnkaOS version label\n'
fi
for name in dev-null-open dev-null-write dev-null-read dev-null-isatty-false \
             dev-zero-open dev-zero-read dev-zero-write-discard \
             dev-urandom-open dev-urandom-read dev-tty-open dev-tty-isatty \
             dev-tty-tcgets2 dev-tty-tcgetattr dev-tty-tcsetattr \
             dev-tty-termios-roundtrip \
             dev-tty-write dev-rtc-open dev-rtc-read dev-rtc-ioctl; do
    check "$name: ok" "$name"
done
check 'DEVTTY-OK' '/dev/tty write reaches the console'
check 'DEVTEST-OK' 'LSSFWO device ABI suite'
check 'GNU assembler (GNU Binutils) 2\.47' 'static GNU as runs through LSSFWO'
# Regression: the mmap arena used to start at a fixed 0x600000, inside the
# image of large static executables.  glibc then wrote heap data over the ELF
# code (e.g. __deregister_frame_info_bases at 0x602800) and faulted with #GP.
as_version_section=$(sed -n '/run \/as --version/,/run \/as -o /p' "$out")
if printf '%s\n' "$as_version_section" | grep -a -q 'exited with status 0' &&
   ! printf '%s\n' "$as_version_section" | grep -a -q '\[user\] exception'; then
    printf 'PASS  static GNU as heap does not overwrite its own ELF image\n'
else
    printf 'FAIL  static GNU as heap does not overwrite its own ELF image\n'
    fail=1
fi
check 'AS-CHECK-OK size=[0-9][0-9]* text=6' \
      'GNU as produced a valid x86-64 ELF object'
tcc_runs=$(grep -a -c 'TCC-RUN-OK' "$out" || true)
if [ "${tcc_runs:-0}" -ge 2 ]; then
    printf 'PASS  static TinyCC runs C in-process and emits an executable ELF\n'
else
    printf 'FAIL  static TinyCC runs C in-process and emits an executable ELF\n'
    fail=1
fi
check 'TCC-TEST-OK' 'tcc-test compiles /tcc-test.c and launches the ELF'
check 'TCC-LIBC-OK' 'tcc-libc-test links /tcc/libc.a and launches the ELF'
tcc_wblibc_section=$(sed -n '/tcc-wblibc-test/,/tcc -nostdlib -static -Wl,-e,_start -o \/mnt\/tcc-smoke/p' "$out")
if printf '%s\n' "$tcc_wblibc_section" | grep -a -q 'TCC-WBLIBC-OK argc=1 argv0=/mnt/tcc-wblibc' &&
   printf '%s\n' "$tcc_wblibc_section" | grep -a -q 'TCC-WBLIBC pid=[0-9][0-9]* ticks=[0-9][0-9]* hex=abcd' &&
   printf '%s\n' "$tcc_wblibc_section" | grep -a -q 'exited with status 0' &&
   ! printf '%s\n' "$tcc_wblibc_section" | grep -a -q 'unresolved reference'; then
    printf 'PASS  TCC links guest C against WBLibC and launches the native ELF\n'
else
    printf 'FAIL  TCC links guest C against WBLibC and launches the native ELF\n'
    fail=1
fi
wc_count=$(grep -a -c '45 /README.txt' "$out" || true)
if [ "${wc_count:-0}" -ge 2 ]; then
    printf 'PASS  bare busybox resolves through /bin\n'
else
    printf 'FAIL  bare busybox resolves through /bin\n'
    fail=1
fi
hello_count=$(grep -a -c 'linux glibc: hello from WKernelU4X' "$out" || true)
if [ "${hello_count:-0}" -ge 2 ]; then
    printf 'PASS  bare linux-hello resolves through /bin\n'
else
    printf 'FAIL  bare linux-hello resolves through /bin\n'
    fail=1
fi
check 'Linux wnka .*WKernelU4X x86_64' 'busybox uname reads kernel utsname'
check 'The archive is built by the top-level Makefile' 'busybox cat reads a file'
check '45 /README.txt' 'busybox wc counts lines'
check 'installer.wsh' 'busybox ls lists directory entries'
check '-rw-r--r--    1 0        0  *[0-9][0-9]*' \
      'busybox ls -l reports file metadata'
# Regression: newfstatat(AT_FDCWD, ".", ...) used to compare dirfd only against
# the sign-extended 64-bit -100.  glibc passes 0xffffff9c, so busybox got EBADF.
ls_dot_section=$(sed -n '/run \/busybox ls -l \./,/run \/busybox date/p' "$out")
if printf '%s\n' "$ls_dot_section" | grep -a -q 'README.txt' &&
   ! printf '%s\n' "$ls_dot_section" | grep -a -q 'Bad file descriptor'; then
    printf 'PASS  busybox ls -l . resolves relative paths against AT_FDCWD\n'
else
    printf 'FAIL  busybox ls -l . resolves relative paths against AT_FDCWD\n'
    fail=1
fi
check 'UTC 20[0-9][0-9]' 'busybox date uses RTC-backed wall clock'
check 'Try these shell commands:' 'busybox head reads the start of a file'
check 'BusyBox vi' 'busybox tail reads the end of a file'
check 'bb-echo-ok' 'busybox echo writes stdout'
check 'zz-basename-probe' 'busybox basename handles a path'
check '/zz-dirname-probe' 'busybox dirname handles a path'
check '/cfg/sys/system.conf' 'busybox find walks directories'
check '45 /mnt/bbtest-README.txt' 'busybox cp creates a file that wc can read'
check '-rw-------' 'busybox chmod changes the mode reported by ls -l'
# Regression: poll(2) used to be -ENOSYS, so BusyBox vi printed
# "poll: Function not implemented" and could not wait for keypresses.  The
# extracted section starts at the cat command, so the typed text cannot be
# mistaken for a successful save by vi's own screen redraw.
vi_section=$(sed -n '/vi \/mnt\/vi-test.txt/,/run \/linux-tty/p' "$out")
clear_seq=$(printf '\033[2J\033[H')
if printf '%s\n' "$vi_section" | grep -a -q 'VI-BB-OK' &&
   printf '%s\n' "$vi_section" | grep -a -q 'exited with status 0' &&
   printf '%s\n' "$vi_section" | grep -a -F -q "$clear_seq" &&
   ! printf '%s\n' "$vi_section" | grep -a -q 'poll: Function not implemented'; then
    printf 'PASS  bare vi runs BusyBox vi and saves through the VFS\n'
else
    printf 'FAIL  bare vi runs BusyBox vi and saves through the VFS\n'
    fail=1
fi
sh_section=$(sed -n '/run \/busybox sh \/sh-test.sh/,/run \/linux-tty/p' "$out")
if printf '%s\n' "$sh_section" | grep -a -q 'SH-NOFORK-OK' &&
   printf '%s\n' "$sh_section" | grep -a -q 'SH-NOFORK-WRITE-OK' &&
   printf '%s\n' "$sh_section" | grep -a -q 'exited with status 0' &&
   ! printf '%s\n' "$sh_section" | grep -a -q 'unsupported linux syscall'; then
    printf 'PASS  busybox sh runs NOFORK applets without fork/execve\n'
else
    printf 'FAIL  busybox sh runs NOFORK applets without fork/execve\n'
    fail=1
fi
fork_section=$(sed -n '/run \/busybox sh \/sh-fork-test.sh/,/run \/linux-tty/p' "$out")
if printf '%s\n' "$fork_section" | grep -a -q 'SH-FORK-OK' &&
   printf '%s\n' "$fork_section" | grep -a -q 'hello from WKernelU4X' &&
   printf '%s\n' "$fork_section" | grep -a -q 'SH-WAIT-OK' &&
   printf '%s\n' "$fork_section" | grep -a -q 'exited with status 0' &&
   ! printf '%s\n' "$fork_section" | grep -a -q "can't fork" &&
   ! printf '%s\n' "$fork_section" | grep -a -q 'unsupported linux syscall'; then
    printf 'PASS  busybox sh forks/execs external glibc ELF and waits\n'
else
    printf 'FAIL  busybox sh forks/execs external glibc ELF and waits\n'
    fail=1
fi
check 'upper echo-probe' 'LSSFWO read echoes typed input immediately'
check 'ECHO-PROBE' 'static-pie glibc reads serial stdin'

echo_line=$(grep -a -n -m1 'upper echo-probe' "$out" | cut -d: -f1 || true)
result_line=$(grep -a -n -m1 'ECHO-PROBE' "$out" | cut -d: -f1 || true)
if [ -n "$echo_line" ] && [ -n "$result_line" ] && [ "$echo_line" -lt "$result_line" ]; then
    printf 'PASS  echo is emitted before program output\n'
else
    printf 'FAIL  echo is emitted before program output\n'
    fail=1
fi

check 'LSSFWO-SUITE-OK' 'userspace ABI suite passes'
check 'LSSFWO-SUITE 10/10' 'userspace ABI suite covers all checks'

if grep -a -q 'unsupported linux syscall' "$out"; then
    printf 'FAIL  no unsupported linux syscalls during the suite\n'
    fail=1
else
    printf 'PASS  no unsupported linux syscalls during the suite\n'
fi

if grep -a -q 'KERNEL PANIC' "$out"; then
    printf 'FAIL  no kernel panic\n'
    fail=1
else
    printf 'PASS  no kernel panic\n'
fi

if [ "$fail" -ne 0 ]; then
    printf '\n--- QEMU serial output ---\n'
    cat "$out"
    exit 1
fi
printf '\nALL PASS\n'
