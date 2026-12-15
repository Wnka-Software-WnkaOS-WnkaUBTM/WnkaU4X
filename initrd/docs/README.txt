Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
WKernelU4X initrd

Try these shell commands:
  ls                 list files from this archive
  cat hello.txt      print a file
  cat README.txt     print this file
  linux-hello        run a static glibc program from PATH (/bin)
  run /systest       exercise the VFS syscall interface
  as -o /mnt/as-test.o /as-input.s  assemble with GNU as from PATH
  tcc-test / tcc-libc-test  run TinyCC demos (raw syscalls / libc.a)

The archive is built by the top-level Makefile and stored in the
ESP image as /initrd.tar.  boot.cfg selects it with:

  initrd=initrd.tar

A second archive, installer.tar, is built from the installer/ directory
and listed in boot.cfg as:

  initrd2=installer.tar

The kernel exposes it at /installer.  Run the automated installation with:

  install

Shell configuration lives at /cfg/sys/shell/shell.conf and contains:

  disable_shell=0

Set it to 1 (or true) to boot without the interactive shell.  Use `shellcfg`
to display the current value.  Up/Down recall command history.

More system configs live under /cfg/sys:

  system.conf          hostname and subsystem switches
  drivers/ps2.conf     keyboard/mouse enable flags
  mouse/mouse.conf     sensitivity and invert_y
  gui/gui.conf         theme (win95/dark/light) and cursor settings
  gui/hotkeys.conf     WU4X-DM hotkey bindings (action=combo)

Inspect or edit them with `config list`, `config show <path>`,
`config get <path> <key>` and `config set <path> <key> <value>`.
`mouse` shows the PS/2 mouse state, `gui` starts WU4X-DM, and
`vi <file>` (aliases `edit`, `nano`) opens BusyBox vi; `wedit` keeps the built-in editor.
