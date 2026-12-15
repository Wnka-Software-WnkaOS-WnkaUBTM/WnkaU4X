#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build boot-supplied KmodD modules from GNU as sources.  No C compiler and no
# host headers are involved: the module ABI is just the flat WKMOD image.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out="$root/build/kmod_probe.wkmod"
bad="$root/build/kmod_bad.wkmod"
obj="$root/build/modules/kmod_probe.o"
elf="$root/build/modules/kmod_probe.elf"

mkdir -p "$root/build/modules"

as --64 -o "$obj" "$root/modules/kmod_probe.S"
ld -nostdlib -static -T "$root/modules/kmod.ld" -o "$elf" "$obj"
objcopy -O binary "$elf" "$out"
python3 "$root/tools/patch-kmod-checksum.py" "$out"

size=$(wc -c < "$out")
if [ "$size" -ne 8192 ]; then
    printf 'unexpected WKMOD image size: %s bytes\n' "$size" >&2
    exit 1
fi

# A second boot module with a deliberately broken payload checksum.  KmodD
# must reject it instead of mapping or executing it; this is the negative half
# of the module regression test.
cp "$out" "$bad"
python3 -c 'import sys
p = sys.argv[1]
with open(p, "r+b") as f:
    f.seek(0x190)
    b = f.read(1)
    f.seek(0x190)
    f.write(bytes([b[0] ^ 1]))' "$bad"

printf 'built %s (%s bytes)\n' "$out" "$size"
printf 'built %s (corrupt checksum fixture)\n' "$bad"
