/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "arch/arch.h"
#include "core/types.h"

// User-space system call library for WKernelU4X.
//
// Include this header from a ring-3 program and call the wrappers below.
// A program is built with kernel/user/Makefile and linked at 0x4000000000
// (see kernel/user/linker.ld).  See docs/SYSCALL.md for the
// full ABI reference.

#include <user/syscall.h>

namespace syscall {

// Raw int 0x80 invocation: rax = number, rdi/rsi/rdx = arguments.
inline long invoke(long number, long arg1 = 0, long arg2 = 0, long arg3 = 0) {
    long result;
    asm volatile("int $0x80"
                 : "=a"(result)
                 : "a"(number), "D"(arg1), "S"(arg2), "d"(arg3)
                 : "memory");
    return result;
}

inline void exit(int status) {
    invoke(SYS_EXIT, status);
    __builtin_unreachable();
}

inline long write(int fd, const void* buffer, usize length) {
    return invoke(SYS_WRITE, fd, reinterpret_cast<long>(buffer),
                  static_cast<long>(length));
}

inline void yield() { invoke(SYS_YIELD); }

inline void sleep(u32 milliseconds) {
    invoke(SYS_SLEEP, static_cast<long>(milliseconds));
}

inline int open(const char* path, int flags = O_RDONLY, int mode = 0) {
    (void)mode;
    return static_cast<int>(invoke(SYS_OPEN, reinterpret_cast<long>(path),
                                   flags, mode));
}

inline int close(int fd) {
    return static_cast<int>(invoke(SYS_CLOSE, fd));
}

inline long read(int fd, void* buffer, usize length) {
    return invoke(SYS_READ, fd, reinterpret_cast<long>(buffer),
                  static_cast<long>(length));
}

inline long lseek(int fd, long offset, int whence) {
    return invoke(SYS_LSEEK, fd, offset, whence);
}

inline int stat(const char* path, Stat* info) {
    return static_cast<int>(invoke(SYS_STAT, reinterpret_cast<long>(path),
                                   reinterpret_cast<long>(info)));
}

inline int mkdir(const char* path) {
    return static_cast<int>(invoke(SYS_MKDIR, reinterpret_cast<long>(path)));
}

inline int unlink(const char* path) {
    return static_cast<int>(invoke(SYS_UNLINK, reinterpret_cast<long>(path)));
}

inline int rmdir(const char* path) {
    return static_cast<int>(invoke(SYS_RMDIR, reinterpret_cast<long>(path)));
}

inline int chdir(const char* path) {
    return static_cast<int>(invoke(SYS_CHDIR, reinterpret_cast<long>(path)));
}

inline long getcwd(char* buffer, usize size) {
    return invoke(SYS_GETCWD, reinterpret_cast<long>(buffer),
                  static_cast<long>(size));
}

inline int truncate(const char* path, usize length) {
    (void)length;
    return static_cast<int>(invoke(SYS_TRUNCATE, reinterpret_cast<long>(path),
                                   static_cast<long>(length)));
}

inline int readdir(int fd, Dirent* entry, usize size = sizeof(Dirent)) {
    return static_cast<int>(invoke(SYS_READDIR, fd,
                                   reinterpret_cast<long>(entry),
                                   static_cast<long>(size)));
}

inline u64 ticks() { return static_cast<u64>(invoke(SYS_TICKS)); }

inline int getpid() { return static_cast<int>(invoke(SYS_GETPID)); }

// Non-blocking keyboard read: returns the next character or -1 if the buffer
// is empty.
inline int getchar() { return static_cast<int>(invoke(SYS_GETCHAR)); }

// Framebuffer geometry.  Returns 0 on success and -1 when the firmware did not
// provide a usable linear framebuffer.
inline int fb_info(FbInfo* info) {
    return static_cast<int>(invoke(SYS_GFX_INFO, reinterpret_cast<long>(info)));
}

// Maps the boot framebuffer into the calling process and returns its user
// virtual address, or -1 on failure.  When `address` is non-null the mapped
// address is also stored there.
inline u64 fb_map(u64* address = nullptr) {
    return static_cast<u64>(invoke(SYS_GFX_MAP,
                                   reinterpret_cast<long>(address)));
}

// Non-blocking pointer snapshot; reading clears the accumulated delta.
inline int mouse_state(MouseState* state) {
    return static_cast<int>(invoke(SYS_MOUSE,
                                   reinterpret_cast<long>(state)));
}

// Non-blocking key event.  Returns 1 when an event was written, 0 when the
// queue is empty and -1 on a bad pointer.
inline int key_event(KeyEvent* event) {
    return static_cast<int>(invoke(SYS_KEY,
                                   reinterpret_cast<long>(event)));
}

} // namespace syscall