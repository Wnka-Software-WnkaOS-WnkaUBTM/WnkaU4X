#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build a Linux 6.x guest test image for WnkaLVM:
#   - Tiny Core CorePure64 17.1 (Linux 6.18.35-tinycore64) kernel and rootfs
#   - out-of-tree /dev/wnkalvm guest module
#   - userspace protocol smoke test loaded from an initramfs overlay
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=${LVM_GUEST_WORK:-$root/build/lvm-guest}
iso_url=${CORE_ISO_URL:-https://distro.ibiblio.org/tinycorelinux/17.x/x86_64/release/CorePure64-17.1.iso}
kernel_url=${KERNEL_SRC_URL:-https://distro.ibiblio.org/tinycorelinux/17.x/x86_64/release/src/kernel/linux-6.18.35-patched.tar.xz}
config_url=${KERNEL_CONFIG_URL:-https://distro.ibiblio.org/tinycorelinux/17.x/x86_64/release/src/kernel/linux-6.18.35/config-6.18.35-tinycore64}
cc=${CC:-$root/tools/gcc-x86-64-v1}

mkdir -p "$work"
# Serialize concurrent `make run-lvm` / `make lvm-guest` invocations sharing
# this work directory; extraction is not safe to run twice at once.
exec 9>"$work/.build.lock"
flock 9

cd "$work"

iso=$work/CorePure64-17.1.iso
kernel_tar=$work/linux-6.18.35-patched.tar.xz

# A curl interrupted mid-transfer leaves a non-empty but unusable archive.
# Always validate before trusting a cached download.
valid_iso() {
    [ -s "$1" ] && bsdtar -tf "$1" boot/corepure64.gz >/dev/null 2>&1
}
valid_kernel_tar() {
    [ -s "$1" ] && xz -t "$1" >/dev/null 2>&1
}

iso_changed=0
if ! valid_iso "$iso"; then
    rm -f "$iso"
    curl -fL --retry 2 -o "$iso" "$iso_url"
    iso_changed=1
fi
if [ "$iso_changed" -ne 0 ] || [ ! -s boot/vmlinuz64 ] || [ ! -s boot/corepure64.gz ] ||
   ! gzip -t boot/corepure64.gz >/dev/null 2>&1; then
    rm -rf boot
    mkdir boot
    bsdtar -x -f "$iso" boot/vmlinuz64 boot/corepure64.gz
fi

if [ -n "${KERNEL_SRC:-}" ]; then
    kernel_src=$KERNEL_SRC
else
    kernel_src=$work/linux-6.18.35
    if [ ! -f "$kernel_src/Makefile" ]; then
        if ! valid_kernel_tar "$kernel_tar"; then
            rm -f "$kernel_tar"
            curl -fL --retry 2 -o "$kernel_tar" "$kernel_url"
        fi
        rm -rf "$kernel_src"
        tar -xf "$kernel_tar"
        # The archive may unpack as either linux-6.18.35 or
        # linux-6.18.35-patched.  Never move a directory into itself.
        if [ ! -f "$kernel_src/Makefile" ]; then
            if [ -f linux-6.18.35-patched/Makefile ]; then
                mv linux-6.18.35-patched "$kernel_src"
            elif [ -f linux-6.18.35/Makefile ] && \
                 [ "$kernel_src" != "$work/linux-6.18.35" ]; then
                mv linux-6.18.35 "$kernel_src"
            fi
        fi
        if [ ! -f "$kernel_src/Makefile" ]; then
            printf 'failed to unpack Linux source from %s\n' "$kernel_tar" >&2
            exit 1
        fi
    fi
fi
if [ ! -f "$kernel_src/.config" ]; then
    curl -fsSL -o "$kernel_src/.config" "$config_url"
fi
if [ ! -f "$kernel_src/include/generated/autoconf.h" ]; then
    make -C "$kernel_src" olddefconfig >/dev/null
    make -C "$kernel_src" modules_prepare >/dev/null
fi

# Build out of the source tree so kbuild artifacts never pollute the repo.
guest_build=$work/guest-build
rm -rf "$guest_build"
mkdir -p "$guest_build"
cp -f "$root/lvm/guest/Makefile" "$root/lvm/guest/wnkalvm_guest.c" \
    "$root/lvm/guest/wnkalvm_proto.h" "$guest_build/"

# Tiny Core ships modules but not Module.symvers.  With the official config
# the module still loads into the matching kernel; modpost only warns that it
# cannot verify the symbol CRCs from a full local build.
KBUILD_MODPOST_WARN=1 make -C "$kernel_src" M="$guest_build" modules >/dev/null
cp -f "$guest_build/wnkalvm_guest.ko" "$work/wnkalvm_guest.ko"

"$cc" -std=c11 -O2 -Wall -Wextra -Werror -static \
    -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables \
    -I"$root/lvm/guest" -o "$work/wnkalvm_guest_test" \
    "$root/lvm/guest/wnkalvm_guest_test.c"

overlay=$work/overlay
rm -rf "$overlay"
mkdir -p "$overlay/lvm"
cp -f "$work/wnkalvm_guest.ko" "$overlay/lvm/"
cp -f "$work/wnkalvm_guest_test" "$overlay/lvm/"
cat >"$overlay/init" <<'EOF'
#!/bin/sh
mount -t proc none /proc
mount -t sysfs none /sys
# CorePure64 has CONFIG_DEVTMPFS disabled, so misc_register() cannot create
# /dev/wnkalvm on its own.  Create the misc node from /proc/misc instead.
insmod /lvm/wnkalvm_guest.ko
minor=$(awk '$2 == "wnkalvm" { print $1 }' /proc/misc)
if [ -n "$minor" ]; then
    mknod /dev/wnkalvm c 10 "$minor"
fi
/lvm/wnkalvm_guest_test
echo WNKALVM-GUEST-BOOT-DONE
exec /bin/sh
EOF
chmod +x "$overlay/init"

(cd "$overlay" && find . -mindepth 1 -print0 | cpio -0 -o -H newc --quiet) \
    >"$work/overlay.cpio"
gzip -dc "$work/boot/corepure64.gz" >"$work/combined.cpio"
cat "$work/overlay.cpio" >>"$work/combined.cpio"
gzip -9 -c "$work/combined.cpio" >"$work/overlay.cpio.gz"

printf 'LVM_GUEST_KERNEL=%s\n' "$work/boot/vmlinuz64"
printf 'LVM_GUEST_INITRD=%s\n' "$work/overlay.cpio.gz"
