#!/usr/bin/env python3
import os, sys, zipfile

# Usage: build-initrd-zip.py <root> <out.zip> <file...>
# Files are paths relative to root. docs/ and scripts/ are flattened.
root = sys.argv[1]
out = sys.argv[2]
files = sys.argv[3:]

def arcname(p):
    if p.startswith('docs/'):
        return p[5:]
    if p.startswith('scripts/'):
        return p[8:]
    return p

# Keep stable ordering for reproducibility.
files = sorted(files)
with zipfile.ZipFile(out, 'w', compression=zipfile.ZIP_STORED, allowZip64=False) as z:
    for p in files:
        ap = arcname(p)
        if not ap:
            continue
        src = os.path.join(root, p)
        if os.path.isdir(src):
            info = zipfile.ZipInfo(ap.rstrip('/') + '/')
            info.date_time = (1980, 1, 1, 0, 0, 0)
            info.create_system = 3
            info.external_attr = (0o40755 << 16)
            z.writestr(info, b'')
            continue
        info = zipfile.ZipInfo(ap)
        info.date_time = (1980, 1, 1, 0, 0, 0)
        info.create_system = 3
        info.external_attr = (0o100644 << 16)
        with open(src, 'rb') as f:
            z.writestr(info, f.read())
print('  ZIP     %s (stored, %d entries)' % (out, len(files)))
