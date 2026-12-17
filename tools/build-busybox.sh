#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Build a small static busybox for LSSFWO compatibility tests.  The source
# tarball is vendored under third_party/ so the build does not need network.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cc="$root/tools/gcc-x86-64-v1"
version=1.36.1
tarball="$root/third_party/busybox-$version.tar.bz2"
expected=b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314

actual=$(sha256sum "$tarball" | cut -d' ' -f1)
if [ "$actual" != "$expected" ]; then
    printf 'bad busybox tarball checksum: %s\n' "$actual" >&2
    exit 1
fi

work="$root/build/busybox-$version"
rm -rf "$work"
mkdir -p "$work"
tar -xf "$tarball" -C "$work" --strip-components=1

cd "$work"
make allnoconfig >/dev/null 2>&1
python3 - <<'PY'
import re
from pathlib import Path

path = Path('.config')
text = path.read_text()
enable = {
    'CONFIG_STATIC': 'y',
    'CONFIG_BASENAME': 'y',
    'CONFIG_CAT': 'y',
    'CONFIG_CHMOD': 'y',
    'CONFIG_CP': 'y',
    'CONFIG_DATE': 'y',
    'CONFIG_DIRNAME': 'y',
    'CONFIG_ECHO': 'y',
    'CONFIG_FALSE': 'y',
    'CONFIG_FIND': 'y',
    'CONFIG_GREP': 'y',
    'CONFIG_HEAD': 'y',
    'CONFIG_LS': 'y',
    'CONFIG_MKDIR': 'y',
    'CONFIG_MV': 'y',
    'CONFIG_RM': 'y',
    'CONFIG_RMDIR': 'y',
    'CONFIG_TAIL': 'y',
    'CONFIG_TEST': 'y',
    'CONFIG_TOUCH': 'y',
    'CONFIG_TRUE': 'y',
    'CONFIG_UNAME': 'y',
    # ash keeps NOFORK applets in-process; external commands use the real
    # clone/execve/wait4 path in the LSSFWO dispatcher.
    'CONFIG_FEATURE_SH_STANDALONE': 'y',
    'CONFIG_FEATURE_SH_NOFORK': 'y',
    'CONFIG_VI': 'y',
    'CONFIG_WC': 'y',
    'CONFIG_WHICH': 'y',
    # vi: colon commands and undo are required for :w/:q and u; signals,
    # window resizing and terminal queries stay off (no SIGWINCH/TIOCGWINSZ).
    'CONFIG_FEATURE_VI_MAX_LEN': '1024',
    'CONFIG_FEATURE_VI_8BIT': 'n',
    'CONFIG_FEATURE_VI_COLON': 'y',
    'CONFIG_FEATURE_VI_COLON_EXPAND': 'y',
    'CONFIG_FEATURE_VI_YANKMARK': 'y',
    'CONFIG_FEATURE_VI_SEARCH': 'y',
    'CONFIG_FEATURE_VI_REGEX_SEARCH': 'n',
    'CONFIG_FEATURE_VI_USE_SIGNALS': 'n',
    'CONFIG_FEATURE_VI_DOT_CMD': 'y',
    'CONFIG_FEATURE_VI_READONLY': 'y',
    'CONFIG_FEATURE_VI_SETOPTS': 'y',
    'CONFIG_FEATURE_VI_SET': 'y',
    'CONFIG_FEATURE_VI_WIN_RESIZE': 'n',
    'CONFIG_FEATURE_VI_ASK_TERMINAL': 'n',
    'CONFIG_FEATURE_VI_UNDO': 'y',
    'CONFIG_FEATURE_VI_UNDO_QUEUE': 'y',
    'CONFIG_FEATURE_VI_UNDO_QUEUE_MAX': '256',
    'CONFIG_FEATURE_VI_VERBOSE_STATUS': 'y',
    'CONFIG_FEATURE_FIND_NAME': 'y',
    'CONFIG_FEATURE_FIND_TYPE': 'y',
    'CONFIG_FEATURE_LS_FILETYPES': 'y',
    'CONFIG_FEATURE_LS_RECURSIVE': 'y',
    'CONFIG_FEATURE_LS_SORTFILES': 'y',
    'CONFIG_FEATURE_LS_TIMESTAMPS': 'y',
    'CONFIG_FEATURE_LS_USERNAME': 'y',
    'CONFIG_FEATURE_LS_WIDTH': 'y',
}
for key, value in enable.items():
    disabled = f'# {key} is not set'
    if disabled in text:
        text = text.replace(disabled, f'{key}={value}')
    elif re.search(rf'^{re.escape(key)}=.*$', text, re.M):
        text = re.sub(rf'^{re.escape(key)}=.*$', f'{key}={value}', text, flags=re.M)
    else:
        text += f'{key}={value}\n'
path.write_text(text)
PY
make oldconfig >/dev/null 2>&1
# The target binary must stay at baseline x86-64 (v1); host-side kconfig
# helpers may use the host compiler and are not shipped to the guest.
make CC="$cc" CFLAGS='-O2 -march=x86-64 -mtune=generic' \
     -j"$(nproc)" >/dev/null 2>&1

cp -f busybox "$root/initrd/programs/busybox"
file "$root/initrd/programs/busybox"
