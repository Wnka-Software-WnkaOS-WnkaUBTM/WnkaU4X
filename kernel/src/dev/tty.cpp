/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "dev/tty.h"
#include "arch/arch.h"
#include "console/console.h"
#include "console/serial.h"
#include "core/log.h"
#include "core/string.h"
#include "drivers/usb_hid.h"
#include "sys/input.h"
#include "task/task.h"
#include "user/user.h"

namespace tty {

namespace {

constexpr u32 BRKINT = 0x0002;
constexpr u32 ICRNL  = 0x0100;
constexpr u32 IXON   = 0x0400;
constexpr u32 OPOST  = 0x0001;
constexpr u32 B38400 = 0x000f;  // Linux/glibc B38400 (octal 0000017)
constexpr u32 BOTHER = 0x1000;
constexpr u32 CS8    = 0x0030;
constexpr u32 CREAD  = 0x0080;
constexpr u32 HUPCL  = 0x0400;
constexpr u32 CLOCAL = 0x0800;
constexpr u32 ISIG   = 0x0001;
constexpr u32 ICANON = 0x0002;
constexpr u32 ECHO   = 0x0008;
constexpr u32 ECHOE  = 0x0010;
constexpr u32 ECHOK  = 0x0020;
constexpr u32 IEXTEN = 0x8000;

constexpr u32 VERASE = 2;
constexpr u32 VKILL  = 3;
constexpr u32 VEOF   = 4;
constexpr u32 VTIME  = 5;
constexpr u32 VMIN   = 6;
constexpr u32 VSTART = 8;
constexpr u32 VSTOP  = 9;
constexpr u32 VSUSP  = 10;
constexpr u32 VREPRINT = 12;
constexpr u32 VWERASE  = 14;
constexpr u32 VLNEXT   = 15;

constexpr int EFAULT = 14, EINVAL = 22, ENOTTY = 25;

struct BaudEntry {
    u32 code;
    u32 bps;
};
constexpr BaudEntry BAUDS[] = {
    {0x0000, 0},      {0x0001, 50},     {0x0002, 75},     {0x0003, 110},
    {0x0004, 134},    {0x0005, 150},    {0x0006, 200},    {0x0007, 300},
    {0x0008, 600},    {0x0009, 1200},   {0x000a, 1800},   {0x000b, 2400},
    {0x000c, 4800},   {0x000d, 9600},   {0x000e, 19200},  {0x000f, 38400},
    {0x1001, 57600},  {0x1002, 115200}, {0x1003, 230400}, {0x1004, 460800},
    {0x1005, 500000}, {0x1006, 576000}, {0x1007, 921600}, {0x1008, 1000000},
    {0x1009, 1152000},{0x100a, 1500000},{0x100b, 2000000},{0x100c, 2500000},
    {0x100d, 3000000},{0x100e, 3500000},{0x100f, 4000000},
};

// Legacy TCGETS/TCSETS carry encoded baud codes in the speed fields, while
// termios2 uses numeric bits per second.  The kernel keeps numeric speeds.
u32 decode_baud(u32 encoded) {
    for (const BaudEntry& entry : BAUDS) {
        if (entry.code == encoded) return entry.bps;
    }
    return encoded; // BOTHER already carries a numeric rate.
}

u32 encode_baud(u32 bps) {
    for (const BaudEntry& entry : BAUDS) {
        if (entry.bps == bps) return entry.code;
    }
    return BOTHER;
}

Termios g_settings;

void echo_byte(char c) {
    log::printf("%c", c);
    console::flush();
}

void echo_erase() {
    log::printf("\b \b");
    console::flush();
}

} // namespace

void init() {
    memset(&g_settings, 0, sizeof(g_settings));
    g_settings.c_iflag = BRKINT | ICRNL | IXON;
    g_settings.c_oflag = OPOST;
    g_settings.c_cflag = B38400 | CS8 | CREAD | HUPCL | CLOCAL;
    g_settings.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | IEXTEN;
    g_settings.c_cc[0] = 3;      // VINTR
    g_settings.c_cc[1] = 28;     // VQUIT
    g_settings.c_cc[VERASE] = 127;
    g_settings.c_cc[VKILL] = 21;
    g_settings.c_cc[VEOF] = 4;
    g_settings.c_cc[VTIME] = 0;
    g_settings.c_cc[VMIN] = 1;
    g_settings.c_cc[VSTART] = 17;
    g_settings.c_cc[VSTOP] = 19;
    g_settings.c_cc[VSUSP] = 26;
    g_settings.c_cc[VREPRINT] = 18;
    g_settings.c_cc[VWERASE] = 23;
    g_settings.c_cc[VLNEXT] = 22;
    g_settings.c_ispeed = 38400; // numeric bps, as in Linux termios2
    g_settings.c_ospeed = 38400;
}

Termios& settings() { return g_settings; }

void to_termios(const Termios& source, Termios& destination) {
    destination = source;
    destination.c_ispeed = encode_baud(source.c_ispeed);
    destination.c_ospeed = encode_baud(source.c_ospeed);
}

void from_termios(const Termios& source, Termios& destination) {
    destination = source;
    destination.c_ispeed = decode_baud(source.c_ispeed);
    destination.c_ospeed = decode_baud(source.c_ospeed);
}

void to_termios2(const Termios& source, Termios2& destination) {
    destination.c_iflag = source.c_iflag;
    destination.c_oflag = source.c_oflag;
    destination.c_cflag = source.c_cflag;
    destination.c_lflag = source.c_lflag;
    destination.c_line = source.c_line;
    memcpy(destination.c_cc, source.c_cc, sizeof(destination.c_cc));
    destination.c_ispeed = source.c_ispeed;
    destination.c_ospeed = source.c_ospeed;
}

void from_termios2(const Termios2& source, Termios& destination) {
    memset(&destination, 0, sizeof(destination));
    destination.c_iflag = source.c_iflag;
    destination.c_oflag = source.c_oflag;
    destination.c_cflag = source.c_cflag;
    destination.c_lflag = source.c_lflag;
    destination.c_line = source.c_line;
    memcpy(destination.c_cc, source.c_cc, sizeof(source.c_cc));
    destination.c_ispeed = source.c_ispeed;
    destination.c_ospeed = source.c_ospeed;
}

i64 read(char* out, usize length) {
    if (out == nullptr || length == 0) return 0;
    const Termios& t = g_settings;
    const bool canonical = (t.c_lflag & ICANON) != 0;
    const bool echo = (t.c_lflag & ECHO) != 0;
    usize count = 0;

    while (count < length) {
        int c = keyboard::getchar();
        if (c < 0) c = serial::try_getc();
        if (c < 0) {
            // USB HID keyboards are polled (no IRQ path). Poll here so
            // console Linux apps (busybox sh/cat/vi on /dev/tty) receive keys
            // even when no PS/2 IRQ wakes the CPU out of hlt.
            ::usb::hid::poll_input();
            input::dispatch();
            c = keyboard::getchar();
            if (c < 0) c = serial::try_getc();
            if (c < 0) {
                asm volatile("hlt");
                continue;
            }
        }
        if (c == '\r' && (t.c_iflag & ICRNL) != 0) c = '\n';
        const char ch = static_cast<char>(c);
        const u8 byte = static_cast<u8>(c);

        if (!canonical) {
            out[count++] = ch;
            if (echo) echo_byte(ch);
            return static_cast<i64>(count);
        }

        if (ch == '\b' || byte == 0x7f) {
            if (count == 0) continue;
            --count;
            if ((t.c_lflag & ECHOE) != 0 && echo) echo_erase();
            continue;
        }
        if (ch == '\n') {
            out[count++] = '\n';
            if (echo) echo_byte('\n');
            break;
        }
        // No signal delivery yet; drop other control bytes as before.
        if (byte < ' ' || byte == 0x7f) continue;

        out[count++] = ch;
        if (echo) echo_byte(ch);
    }
    return static_cast<i64>(count);
}

bool input_ready() {
    return keyboard::available() || serial::input_ready();
}

i64 write(const char* buffer, usize length) {
    if (buffer == nullptr || length == 0) return 0;
    log::write(buffer, length);
    console::flush();
    return static_cast<i64>(length);
}

i64 ioctl(u64 request, u64 arg) {
    switch (request) {
        case TCGETS: {
            if (!user::valid_user_range(arg, sizeof(Termios))) return -EFAULT;
            Termios value;
            to_termios(g_settings, value);
            memcpy(reinterpret_cast<void*>(arg), &value, sizeof(value));
            return 0;
        }
        case TCSETS:
        case TCSETSW:
        case TCSETSF: {
            if (!user::valid_user_range(arg, sizeof(Termios))) return -EFAULT;
            Termios value;
            memcpy(&value, reinterpret_cast<const void*>(arg), sizeof(value));
            from_termios(value, g_settings);
            return 0;
        }
        case TCGETS2: {
            if (!user::valid_user_range(arg, sizeof(Termios2))) return -EFAULT;
            Termios2 value;
            to_termios2(g_settings, value);
            memcpy(reinterpret_cast<void*>(arg), &value, sizeof(value));
            return 0;
        }
        case TCSETS2:
        case TCSETSW2:
        case TCSETSF2: {
            if (!user::valid_user_range(arg, sizeof(Termios2))) return -EFAULT;
            Termios2 value;
            memcpy(&value, reinterpret_cast<const void*>(arg), sizeof(value));
            from_termios2(value, g_settings);
            return 0;
        }
        case TIOCGWINSZ: {
            if (!user::valid_user_range(arg, sizeof(Winsize))) return -EFAULT;
            Winsize size = {};
            size.row = static_cast<u16>(console::rows());
            size.col = static_cast<u16>(console::columns());
            memcpy(reinterpret_cast<void*>(arg), &size, sizeof(size));
            return 0;
        }
        case KDSETMODE: {
            task::Task* self = task::current();
            const u64 owner = self != nullptr ? self->pid : 0;
            if (arg == KD_TEXT) {
                if (!console::leave_graphics(owner)) return -EINVAL;
                return 0;
            }
            if (arg == KD_GRAPHICS) {
                if (!console::enter_graphics(owner)) return -EINVAL;
                return 0;
            }
            return -EINVAL;
        }
        default:
            return -ENOTTY;
    }
}

} // namespace tty
