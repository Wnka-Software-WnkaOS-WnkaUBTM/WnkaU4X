#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build a static TinyCC for LSSFWO (Linux Sub-System For WnkaOS).  The source
# snapshot is vendored under third_party/ so the build needs no network.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cc="$root/tools/gcc-x86-64-v1"
version=0.9.28rc
tarball="$root/third_party/tcc-$version.tar.xz"
expected=80261a915a8a12c1841b63701d4d77243249f0c75ca20c274428bafe3a26e998

actual=$(sha256sum "$tarball" | cut -d' ' -f1)
if [ "$actual" != "$expected" ]; then
    printf 'bad TinyCC tarball checksum: %s\n' "$actual" >&2
    exit 1
fi

work="$root/build/tcc-$version"
stage="$root/build/tcc-$version-stage"
rm -rf "$work" "$stage"
mkdir -p "$work" "$stage"
tar -xf "$tarball" -C "$work" --strip-components=1

# TinyCC's lib/ Makefile uses source-relative paths for bcheck_run.o, so this
# must be an in-tree build; DESTDIR keeps the install out of the source tree.
cd "$work"
# The runtime (libtcc1.a, runmain.o and the small support objects) is installed
# under /tcc in the guest.  {B} follows -B / CONFIG_TCCDIR, so the guest finds
# /tcc/include and /tcc first.  The host system paths are kept as fallbacks
# because configure builds libtcc1.a with the freshly built tcc.
CC="$cc" ./configure \
    --prefix=/ \
    --tccdir=/tcc \
    --sysincludepaths='{B}/include:/usr/include:/usr/include/x86_64-linux-gnu' \
    --libpaths='{B}:/usr/lib64:/usr/lib' \
    --crtprefix='{B}' \
    --extra-cflags='-O2 -static -fno-pie -march=x86-64 -mtune=generic' \
    --extra-ldflags='-static -no-pie' \
    >configure.log 2>&1
make -j4 >make.log 2>&1
make DESTDIR="$stage" install >install.log 2>&1

# The guest has no dynamic linker: tcc itself and every binary it emits in the
# smoke test must be ET_EXEC with no PT_INTERP.
cp -f "$stage/bin/tcc" "$root/initrd/programs/tcc"
strip "$root/initrd/programs/tcc"
if readelf -l "$root/initrd/programs/tcc" | grep -q INTERP; then
    printf 'guest tcc must be statically linked\n' >&2
    exit 1
fi

# libtcc1.a and the run/backtrace helpers live in the guest VFS at /tcc.
mkdir -p "$root/initrd/tcc"
cp -f "$stage/tcc"/libtcc1.a "$root/initrd/tcc/"
cp -f "$stage/tcc"/*.o "$root/initrd/tcc/"

# A separate minimal static libc for guest programs.  It is built with the
# host compiler but only uses the vendored guest headers and raw syscalls, so
# it stays a freestanding ELF object archive.  crt1.o supplies _start/exit;
# crti.o and crtn.o are the empty constructor-array halves TCC expects.
libc_src="$root/initrd/tcc-libc"
libc_build="$stage/libc-build"
mkdir -p "$libc_build"
guest_cflags='-std=c11 -O2 -ffreestanding -fno-builtin -fno-pie -fno-plt -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-ident'
# shellcheck disable=SC2086
"$cc" $guest_cflags -I"$root/initrd/tcc/include" -I"$libc_src" \
    -c "$libc_src/libc.c" -o "$libc_build/libc.o"
for object in crt1 crti crtn; do
    "$cc" -c "$libc_src/$object.S" -o "$libc_build/$object.o"
done
ar rcs "$stage/tcc/libc.a" "$libc_build/libc.o"
cp -f "$libc_build"/crt1.o "$libc_build"/crti.o "$libc_build"/crtn.o \
    "$stage/tcc/"
cp -f "$stage/tcc"/crt1.o "$stage/tcc"/crti.o "$stage/tcc"/crtn.o \
    "$root/initrd/tcc/"
cp -f "$stage/tcc/libc.a" "$root/initrd/tcc/"

# Host-side smoke tests use -B so the guest paths embedded at configure time
# do not have to exist on the build machine.
smoke="$stage/tcc-smoke"
"$root/initrd/programs/tcc" -B"$stage/tcc" -nostdlib -static \
    -Wl,-e,_start -o "$smoke" "$root/initrd/docs/tcc-input.c"
file "$smoke" | grep -q 'statically linked'
if readelf -l "$smoke" | grep -q INTERP; then
    printf 'tcc smoke binary must be statically linked\n' >&2
    exit 1
fi
"$root/initrd/programs/tcc" -B"$stage/tcc" -nostdlib -run \
    "$root/initrd/docs/tcc-input.c" | grep -q 'TCC-RUN-OK'

# The guest libc smoke uses ordinary stdio/stdlib/string calls: this checks
# crt1.o, libc.a and libtcc1.a together in a static ELF with no PT_INTERP.
libc_smoke="$stage/tcc-libc-smoke"
"$root/initrd/programs/tcc" -B"$stage/tcc" -static \
    -o "$libc_smoke" "$root/initrd/docs/tcc-libc-test.c"
file "$libc_smoke" | grep -q 'statically linked'
if readelf -l "$libc_smoke" | grep -q INTERP; then
    printf 'guest libc smoke binary must be statically linked\n' >&2
    exit 1
fi
"$libc_smoke" | grep -q 'TCC-LIBC-OK'

file "$root/initrd/programs/tcc"
