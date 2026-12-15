#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build WBLibC: the C library for the native WKernelU4X int 0x80 ABI.
#
# This script is intentionally independent of tools/build-linux-progs.sh.
# It never uses Linux syscall numbers, glibc headers, a dynamic linker or
# shared libraries.  Output:
#   build/wblibc/libwblibc.a   static library
#   build/wblibc/crt0.o        _start -> main -> SYS_EXIT
#   initrd/wblibc/             headers + archive exposed to the guest VFS
#   initrd/programs/wbhello    native ELF smoke test
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

build="$root/build/wblibc"
src="$root/wblibc/src"
inc="$root/wblibc/include"

mkdir -p "$build/obj" "$root/initrd/programs" "$root/initrd/wblibc/include"

# Same freestanding flags as the in-tree native programs: no PIC, no SSE, no
# red zone, no host startup code, large model for the fixed 0x4000000000 link.
CFLAGS="-std=c11 -O2 -g -ffreestanding -fno-builtin -fno-stack-protector \
        -fno-pic -fno-pie -fno-plt -fno-common -fno-asynchronous-unwind-tables \
        -m64 -mcmodel=large -mno-red-zone -mno-sse -mno-sse2 -mno-mmx \
        -mno-80387 -mno-avx -mno-avx2 -Wall -Wextra -Werror -I$inc"

for name in syscalls string format; do
    gcc $CFLAGS -c "$src/$name.c" -o "$build/obj/$name.o"
done

gcc $CFLAGS -c "$src/start.S" -o "$build/crt0.o"

# Replace the archive contents instead of appending: a stale member with an
# old ABI would otherwise survive incremental builds.
rm -f "$build/libwblibc.a"
ar rcs "$build/libwblibc.a" "$build/obj/syscalls.o" \
                           "$build/obj/string.o" \
                           "$build/obj/format.o"

# Publish the library and headers in the initrd as plain files.  This is a
# static archive for native programs, not a linkable substitute for glibc.
cp -f "$build/libwblibc.a" "$build/crt0.o" "$root/wblibc/linker.ld" \
      "$root/initrd/wblibc/"
cp -f "$inc/wblibc.h" "$root/initrd/wblibc/include/"

# Demo program: uses WBLibC's crt0, formatter and syscall wrappers only.
LDFLAGS="-nostdlib -static -no-pie -Wl,--build-id=none \
         -Wl,-z,max-page-size=4096 -Wl,-z,noexecstack \
         -Wl,-T,$root/wblibc/linker.ld"

gcc $CFLAGS -c "$root/wblibc/examples/wbhello.c" -o "$build/obj/wbhello.o"
gcc $LDFLAGS -o "$root/initrd/programs/wbhello" \
    "$build/crt0.o" "$build/obj/wbhello.o" "$build/libwblibc.a"

file "$root/initrd/programs/wbhello"
