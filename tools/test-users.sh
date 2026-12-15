#!/bin/sh
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Integration test for WnkaOS user accounts.
#
# Boots the installation media in headless QEMU, installs to a 1 GiB disk,
# creates accounts during install (-u/-a), reboots into the installed system and
# checks:
#   - active-user config is written and asks only for alice's password
#   - root logs in, whoami reports root, prompt is #alice>
#   - bob can log in via `login bob bobpass123`, prompt becomes ~bob>
#   - lite-user cannot write into /sys/users
#   - wrong password is rejected
#   - short wss password is rejected
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
vars=${OVMF_VARS:-/usr/share/edk2/x64/OVMF_VARS.4m.fd}
code=${OVMF_CODE:-/usr/share/edk2/x64/OVMF_CODE.4m.fd}

work=$root/build/test-users
rm -rf "$work"
mkdir -p "$work"

media=$work/media.img
target=$work/target.img
vars_copy=$work/OVMF_VARS.fd
install_log=$work/install.log
boot_log=$work/boot.log

make -C "$root" image >/dev/null
cp -f "$root/build/esp.img" "$media"
truncate -s 1024M "$target"
cp -f "$vars" "$vars_copy"

fail=0
check_file() {
    if grep -a -q -e "$2" "$1"; then
        printf 'PASS  %s\n' "$3"
    else
        printf 'FAIL  %s\n' "$3"
        fail=1
    fi
}
check_absent() {
    if grep -a -q -e "$2" "$1"; then
        printf 'FAIL  %s\n' "$3"
        fail=1
    else
        printf 'PASS  %s\n' "$3"
    fi
}

# --------------------------------------------------- install with accounts
# The installer and installed system are driven by tools/test-users.py, which
# waits for the real shell/login prompts instead of using fixed sleeps.
python3 "$root/tools/test-users.py" \
    "$media" "$target" "$vars_copy" "$code" "$install_log" "$boot_log"

check_file "$install_log" 'Installation complete' 'install completes'
check_file "$install_log" "account 'alice' (root) created" 'root account created on p2'
check_file "$install_log" "account 'bob' (lite-user) created" 'lite-user account created on p2'
check_file "$install_log" 'active user config: user=alice group=root' 'active user config written'
check_file "$install_log" 'Copying programs to data partition' 'installer copies programs to p2'
check_absent "$install_log" 'KERNEL PANIC' 'no kernel panic during installation'

# ------------------------------------------------- boot the installed system
# test-users.py handles the second QEMU run as well, waiting for the login
# password prompt and each shell prompt before sending the next command.
check_file "$boot_log" 'root switched to installed DATA partition' 'installed boot auto-switches root to p2'
check_file "$boot_log" 'WnkaOS login' 'installed system shows the login prompt'
check_file "$boot_log" 'password:' 'login asks for password'
check_file "$boot_log" 'Welcome, alice (root)' 'root account logs in'
check_file "$boot_log" 'alice (root)' 'whoami reports root level'
check_file "$boot_log" '#alice>' 'prompt shows configured root user'
check_file "$boot_log" 'USER=alice' 'active user config file is present'
check_file "$boot_log" 'GROUP=root' 'active user config contains group'
check_file "$boot_log" 'wss password must be exactly 12 characters' 'short wss password rejected'
check_file "$boot_log" 'Welcome, bob (lite-user)' 'lite-user account logs in'
check_file "$boot_log" 'bob (lite-user)' 'whoami reports lite-user level'
check_file "$boot_log" '~bob>' 'prompt shows lite-user name'
check_file "$boot_log" "Cannot write to '/sys/users/hacked.txt'." 'lite-user cannot write the account store'
check_file "$boot_log" 'Login incorrect' 'wrong password is rejected'
check_absent "$boot_log" 'KERNEL PANIC' 'no kernel panic on installed boot'

if [ "$fail" -ne 0 ]; then
    printf '\n--- install/account log (tail) ---\n'
    tail -n 120 "$install_log" || true
    printf '\n--- installed boot log (tail) ---\n'
    tail -n 140 "$boot_log" || true
    printf '\nLogs and images kept in %s\n' "$work"
    exit 1
fi
printf '\nUSERS PASS\n'
