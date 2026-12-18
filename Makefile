# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build the WnkaUBTM bootloader and the C++ kernel, then assemble a bootable
# FAT image for QEMU/OVMF.

BOOT_EFI   := bootloader/target/x86_64-unknown-uefi/release/wnka_ubtm.efi
KERNEL_ELF := kernel/build/kernel.elf
IMAGE      := build/esp.img
DATA_IMAGE  := build/data.img
DATA_IMAGE2 := build/data2.img

INITRD_DIR   := initrd
INITRD_TAR   := build/initrd.tar
# Physical layout is grouped by purpose; --transform below flattens docs and
# scripts into the VFS root.  Programs live in initrd/bin (the shell PATH) and
# are aliased to root paths such as /hello by the kernel, so the archive stores
# each executable only once.
# Recursive expansion: bin/ is populated by the image prerequisites, so the
# file list must be computed when the tar recipe runs.
INITRD_FILES = $(shell cd $(INITRD_DIR) && find . -path './programs' -prune -o -type f -printf '%P\n' | sort)

INSTALLER_DIR   := initrd
WINST_DIR       := build/winst
WINST_TAR       := build/winst.tar

USER_DIR      := kernel/user
USER_BUILD    := $(USER_DIR)/build
USER_PROGRAMS := $(USER_BUILD)/hello $(USER_BUILD)/systest
USER_SOURCES  := $(wildcard $(USER_DIR)/src/*.cpp) $(USER_DIR)/include/syscall.h \
                 $(USER_DIR)/linker.ld $(USER_DIR)/Makefile

LINUX_PROGRAM_DIR := initrd/programs
LINUX_SOURCES     := $(wildcard linux-progs/*.c) \
                     $(wildcard linux-progs/x11/*.c) \
                     $(wildcard linux-progs/x11/*.h) \
                     $(wildcard linux-progs/x11/X11/*.h) \
                     tools/build-linux-progs.sh tools/gcc-x86-64-v1
LINUX_STAMP       := build/.linux-progs.stamp

# Private baseline x86-64 (v1) glibc used by every Linux-side static binary.
GLIBC_V1_VERSION  := 2.44
GLIBC_V1_PREFIX   := $(CURDIR)/build/glibc-v1
GLIBC_V1_STAMP    := build/.glibc-v1.stamp

# WBLibC is a separate C library for the native int 0x80 ABI.  It must not
# share sources, flags or artifacts with the LSSFWO/Linux program build above.
WBLIBC_SOURCES := $(wildcard wblibc/include/*.h) \
                  $(wildcard wblibc/src/*) \
                  $(wildcard wblibc/examples/*) \
                  wblibc/linker.ld tools/build-wblibc.sh
WBLIBC_STAMP   := build/.wblibc.stamp

BUSYBOX_VERSION := 1.36.1
BUSYBOX_SOURCES := third_party/busybox-$(BUSYBOX_VERSION).tar.bz2 \
                   tools/build-busybox.sh tools/gcc-x86-64-v1
BUSYBOX_STAMP   := build/.busybox.stamp

# A static GNU assembler for the guest, built from vendored binutils sources.
AS_VERSION  := 2.47
AS_SOURCES  := third_party/binutils-$(AS_VERSION).tar.xz tools/build-as.sh \
               tools/gcc-x86-64-v1
AS_STAMP    := build/.as.stamp

# Static TinyCC for in-guest C compilation, built from a vendored snapshot.
TCC_VERSION  := 0.9.28rc
TCC_SOURCES  := third_party/tcc-$(TCC_VERSION).tar.xz tools/build-tcc.sh \
                tools/gcc-x86-64-v1 initrd/docs/tcc-input.c initrd/docs/tcc-test.c \
                initrd/docs/tcc-libc-test.c $(wildcard initrd/tcc/include/*.h) \
                $(wildcard initrd/tcc-libc/*)
TCC_STAMP    := build/.tcc.stamp

# /bin holds the same executables as the flattened VFS root so the shell can
# start them by bare name (see PATH handling in kernel/src/core/shell.cpp).
BIN_DIR := initrd/bin

# Boot-supplied KmodD module.  It is assembled with GNU as and handed to the
# kernel by WnkaUBTM through the existing BootInfo module list.
KMOD_SOURCES   := modules/kmod_probe.S modules/kmod.ld \
                  tools/build-kmods.sh tools/patch-kmod-checksum.py
KMOD_ARTIFACT  := build/kmod_probe.wkmod
KMOD_BAD       := build/kmod_bad.wkmod
KMOD_STAMP     := build/.kmods.stamp

BUILD_FILE   := .build-number
BUILD_START  ?= 100

OVMF_CODE ?= /usr/share/edk2/x64/OVMF_CODE.4m.fd
OVMF_VARS ?= /usr/share/edk2/x64/OVMF_VARS.4m.fd

QEMU ?= qemu-system-x86_64
# All Linux-side binaries are built with tools/gcc-x86-64-v1 against a private
# baseline glibc, so they only require x86-64 v1.  Use a plain qemu64 CPU to
# verify that no AVX/XSAVE requirement sneaks back in; ordinary runs and the
# ABI regression test share the same model.  +rdrand mirrors the target
# Pentium/G3540-class CPU and is not part of any x86-64-v2/v3 requirement.
# SMP boot regression: four logical CPUs by default.  Override with
# `make run SMP=1` to exercise the legacy single-core handoff path.
SMP ?= 4
# Media/installed-system boot.cfg SMP setting.  The installer media ships with
# SMP disabled: parking APs through the firmware's MP Services protocol hangs
# on some real machines (the bootloader never returns from StartupAllAPs and
# the screen freezes right after the magenta bar).  The SMP regression test
# rebuilds the image with MEDIA_SMP=true to exercise that path under QEMU.
MEDIA_SMP ?= false
QEMUFLAGS ?= -cpu qemu64,+rdrand -machine q35 -m 1024 -smp $(SMP) \
             -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
             -drive if=pflash,format=raw,file=build/OVMF_VARS.fd \
             -drive if=none,id=bootdisk,format=raw,file=$(IMAGE) \
             -device ide-hd,drive=bootdisk \
             -drive if=none,id=datadisk,format=raw,file=$(DATA_IMAGE) \
             -device ahci,id=ahci0 \
             -device ide-hd,drive=datadisk,bus=ahci0.0 \
             -drive if=none,id=datadisk2,format=raw,file=$(DATA_IMAGE2) \
             -device ide-hd,drive=datadisk2,bus=ahci0.1 \
			 -device ich9-usb-ehci1,id=ehci0 \
    		 -device usb-kbd,bus=ehci0.0

# WnkaLVM guest: a real Linux 6.x endpoint that exposes /dev/wnkalvm.
# `make run-lvm` boots it interactively so the protocol can be poked by hand.
# Point KERNEL_SRC at an already unpacked 6.18.35 tree to skip the ~152 MB
# kernel-source download; otherwise tools/build-lvm-guest.sh fetches it.
LVM_GUEST_WORK ?= $(CURDIR)/build/lvm-guest
LVM_GUEST_ENV  := LVM_GUEST_WORK=$(LVM_GUEST_WORK) KERNEL_SRC=$(KERNEL_SRC)

.PHONY: all kernel bootloader glibc-v1 user-programs linux-progs wblibc busybox as tcc \
        guest-bin kmods image run run-headless lvm-guest run-lvm run-guest test-lvm \
        test-vmx \
        test-lssfwo test-linux-abi \
        test-install test-users test-usb test-ehci test-ehci-hid test-xhci test-xhci-fs test-smp test-highmem print-qemuflags clean

all: image

BOOT_SRC := $(shell find bootloader/src -name '*.rs') \
            bootloader/Cargo.toml bootloader/Cargo.lock

$(BOOT_EFI): $(BOOT_SRC)
	cd bootloader && cargo build --release --target x86_64-unknown-uefi

bootloader: $(BOOT_EFI)

kernel:
	$(MAKE) -C kernel

$(USER_PROGRAMS): $(USER_SOURCES)
	$(MAKE) -C $(USER_DIR)

user-programs: $(USER_PROGRAMS)
	@mkdir -p $(INITRD_DIR)/programs
	cp -f $(USER_PROGRAMS) $(INITRD_DIR)/programs/

# Build the private baseline glibc once; all Linux-side binaries link against
# it through tools/gcc-x86-64-v1.
$(GLIBC_V1_STAMP): tools/build-glibc-v1.sh tools/gcc-x86-64-v1
	@mkdir -p build
	WNKA_GLIBC_V1="$(GLIBC_V1_PREFIX)" sh tools/build-glibc-v1.sh >/dev/null
	@touch $@

glibc-v1: $(GLIBC_V1_STAMP)

# LSSFWO test programs are host-built; make them part of `image` so a
# source change is always compiled instead of reusing an old initrd binary.
$(LINUX_STAMP): $(LINUX_SOURCES) $(GLIBC_V1_STAMP)
	@mkdir -p build
	sh tools/build-linux-progs.sh >/dev/null
	@touch $@

linux-progs: $(LINUX_STAMP)

# WBLibC: static C library for native WKernelU4X programs (int 0x80 only).
$(WBLIBC_STAMP): $(WBLIBC_SOURCES)
	@mkdir -p build
	sh tools/build-wblibc.sh >/dev/null
	@touch $@

wblibc: $(WBLIBC_STAMP)

# Static busybox is built from a vendored tarball, so no network is needed.
$(BUSYBOX_STAMP): $(BUSYBOX_SOURCES) $(GLIBC_V1_STAMP)
	@mkdir -p build
	sh tools/build-busybox.sh >/dev/null
	@touch $@

busybox: $(BUSYBOX_STAMP)

# Static guest GNU as is built from vendored binutils sources, like busybox.
$(AS_STAMP): $(AS_SOURCES) $(GLIBC_V1_STAMP)
	@mkdir -p build
	sh tools/build-as.sh >/dev/null
	@touch $@

as: $(AS_STAMP)

$(TCC_STAMP): $(TCC_SOURCES) $(GLIBC_V1_STAMP)
	@mkdir -p build
	sh tools/build-tcc.sh >/dev/null
	@touch $@

tcc: $(TCC_STAMP)

# The shell resolves bare command names through /bin; keep it a mirror of the
# programs directory so both `run /linux-hello` and `linux-hello` work.
guest-bin: user-programs linux-progs wblibc busybox as tcc
	@mkdir -p $(BIN_DIR)
	@rm -f $(BIN_DIR)/*
	@cp -f $(LINUX_PROGRAM_DIR)/* $(BIN_DIR)/

# KmodD modules are copied to the ESP root because WnkaUBTM opens module
# filenames there via SimpleFileSystem::open_volume().
$(KMOD_STAMP): $(KMOD_SOURCES)
	@mkdir -p build
	sh tools/build-kmods.sh >/dev/null
	@touch $@

kmods: $(KMOD_STAMP)

image: kernel $(BOOT_EFI) user-programs linux-progs wblibc busybox as tcc \
       guest-bin kmods
	@mkdir -p build
	@n=$$(cat $(BUILD_FILE) 2>/dev/null || echo $(BUILD_START)); \
	case "$$n" in ''|*[!0-9]*) n=$(BUILD_START);; esac; \
	echo $$((n + 1)) > $(BUILD_FILE); \
	echo "  BUILD   #$$n"
	rm -f $(IMAGE) $(DATA_IMAGE) $(DATA_IMAGE2) $(WINST_TAR)
	truncate -s 128M $(IMAGE)
	mformat -i $(IMAGE) -F -v WNKA ::
	mmd -i $(IMAGE) ::/EFI ::/EFI/BOOT
	mcopy -i $(IMAGE) $(BOOT_EFI) ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i $(IMAGE) $(KERNEL_ELF) ::/kernel.elf
	gcc -O2 -Wall -Wextra -o build/bootsplash_conv tools/bootsplash_conv.c -lm
	./build/bootsplash_conv bootsplash.png build/bootsplash.bgra
	mkdir -p $(INITRD_DIR)/cfg/sys
	cp -f build/bootsplash.bgra $(INITRD_DIR)/cfg/sys/bootsplash.bgra
	tar --format=ustar --sort=name --mtime='UTC 1970-01-01' \
	    --owner=0 --group=0 --numeric-owner \
	    --transform='s|^docs/||;s|^scripts/||' \
	    -cf $(INITRD_TAR) -C $(INITRD_DIR) $(INITRD_FILES) cfg/sys/bootsp.cfg cfg/sys/bootsplash.bgra
	mcopy -i $(IMAGE) $(INITRD_TAR) ::/initrd.tar
	# winst.tar is the self-contained installation payload.  The kernel
	# mounts it at /install_files, so the installer can stream these files to
	# the target disk without first copying them into the 32 MiB heap.
	rm -rf $(WINST_DIR)
	mkdir -p $(WINST_DIR)/payload
	cp -f $(BOOT_EFI) $(WINST_DIR)/payload/BOOTX64.EFI
	cp -f $(KERNEL_ELF) $(WINST_DIR)/payload/kernel.elf
	cp -f $(INITRD_TAR) $(WINST_DIR)/payload/initrd.tar
	cp -f initrd/etc/system.info $(WINST_DIR)/payload/system.info
	printf 'WKernelU4X installer payload\n' > $(WINST_DIR)/payload/README.txt
	printf 'time=1\nscreen=auto\ndebug=false\ninitrd=initrd.tar\nsmp=$(MEDIA_SMP)\n' \
	    > $(WINST_DIR)/payload/boot.cfg
	printf 'WKernelU4X installation payload\n\npayload/BOOTX64.EFI  UEFI bootloader\npayload/kernel.elf   kernel\npayload/initrd.tar   initial ram-disk\npayload/boot.cfg     installed-system boot configuration\npayload/system.info  release information\n' \
	    > $(WINST_DIR)/MANIFEST.TXT
	tar --format=ustar --sort=name --mtime='UTC 1970-01-01' \
	    --owner=0 --group=0 --numeric-owner \
	    -cf $(WINST_TAR) -C $(WINST_DIR) MANIFEST.TXT payload
	mcopy -i $(IMAGE) $(WINST_TAR) ::/winst.tar
	mcopy -i $(IMAGE) $(KMOD_ARTIFACT) ::/kmod_probe.wkmod
	mcopy -i $(IMAGE) $(KMOD_BAD) ::/kmod_bad.wkmod
	printf 'time=1\nscreen=auto\ndebug=false\ninitrd=initrd.tar\ninitrd2=winst.tar\nmodule=kmod_probe.wkmod\nmodule=kmod_bad.wkmod\nsmp=$(MEDIA_SMP)\n' > build/boot.cfg
	mcopy -i $(IMAGE) build/boot.cfg ::/boot.cfg
	truncate -s 1024M $(DATA_IMAGE)
	mkfs.vfat -F 32 $(DATA_IMAGE) >/dev/null 2>&1 || mformat -i $(DATA_IMAGE) -F -v DATA ::
	truncate -s 1024M $(DATA_IMAGE2)
	mkfs.vfat -F 32 $(DATA_IMAGE2) >/dev/null 2>&1 || mformat -i $(DATA_IMAGE2) -F -v DATA2 ::
	@echo "  IMG     $(IMAGE)"
	@echo "  DATA    $(DATA_IMAGE)"
	@echo "  DATA2   $(DATA_IMAGE2)"

run: image
	cp -f $(OVMF_VARS) build/OVMF_VARS.fd
	$(QEMU) $(QEMUFLAGS) -serial mon:stdio

run-headless: image
	cp -f $(OVMF_VARS) build/OVMF_VARS.fd
	$(QEMU) $(QEMUFLAGS) -display none -serial stdio -no-reboot

# Build the Tiny Core 17.1 / Linux 6.18.35 guest with the WnkaLVM module.
lvm-guest:
	$(LVM_GUEST_ENV) sh tools/build-lvm-guest.sh

# Interactive LVM guest: the smoke test runs at boot, then drops into a shell
# where /dev/wnkalvm and /lvm/wnkalvm_guest_test can be inspected by hand.
# Ctrl+A, X quits QEMU (the serial and monitor share stdio).
run-lvm: lvm-guest
	$(QEMU) -machine q35 -cpu qemu64,+rdrand -smp 2 -m 1024 \
	    -kernel $(LVM_GUEST_WORK)/boot/vmlinuz64 \
	    -initrd $(LVM_GUEST_WORK)/overlay.cpio.gz \
	    -append "console=ttyS0,115200 panic=-1" \
		 -serial mon:stdio -no-reboot

# Backward-friendly alias: `make run-guest` boots the same LVM guest.
run-guest: run-lvm

# Automated version of run-lvm: boots the same image and checks the log.
test-lvm:
	$(LVM_GUEST_ENV) sh tools/test-lvm-guest.sh

print-qemuflags:
	@printf '%s\n' '$(QEMUFLAGS)'

# Installer integration: layout, payload, installed boot, persistence.
test-install:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-install.sh

# Accounts: creation, SHA-2 hashing, persistent store, login and VFS policy.
test-users:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-users.sh

# EHCI stage 1: probe, MMIO, legacy handoff, reset and root ports.
test-ehci:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-ehci.sh

# EHCI stage 3: interrupt transfers, periodic schedule and HID boot reports.
test-ehci-hid:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-ehci-hid.sh

# USB: UHCI probe, enumeration and HID boot protocol on a scratch media copy.
test-usb:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-usb.sh

# xHCI: bring-up, slot addressing, control transfers, enumeration and HID.
test-xhci:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-xhci.sh

# xHCI with a full-speed (USB 1.1) keyboard: exercises the FS/LS slot and EP0
# paths that real USB 2.0 keyboards use.
test-xhci-fs:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-xhci-fs.sh

# VT-x: WKernel enables VMX and launches a minimal guest under nested QEMU.
test-vmx:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-vmx.sh

# LSSFWO = Linux Sub-System For WnkaOS.
test-lssfwo:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-lssfwo.sh

# Backward-compatible alias for the old target name.
test-linux-abi: test-lssfwo

# Dedicated SMP boot regression: -smp 4 (WnkaBTIN v4 handoff) and -smp 1
# (legacy single-core path).
test-smp:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-smp.sh

# Boot the media with 4 GiB of RAM.  The physical allocator then returns pages
# above 1 GiB, which used to crash when page tables were accessed through
# KERNEL_VMA + phys instead of the identity map.
test-highmem:
	QEMU=$(QEMU) QEMUFLAGS='$(QEMUFLAGS)' OVMF_CODE=$(OVMF_CODE) OVMF_VARS=$(OVMF_VARS) \
	    sh tools/test-highmem.sh

clean:
	$(MAKE) -C kernel clean
	rm -rf build $(BIN_DIR)
	rm -f $(LINUX_PROGRAM_DIR)/*
	rm -rf linux-progs/x11/build
	rm -rf initrd/wblibc
	rm -f initrd/tcc/libtcc1.a initrd/tcc/libc.a initrd/tcc/*.o
