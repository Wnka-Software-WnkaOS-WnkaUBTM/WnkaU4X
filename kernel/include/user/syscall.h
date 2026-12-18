/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "arch/arch.h"
#include "core/types.h"

// Kernel-side definitions of the system call ABI.  User programs include
// this file too (it only contains constants and plain structs); the inline
// wrappers live in kernel/user/syscall.h.
namespace syscall {

// Installs the BSP's default descriptor table in per-CPU state.
void init_tables();

// System call numbers.  Keep this list in sync with SYSCALL.md.
constexpr int SYS_EXIT     = 0;
constexpr int SYS_WRITE    = 1;
constexpr int SYS_YIELD    = 2;
constexpr int SYS_SLEEP    = 3;
constexpr int SYS_OPEN     = 4;
constexpr int SYS_CLOSE    = 5;
constexpr int SYS_READ     = 6;
constexpr int SYS_LSEEK    = 7;
constexpr int SYS_STAT     = 8;
constexpr int SYS_MKDIR    = 9;
constexpr int SYS_UNLINK   = 10;
constexpr int SYS_RMDIR    = 11;
constexpr int SYS_CHDIR    = 12;
constexpr int SYS_GETCWD   = 13;
constexpr int SYS_READDIR  = 14;
constexpr int SYS_TRUNCATE = 15;
constexpr int SYS_TICKS    = 16;
constexpr int SYS_GETPID   = 17;
constexpr int SYS_GETCHAR  = 18;

// Native graphics/input ABI for ring-3 GUI programs.  The same functionality
// is reachable through the numbered Linux gateway (1000+), but the native
// installer and future shells use the low numbers so they do not depend on
// LSSFWO being initialised.
constexpr int SYS_GFX_INFO  = 19;
constexpr int SYS_GFX_MAP   = 20;
constexpr int SYS_MOUSE     = 21;
constexpr int SYS_KEY       = 22;

struct FbInfo {
    u64 phys_base;
    u32 width;
    u32 height;
    u32 stride;       // pixels per scan line
    u32 pixel_format;
    u64 size_bytes;
};

// Reading the mouse state clears the accumulated deltas.
struct MouseState {
    i32 dx;
    i32 dy;
    u32 buttons;
    u32 packets;
};

// Bit values for KeyEvent::mods.
constexpr u32 KEY_MOD_CTRL  = 1u << 0;
constexpr u32 KEY_MOD_SHIFT = 1u << 1;
constexpr u32 KEY_MOD_ALT   = 1u << 2;

// One non-blocking key event.  `code` is the ASCII character (or 0 for a
// non-printing key), `mods` is a KEY_MOD_* mask.  SYS_KEY_EVENT returns 1 when
// an event was written and 0 when the queue is empty.
struct KeyEvent {
    i32 code;
    u32 mods;
    u32 pressed;
    u32 reserved;
};

// Linux x86-64 process-control numbers, handled by the LSSFWO `syscall` gate.
// The low numbers above remain the native int 0x80 ABI.
constexpr int SYS_CLONE    = 56;
constexpr int SYS_FORK     = 57;
constexpr int SYS_VFORK    = 58;
constexpr int SYS_EXECVE   = 59;
constexpr int SYS_WAIT4    = 61;

// LSSFWO framebuffer ABI.  These are deliberately outside the Linux range:
// there is no Linux syscall for "map the boot framebuffer".
constexpr int SYS_FB_INFO  = 1000;
constexpr int SYS_FB_MAP   = 1001;
// PS/2 (and USB HID boot) mouse state: {i32 dx, i32 dy, u32 buttons, u32 packets}.
// Reading clears the accumulated deltas.  The display server uses this to
// turn kernel mouse input into X pointer events.
constexpr int SYS_MOUSE_STATE = 1002;

// LDSSFWO (Linux Drivers Sub-System For WnkaOS) ABI.  Driver I/O still uses
// the normal Linux open/read/write/ioctl/lseek/close syscalls; these four
// calls add driver discovery and opening a registered driver by name.
constexpr int SYS_LDSSFWO_INFO  = 1100;
constexpr int SYS_LDSSFWO_LIST  = 1101;
constexpr int SYS_LDSSFWO_OPEN  = 1102;
constexpr int SYS_LDSSFWO_IOCTL = 1103;

// Runs the in-kernel shell (WnShellUX) in the calling task, bound to the
// supplied PTY descriptors.  Never returns to user space: the kernel shell's
// command loop owns the task until `exit` is typed.
constexpr int SYS_WNKA_SHELL  = 1104;

// Number of tasks currently inside the WnShellUX PTY bridge.  Early boot logs
// must not touch per-CPU/task state through the redirect helpers, so the guard
// is a count rather than a single shared "active" boolean: several terminal
// windows can run WnShellUX at the same time.
extern volatile unsigned g_shell_bridge_count;

// Kernel-internal descriptor access for the shell PTY bridge.  Unlike the
// user-facing read/write these take kernel buffers and accept device nodes.
i64 kernel_fd_read(int fd, void* buffer, usize length);
i64 kernel_fd_write(int fd, const void* buffer, usize length);

// Around a program launched from the attached WnShellUX: remember its PTY
// line discipline, then restore it after exit (normal or Ctrl+C) and clear
// the screen only if the program changed it.  Raw-mode programs such as vi
// otherwise leave the terminal without input echo and with stale editor text.
void snapshot_attached_shell_pty();
void restore_attached_shell_pty();

// True once the terminal host has closed the PTY master, so the attached
// shell must leave its input loop instead of spinning on end-of-file.
bool attached_shell_pty_eof();

// open() flags.
constexpr int O_RDONLY    = 0;
constexpr int O_WRONLY    = 1;
constexpr int O_RDWR      = 2;
constexpr int O_CREAT     = 0x0040;
constexpr int O_TRUNC     = 0x0200;
constexpr int O_APPEND    = 0x0400;
constexpr int O_DIRECTORY = 0x10000;

// lseek() whence values.
constexpr int SEEK_SET = 0;
constexpr int SEEK_CUR = 1;
constexpr int SEEK_END = 2;

// stat() file types and permissions.
constexpr u32 S_IFREG = 0x8000;
constexpr u32 S_IFDIR = 0x4000;
constexpr u32 S_IRUSR = 0x0100;
constexpr u32 S_IWUSR = 0x0080;
constexpr u32 S_IXUSR = 0x0040;
constexpr u32 S_IRGRP = 0x0020;
constexpr u32 S_IWGRP = 0x0010;
constexpr u32 S_IXGRP = 0x0008;
constexpr u32 S_IROTH = 0x0004;
constexpr u32 S_IWOTH = 0x0002;
constexpr u32 S_IXOTH = 0x0001;

// readdir() entry types.
constexpr u32 DT_UNKNOWN = 0;
constexpr u32 DT_FILE    = 1;
constexpr u32 DT_DIR     = 2;

constexpr usize NAME_MAX = 256;

struct Stat {
    u64 size;      // file size in bytes (0 for directories)
    u32 type;      // S_IFREG or S_IFDIR
    u32 mode;      // permission bits, e.g. 0644 / 0755
    u32 cluster;   // first FAT32 cluster (0 on the ram-disk)
    u32 links;     // always 1
};

struct Dirent {
    char name[NAME_MAX];
    u32 type;      // DT_FILE or DT_DIR
    u32 size;      // file size (0 for directories)
    u64 reserved;  // padding, must be zero
};

// LDSSFWO discovery structures.  Mirrored by linux-progs/ldssfwo_test.c.
struct LdssfwoInfo {
    u32 version;
    u32 driver_count;
    u32 max_drivers;
    u32 flags;
};

struct LdssfwoDriverInfo {
    char name[32];
    u16 major;
    u16 minor;
    u16 flags;
    u16 reserved;
    u64 capabilities;
};

// int 0x80 entry point (called from src/user/user.cpp).
void handle(InterruptFrame* frame);

// Register state for the `syscall` instruction gate. Field order matches the
// pushes in src/arch/x86_64/user.S.
struct LinuxFrame {
    u64 rdi, rsi, rdx, r10, r8, r9;
    u64 rax;
    u64 rcx, r11;
    u64 rsp;
    u64 rbx, rbp, r12, r13, r14, r15;
};

// Enables the MSR-based syscall entry point and installs its handler.
void init_gate();

// LSSFWO syscall dispatcher (numbers from the x86-64 Linux table).
void handle_linux(LinuxFrame* frame);

// Opaque per-task fd table.  The default table is used by the shell and by
// native int 0x80 programs; a cloned Linux task can be given its own table.
struct FdTable;

FdTable* create_fd_table();
FdTable* clone_fd_table(FdTable* source);
void destroy_fd_table(FdTable* table);
FdTable* current_fd_table();
void switch_fd_table(FdTable* table);

// Bounded user-pointer helpers shared by execve() and the dispatcher.
bool copy_out(u64 destination, const void* source, usize length);
bool copy_string(char* destination, usize capacity, u64 source);

// Resets the active fd table to the default stdin/stdout/stderr console
// descriptors; called before a user program starts and again when it exits.
void close_all();

} // namespace syscall

extern "C" u64 linux_syscall_dispatch(syscall::LinuxFrame* frame);
