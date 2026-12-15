#!/usr/bin/env python3
# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
"""Drive the QEMU serial console for tools/test-users.sh.

The installer and the installed system are interactive: the test must wait for
the real login/password/shell prompts instead of sleeping for a fixed number of
seconds. This helper spawns QEMU, reads its serial output incrementally and
sends each line only after the expected prompt appears.

Usage: test-users.py <media> <target> <vars> <code> <install-log> <boot-log>
"""

import os
import select
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Session:
    def __init__(self, command, log_path):
        self.log = open(log_path, "wb")
        self.proc = subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            bufsize=0,
        )
        self.buffer = b""

    def send(self, text):
        self.proc.stdin.write(text.encode())
        self.proc.stdin.flush()

    def expect(self, needle, timeout):
        """Read until `needle` appears, consuming everything through it."""
        if isinstance(needle, str):
            needle = needle.encode()
        deadline = time.time() + timeout
        while True:
            index = self.buffer.find(needle)
            if index >= 0:
                self.buffer = self.buffer[index + len(needle):]
                return True
            remaining = deadline - time.time()
            if remaining <= 0:
                return False
            ready, _, _ = select.select([self.proc.stdout], [], [], min(remaining, 0.5))
            if not ready:
                continue
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            if not chunk:
                return False
            self.log.write(chunk)
            self.log.flush()
            self.buffer += chunk
            # A missing prompt must not make the buffer grow without bound.
            if len(self.buffer) > 262144:
                self.buffer = self.buffer[-131072:]

    def run(self, line, prompt, timeout=20):
        self.send(line + "\r")
        if not self.expect(prompt, timeout):
            raise SystemExit("timed out waiting for prompt after: %s" % line)

    def close(self):
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.log.close()


def qemu_flags():
    flags = os.environ.get("QEMUFLAGS", "").strip()
    if not flags:
        flags = subprocess.check_output(
            ["make", "-s", "-C", ROOT, "print-qemuflags"], text=True
        ).strip()
    # Drop the boot/data drives; this test creates its own media and target.
    return flags.split(" -drive ")[0]


def main():
    if len(sys.argv) != 7:
        raise SystemExit(__doc__.strip())
    media, target, vars_copy, code, install_log, boot_log = sys.argv[1:]

    qemu = os.environ.get("QEMU", "qemu-system-x86_64")
    base = qemu_flags().split()
    pflash = [
        "-drive", "if=pflash,format=raw,readonly=on,file=%s" % code,
        "-drive", "if=pflash,format=raw,file=%s" % vars_copy,
    ]

    install_command = [
        qemu, *base, *pflash,
        "-drive", "if=none,id=media,format=raw,file=%s" % media,
        "-device", "ide-hd,drive=media",
        "-drive", "if=none,id=t1,format=raw,file=%s" % target,
        "-device", "ahci,id=ahci0",
        "-device", "ide-hd,drive=t1,bus=ahci0.0",
        "-display", "none", "-serial", "stdio", "-no-reboot",
    ]
    boot_command = [
        qemu, *base, *pflash,
        "-drive", "if=none,id=t1,format=raw,file=%s" % target,
        "-device", "ide-hd,drive=t1",
        "-display", "none", "-serial", "stdio", "-no-reboot",
    ]

    # ------------------------------------------------------------ install
    session = Session(install_command, install_log)
    try:
        if not session.expect("wnka:", 90):
            raise SystemExit("install: shell prompt did not appear")
        session.send(
            "install sda -y -u root:alice:rootpass123 "
            "-u lite-user:bob:bobpass123 -a alice\r"
        )
        if not session.expect("Installation complete", 300):
            raise SystemExit("install: did not complete")
        if not session.expect("wnka:", 30):
            raise SystemExit("install: shell did not return")
        session.send("reboot\r")
        time.sleep(3)
    finally:
        session.close()

    # ----------------------------------------------------- installed boot
    session = Session(boot_command, boot_log)
    try:
        # The installer writes an active-user config for alice, so the login
        # prompt asks for the password only.
        if not session.expect("password:", 120):
            raise SystemExit("boot: login prompt did not appear")
        session.send("rootpass123\r")
        if not session.expect("#alice> ", 30):
            raise SystemExit("boot: alice did not log in")

        session.run("whoami", "#alice> ")
        session.run("cat /sys/users/config/users/configu.cfg", "#alice> ")
        session.run("useradd wss guard short12", "#alice> ")

        session.send("login bob bobpass123\r")
        if not session.expect("~bob> ", 20):
            raise SystemExit("boot: bob did not log in")
        session.run("whoami", "~bob> ")
        session.run("write /sys/users/hacked.txt nope", "~bob> ")

        session.send("login alice wrongpass\r")
        if not session.expect("Login incorrect", 15):
            raise SystemExit("boot: wrong password was not rejected")
        if not session.expect("~bob> ", 15):
            raise SystemExit("boot: shell did not return after bad login")

        session.send("login alice rootpass123\r")
        if not session.expect("#alice> ", 20):
            raise SystemExit("boot: alice could not log back in")
        session.run("whoami", "#alice> ")
        session.send("reboot\r")
        time.sleep(2)
    finally:
        session.close()


if __name__ == "__main__":
    main()
