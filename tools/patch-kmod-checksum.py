#!/usr/bin/env python3
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
"""Fill in the FNV-1a checksum of a flat WKMOD image.

KmodD treats the checksum as an integrity check for corrupt or truncated boot
modules, not as a signature.  Bytes 8..15 hold the checksum and are read as
zero while hashing, so patching an already-built image is idempotent.
"""
import struct
import sys

MAGIC = b"WKMOD\0\0\0"
OFFSET = 8
SIZE = 8
FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211
MASK = (1 << 64) - 1


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} <image>", file=sys.stderr)
        return 2

    path = sys.argv[1]
    with open(path, "r+b") as stream:
        image = stream.read()
        if len(image) < 88 or len(image) % 4096 != 0 or len(image) > 65536:
            print(f"{path}: invalid WKMOD size {len(image)}", file=sys.stderr)
            return 1
        if image[:8] != MAGIC:
            print(f"{path}: bad WKMOD magic", file=sys.stderr)
            return 1
        total_size = struct.unpack_from("<I", image, 24)[0]
        if total_size != len(image):
            print(f"{path}: header size {total_size} != file size {len(image)}",
                  file=sys.stderr)
            return 1

        digest = FNV_OFFSET
        for index, byte in enumerate(image):
            if OFFSET <= index < OFFSET + SIZE:
                byte = 0
            digest = ((digest ^ byte) * FNV_PRIME) & MASK

        stream.seek(OFFSET)
        stream.write(struct.pack("<Q", digest))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
