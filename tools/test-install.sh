#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Integration test for the WnkaOS installer.
#
# Boots the installation media in headless QEMU and checks:
#   - `install sda` without -y is cancelled by answering "no" and leaves the
#     target untouched
#   - a 128 MiB disk (the installation media itself) is rejected as too small
#   - `install sda -y` creates a GPT with a 128 MiB EFI System Partition and a
#     data partition, formats both as FAT32, and copies the payload
#   - the installed ESP contains EFI/BOOT/BOOTX64.EFI plus kernel.elf,
#     initrd.tar, boot.cfg and system.info, byte-identical to build/winst
#   - the data partition contains the expected files
#   - the installed disk boots by itself (no installation media) and reaches
#     the WnkaOS shell
#   - a file written to p2 survives a reboot
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qemu=${QEMU:-qemu-system-x86_64}
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}
qemuflags=${QEMUFLAGS:-$(make -s -C "$root" print-qemuflags)}
# Machine/CPU options only; the disk layout is built explicitly below so the
# test never touches the user's build/data.img (which `make run` may hold).
base=$(printf '%s\n' "$qemuflags" | sed 's/ -drive .*//')
timeout_bin=${TIMEOUT:-timeout}

work=$root/build/test-install
rm -rf "$work"
mkdir -p "$work"

media=$work/media.img
target=$work/target.img
spare=$work/spare.img
vars_copy=$work/OVMF_VARS.fd
install_log=$work/install.log
boot1_log=$work/boot1.log
boot2_log=$work/boot2.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
truncate -s 1024M "$target"
truncate -s 1024M "$spare"
cp -f "$vars" "$vars_copy"

fail=0
check_file() {
    if grep -a -q -e "$2" "$1"; then
        printf 'PASS  %s\n' "$3"
    else
        printf 'FAIL  %s\n' "$3"
        fail=1
    fi
}
check_cmp() {
    if cmp -s "$1" "$2"; then
        printf 'PASS  %s\n' "$3"
    else
        printf 'FAIL  %s\n' "$3"
        fail=1
    fi
}
check_absent() {
    if grep -a -q -e "$2" "$1"; then
        printf 'FAIL  %s\n' "$3"
        fail=1
    else
        printf 'PASS  %s\n' "$3"
    fi
}

# ---------------------------------------------------------------- installation
( sleep 8
  printf 'install sda\r'
  sleep 2
  printf 'no\r'
  sleep 2
  printf 'install sdc -y\r'
  sleep 3
  printf 'install sda -y\r'
  sleep 150
  printf 'install sdb -y -n 3\r'
  sleep 160
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 400 "$qemu" $base \
    -drive "if=pflash,format=raw,readonly=on,file=$code" \
    -drive "if=pflash,format=raw,file=$vars_copy" \
    -drive "if=none,id=media,format=raw,file=$media" \
    -device ide-hd,drive=media \
    -drive "if=none,id=t1,format=raw,file=$target" \
    -drive "if=none,id=t2,format=raw,file=$spare" \
    -device ahci,id=ahci0 \
    -device ide-hd,drive=t1,bus=ahci0.0 \
    -device ide-hd,drive=t2,bus=ahci0.1 \
    -display none -serial stdio -no-reboot >"$install_log" 2>&1 || true

check_file "$install_log" 'Type .yes. to install' 'install without -y asks for confirmation'
check_file "$install_log" 'install: cancelled' 'answering "no" cancels the installation'
check_file "$install_log" 'install: sdc: disk is smaller than 256 MiB' \
           'the 128 MiB media is rejected as an installation target'
check_file "$install_log" 'Installation complete' 'install sda -y completes'
check_file "$install_log" '\[install\] 100%  Installation complete' \
           'installer reports 100%'
check_absent "$install_log" 'install: FAILED' 'installer did not report a failure'
check_absent "$install_log" 'KERNEL PANIC' 'no kernel panic during installation'

# ------------------------------------------------------------------- layout
sfdisk -d "$target" >"$work/gpt.txt" 2>/dev/null || true
check_file "$work/gpt.txt" 'type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B' \
           'GPT partition 1 has the EFI System Partition GUID'
check_file "$work/gpt.txt" 'type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7' \
           'GPT partition 2 has the basic data GUID'
check_file "$work/gpt.txt" '^[^ ]*1 : start= *2048, size= *262144' \
           'ESP is 128 MiB and starts on a 1 MiB boundary'

esp_lba=$(sed -n 's/.*1 : start= *\([0-9][0-9]*\).*/\1/p' "$work/gpt.txt")
data_lba=$(sed -n 's/.*2 : start= *\([0-9][0-9]*\).*/\1/p' "$work/gpt.txt")
if [ -n "$esp_lba" ] && [ -n "$data_lba" ]; then
    printf 'PASS  parsed partition offsets (esp=%s data=%s)\n' "$esp_lba" "$data_lba"
else
    printf 'FAIL  could not parse partition offsets from sfdisk\n'
    fail=1
fi

# ------------------------------------------- install -n 3 (multiple data parts)
check_file "$install_log" 'Layout      : GPT, p1 ESP 128 MiB, 3 DATA partitions' \
           'install -n 3 reports three data partitions'
if [ "$(grep -a -c 'Installation complete' "$install_log")" -ge 2 ]; then
    printf 'PASS  both installs reach 100%%\n'
else
    printf 'FAIL  both installs reach 100%%\n'
    fail=1
fi
check_file "$install_log" 'GPT created (ESP 128 MiB, DATA [0-9]' \
           'install -n 3 creates the DATA partition'
check_file "$install_log" 'GPT created (ESP 128 MiB, DATA2 ' \
           'install -n 3 creates the DATA2 partition'
check_file "$install_log" 'GPT created (ESP 128 MiB, DATA3 ' \
           'install -n 3 creates the DATA3 partition'

sfdisk -d "$spare" >"$work/gpt3.txt" 2>/dev/null || true
check_file "$work/gpt3.txt" '^[^ ]*1 : start= *2048, size= *262144.*type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B' \
           'multi-partition layout keeps the 128 MiB ESP first'
data_count=$(grep -c 'type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7' \
                  "$work/gpt3.txt" 2>/dev/null || true)
if [ "$data_count" -eq 3 ]; then
    printf 'PASS  install -n 3 creates three basic-data partitions\n'
else
    printf 'FAIL  install -n 3 creates three basic-data partitions (got %s)\n' \
           "$data_count"
    fail=1
fi

# Every data partition must be a mountable FAT32 volume.
for index in 2 3 4; do
    lba=$(sed -n "s/.*$index : start= *\\([0-9][0-9]*\\).*/\\1/p" \
                 "$work/gpt3.txt")
    if [ -n "$lba" ] &&
       mdir -i "$spare@@$((lba * 512))" ::/ >"$work/part$index.txt" 2>&1; then
        printf 'PASS  p%s is a readable FAT32 volume\n' "$index"
    else
        printf 'FAIL  p%s is a readable FAT32 volume\n' "$index"
        fail=1
    fi
done

# ------------------------------------------------------------------- ESP
esp=$work/esp
data=$work/data
mkdir -p "$esp" "$data"
mdir -i "$target@@$((esp_lba * 512))" ::/ >"$work/esp.txt" 2>&1 || true
mdir -i "$target@@$((esp_lba * 512))" ::/EFI/BOOT >"$work/esp-boot.txt" 2>&1 || true
mdir -i "$target@@$((data_lba * 512))" ::/ >"$work/data.txt" 2>&1 || true

check_file "$work/esp-boot.txt" 'BOOTX64  EFI' 'ESP contains EFI/BOOT/BOOTX64.EFI'
check_file "$work/esp.txt" 'KERNEL   ELF' 'ESP contains kernel.elf'
check_file "$work/esp.txt" 'INITRD   TAR' 'ESP contains initrd.tar'
check_file "$work/esp.txt" 'BOOT     CFG' 'ESP contains boot.cfg'
check_file "$work/esp.txt" 'system.info' 'ESP contains system.info'
check_file "$work/esp.txt" 'INSTALLED' 'ESP contains the INSTALLED marker'

mcopy -i "$target@@$((esp_lba * 512))" ::/EFI/BOOT/BOOTX64.EFI "$esp/BOOTX64.EFI"
mcopy -i "$target@@$((esp_lba * 512))" ::/kernel.elf "$esp/kernel.elf"
mcopy -i "$target@@$((esp_lba * 512))" ::/initrd.tar "$esp/initrd.tar"
mcopy -i "$target@@$((esp_lba * 512))" ::/boot.cfg "$esp/boot.cfg"
mcopy -i "$target@@$((esp_lba * 512))" ::/system.info "$esp/system.info"

payload=$root/build/winst/payload
check_cmp "$esp/BOOTX64.EFI" "$payload/BOOTX64.EFI" 'installed bootloader is byte-identical'
check_cmp "$esp/kernel.elf" "$payload/kernel.elf" 'installed kernel is byte-identical'
check_cmp "$esp/initrd.tar" "$payload/initrd.tar" 'installed initrd is byte-identical'
check_cmp "$esp/boot.cfg" "$payload/boot.cfg" 'installed boot.cfg is byte-identical'
check_cmp "$esp/system.info" "$payload/system.info" 'installed system.info is byte-identical'

# ------------------------------------------------------------------- DATA
check_file "$work/data.txt" 'README   TXT' 'data partition contains README.txt'
check_file "$work/data.txt" 'INSTALLED' 'data partition contains the INSTALLED marker'
check_file "$work/data.txt" 'Documents' 'data partition contains Documents/'

# ------------------------------------------------------- boot installed disk
boot_flags() {
    printf '%s\n' \
        -drive "if=pflash,format=raw,readonly=on,file=$code" \
        -drive "if=pflash,format=raw,file=$vars_copy" \
        -drive "if=none,id=t1,format=raw,file=$target" \
        -device ide-hd,drive=t1
}

# Wait until the guest shell is ready.  An installed disk with no accounts
# shows the first-boot OOBE question before the shell prompt; answer "n" so
# it does not swallow the first test command.
wait_shell() {
    log=$1
    i=0
    while [ "$i" -lt 40 ]; do
        i=$((i + 1))
        sleep 1
        if grep -a -q 'Create account now? (y/n):' "$log"; then
            printf 'n\r'
            break
        fi
        if grep -a -q 'wnka:/>' "$log"; then break; fi
    done
    i=0
    while [ "$i" -lt 20 ]; do
        i=$((i + 1))
        sleep 1
        if grep -a -q 'wnka:/>' "$log"; then break; fi
    done
    sleep 1
}

# First boot: the installed system auto-switches root to p2 (DATA).  Verify
# the marker, programs copied by the installer, write a persistence file and
# reboot.  -no-reboot turns `reboot` into a clean QEMU exit.
( wait_shell "$boot1_log"
  printf 'cat /installed\r'
  sleep 2
  printf 'ls /bin\r'
  sleep 2
  printf 'cat /sys/programs.version\r'
  sleep 2
  printf 'write /persist.txt install-persistence-ok\r'
  sleep 2
  printf 'lsblk\r'
  sleep 2
  printf 'reboot\r'
  sleep 5
) | "$timeout_bin" 180 "$qemu" $base $(boot_flags) \
    -display none -serial stdio -no-reboot >"$boot1_log" 2>&1 || true

check_file "$boot1_log" 'root switched to installed DATA partition' \
           'installed boot auto-switches root to p2'
check_file "$boot1_log" 'WKernelU4X data partition formatted by the installer' \
           'installed disk boots and p2 is readable'
check_file "$boot1_log" 'busybox' 'p2 contains /bin/busybox after install'
check_file "$boot1_log" 'tcc' 'p2 contains /bin/tcc after install'
check_file "$boot1_log" 'as' 'p2 contains /bin/as after install'
check_file "$boot1_log" 'tinywm' 'p2 contains /bin/tinywm after install'
check_file "$boot1_log" 'wnka-panel' 'p2 contains /bin/wnka-panel after install'
check_file "$boot1_log" 'wnka-programs=1' 'programs marker present on p2'
check_absent "$boot1_log" 'KERNEL PANIC' 'no kernel panic on first installed boot'

# Second boot: the file written on p2 must still be there (no manual root switch).
( wait_shell "$boot2_log"
  printf 'cat /persist.txt\r'
  sleep 2
  printf 'reboot\r'
  sleep 2
) | "$timeout_bin" 150 "$qemu" $base $(boot_flags) \
    -display none -serial stdio -no-reboot >"$boot2_log" 2>&1 || true

check_file "$boot2_log" 'install-persistence-ok' \
           'a file written to p2 survives a reboot'
check_absent "$boot2_log" 'KERNEL PANIC' 'no kernel panic on second installed boot'

if [ "$fail" -ne 0 ]; then
    printf '\n--- installation log (tail) ---\n'
    tail -n 80 "$install_log" || true
    printf '\n--- first installed boot (tail) ---\n'
    tail -n 60 "$boot1_log" || true
    printf '\n--- second installed boot (tail) ---\n'
    tail -n 60 "$boot2_log" || true
    printf '\nLogs and images kept in %s\n' "$work"
    exit 1
fi
printf '\nINSTALL PASS\n'
