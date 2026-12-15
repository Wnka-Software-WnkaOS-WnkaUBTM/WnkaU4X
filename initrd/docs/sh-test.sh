# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# BusyBox ash regression: NOFORK applets must run without fork/execve.
echo SH-NOFORK-OK
pwd
uname -a
mkdir /mnt/sh-nofork-dir
touch /mnt/sh-nofork-dir/file
echo SH-NOFORK-WRITE-OK
