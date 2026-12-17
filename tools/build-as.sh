#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build a static GNU as for LSSFWO (Linux Sub-System For WnkaOS).  The binutils
# source tarball is vendored under third_party/ so the build needs no network.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cc="$root/tools/gcc-x86-64-v1"
version=2.47
tarball="$root/third_party/binutils-$version.tar.xz"
expected=154ab23b60070e8f27013c22977f1129425d67d1e8acd6e13010e617811e4cff

actual=$(sha256sum "$tarball" | cut -d' ' -f1)
if [ "$actual" != "$expected" ]; then
    printf 'bad binutils tarball checksum: %s\n' "$actual" >&2
    exit 1
fi

work="$root/build/binutils-$version"
build="$root/build/binutils-$version-build"
rm -rf "$work" "$build"
mkdir -p "$work" "$build"
tar -xf "$tarball" -C "$work" --strip-components=1

cd "$build"
# Libtool strips a literal -static from LDFLAGS/CFLAGS/CC.  A compiler wrapper
# survives libtool and puts -static back into the final driver invocation; the
# guest has no dynamic linker, so an interpreter PT_LOAD would be fatal.
cat >gcc-static <<EOF
#!/bin/sh
exec "$cc" -static -no-pie "\$@"
EOF
chmod +x gcc-static

"$work/configure" \
    --prefix="$build/prefix" \
    --target=x86_64-linux-gnu \
    --disable-nls \
    --disable-werror \
    --disable-shared \
    --enable-static \
    --disable-gdb \
    --disable-gdbserver \
    --disable-libdecnumber \
    --disable-readline \
    --disable-sim \
    --disable-gprofng \
    --without-zlib \
    --without-zstd \
    --without-isl \
    --enable-targets=x86_64-linux-gnu \
    CC="$build/gcc-static" CFLAGS='-O2 -fno-pie' LDFLAGS='-no-pie' \
    >configure.log 2>&1
make -j"$(nproc)" all-gas >make.log 2>&1

cp -f gas/as-new "$root/initrd/programs/as"
strip "$root/initrd/programs/as"
if readelf -l "$root/initrd/programs/as" | grep -q INTERP; then
    printf 'guest as must be statically linked\n' >&2
    exit 1
fi
file "$root/initrd/programs/as"
