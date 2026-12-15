/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// LSSFWO TTY: the same terminal backs fd 0/1/2 and /dev/tty.  Only the ioctls
// whose behaviour is actually implemented are accepted.
namespace tty {

constexpr u64 TCGETS = 0x5401;
constexpr u64 TCSETS = 0x5402;
constexpr u64 TCSETSW = 0x5403;
constexpr u64 TCSETSF = 0x5404;
// glibc 2.44 calls TCGETS2/TCSETS2* from isatty/tcgetattr/tcsetattr.
constexpr u64 TCGETS2 = 0x802c542a;
constexpr u64 TCSETS2 = 0x402c542b;
constexpr u64 TCSETSW2 = 0x402c542c;
constexpr u64 TCSETSF2 = 0x402c542d;
// Fetch-style tools ask for the terminal size before drawing their output.
constexpr u64 TIOCGWINSZ = 0x5413;

struct Winsize {
    u16 row;
    u16 col;
    u16 xpixel;
    u16 ypixel;
};
static_assert(sizeof(Winsize) == 8);

// Linux keyboard/console ioctl used to hand the framebuffer to a full-screen
// graphics client. The argument is the mode value itself, not a pointer.
constexpr u64 KDSETMODE   = 0x4B3A;
constexpr u64 KD_TEXT     = 0x00;
constexpr u64 KD_GRAPHICS = 0x01;

// glibc's x86-64 struct termios (NCCS = 32, 4-byte aligned -> 60 bytes).
// Speeds are stored internally as numeric bits per second, as Linux does.
struct Termios {
    u32 c_iflag;
    u32 c_oflag;
    u32 c_cflag;
    u32 c_lflag;
    u8 c_line;
    u8 c_cc[32];
    u32 c_ispeed;
    u32 c_ospeed;
};
static_assert(sizeof(Termios) == 60);

// Linux struct termios2 (NCCS = 19, speeds at offsets 36 and 40).
struct Termios2 {
    u32 c_iflag;
    u32 c_oflag;
    u32 c_cflag;
    u32 c_lflag;
    u8 c_line;
    u8 c_cc[19];
    u32 c_ispeed;
    u32 c_ospeed;
};
static_assert(sizeof(Termios2) == 44);

void init();
Termios& settings();

// Canonical or raw line input, depending on ICANON.  ECHO/ECHOE/ICRNL are
// honoured; other termios bits are stored but do not change the serial backend.
i64 read(char* buffer, usize length);
// True when read() would not block (used by poll() on stdin and /dev/tty).
bool input_ready();
i64 write(const char* buffer, usize length);

// `arg` is a user pointer.  Returns 0 on success or a negative Linux errno.
i64 ioctl(u64 request, u64 arg);

} // namespace tty
