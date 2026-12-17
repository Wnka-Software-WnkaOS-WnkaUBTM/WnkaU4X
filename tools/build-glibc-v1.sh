#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build a private glibc with the baseline x86-64 (v1) ISA.  The distribution
# glibc on modern x86-64-v3 hosts links VEX code and an ELF note that demands
# AVX, so static LSSFWO programs fault with #UD on a plain QEMU CPU.  Building
# glibc with -march=x86-64 gives the final ELF a baseline-only requirement.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
version=2.44
sha256=37f600f2bef3c5e8300147059568b2a2e40a7ad6ccc65ce942556d49429cc667
prefix=${WNKA_GLIBC_V1:-$root/build/glibc-v1}
sources="$root/build/glibc-$version-src"
work="$root/build/glibc-$version-build"
tarball="$sources/glibc-$version.tar.xz"

mkdir -p "$sources" "$work" "$prefix"

if [ ! -f "$tarball" ]; then
    curl -fL --retry 3 --output "$tarball" \
        "https://ftp.gnu.org/gnu/glibc/glibc-$version.tar.xz"
fi
actual=$(sha256sum "$tarball" | cut -d' ' -f1)
if [ "$actual" != "$sha256" ]; then
    printf 'bad glibc tarball checksum: %s\n' "$actual" >&2
    exit 1
fi

if [ ! -d "$sources/glibc-$version" ]; then
    tar -xf "$tarball" -C "$sources"
fi

cd "$work"
if [ ! -f Makefile ]; then
    "$sources/glibc-$version/configure" \
        --prefix="$prefix" \
        --disable-werror \
        CFLAGS='-O2 -g0 -march=x86-64 -mtune=generic -mno-bmi -mno-bmi2 -mno-lzcnt -mno-abm' \
        CXXFLAGS='-O2 -g0 -march=x86-64 -mtune=generic -mno-bmi -mno-bmi2 -mno-lzcnt -mno-abm'
fi
make -j"$(nproc)"
make install

# The host libgcc/libgcc_eh (GCC 16 on this machine) is built for x86-64-v3
# and contains unconditional POPCNT/BMI/VEX code, which faults with #UD on the
# baseline qemu64 CPU even though the ELF "needed" note is baseline.  Install a
# known-good baseline libgcc build alongside our glibc prefix so the wrapper can
# prefer it via -B"$prefix/lib/gcc-v1".
libgcc_deb_version=13.5.0-5
libgcc_deb_sha256=e17ae5532ec669bbc65a65a813c68d92616e59a65452ad33f3f538fa4c80686c
libgcc_deb="$sources/libgcc-${libgcc_deb_version}-dev_amd64.deb"
libgcc_dir="$prefix/lib/gcc-v1"
mkdir -p "$libgcc_dir"
if [ ! -f "$libgcc_dir/libgcc.a" ] || [ ! -f "$libgcc_dir/libgcc_eh.a" ]; then
    if [ ! -f "$libgcc_deb" ]; then
        curl -fL --retry 3 --output "$libgcc_deb" \
            "https://deb.debian.org/debian/pool/main/g/gcc-13/libgcc-13-dev_${libgcc_deb_version}_amd64.deb"
    fi
    actual=$(sha256sum "$libgcc_deb" | cut -d' ' -f1)
    if [ "$actual" != "$libgcc_deb_sha256" ]; then
        printf 'bad libgcc deb checksum: %s\n' "$actual" >&2
        exit 1
    fi
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    (cd "$tmp" && ar x "$libgcc_deb" && tar xf data.tar.*)
    cp -f "$tmp"/usr/lib/gcc/x86_64-linux-gnu/13/libgcc.a "$libgcc_dir/libgcc.a"
    cp -f "$tmp"/usr/lib/gcc/x86_64-linux-gnu/13/libgcc_eh.a "$libgcc_dir/libgcc_eh.a"
    rm -rf "$tmp"
    trap - EXIT
fi

printf 'glibc %s + baseline libgcc installed in %s\n' "$version" "$prefix"
