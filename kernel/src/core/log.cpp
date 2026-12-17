/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/log.h"
#include "arch/arch.h"
#include "console/console.h"
#include "console/serial.h"
#include "core/format.h"
#include "core/string.h"
#include "fs/vfs.h"
#include "task/task.h"
#include "user/syscall.h"

namespace log {

namespace {
bool g_console_enabled = false;
bool g_timestamp = false;
bool g_capture = false;
constexpr usize CAPTURE_MAX = 64 * 1024;
char g_capture_buf[CAPTURE_MAX];
usize g_capture_len = 0;

void capture_append(const char* data, usize len) {
    if (!g_capture || data == nullptr || len == 0) return;
    if (g_capture_len >= CAPTURE_MAX) return;
    usize n = len;
    if (g_capture_len + n > CAPTURE_MAX) n = CAPTURE_MAX - g_capture_len;
    memcpy(g_capture_buf + g_capture_len, data, n);
    g_capture_len += n;
}

void capture_char(char c) { capture_append(&c, 1); }

bool shell_fd(int& fd) {
    if (__atomic_load_n(&syscall::g_shell_bridge_count, __ATOMIC_ACQUIRE) == 0)
        return false;
    task::Task* self = task::current();
    if (self == nullptr || !self->shell_attached || self->shell_out_fd < 0) {
        return false;
    }
    fd = self->shell_out_fd;
    return true;
}

void shell_out_char(void* ctx, char c) {
    const int fd = static_cast<int>(reinterpret_cast<u64>(ctx));
    (void)syscall::kernel_fd_write(fd, &c, 1);
}

void capture_cstr(const char* s) {
    if (s == nullptr) s = "(null)";
    capture_append(s, strlen(s));
}

void capture_uint(u64 value, u32 base, bool upper) {
    char tmp[32];
    usize i = 0;
    if (value == 0) { tmp[i++] = '0'; }
    while (value != 0 && i < sizeof(tmp)) {
        const u32 d = static_cast<u32>(value % base);
        tmp[i++] = static_cast<char>(d < 10 ? ('0' + d) : ((upper ? 'A' : 'a') + (d - 10)));
        value /= base;
    }
    while (i > 0) { --i; capture_char(tmp[i]); }
}

void capture_int(i64 value) {
    if (value < 0) { capture_char('-'); capture_uint(static_cast<u64>(-(value + 1)) + 1, 10, false); }
    else capture_uint(static_cast<u64>(value), 10, false);
}

void capture_vprintf(const char* fmt, va_list ap) {
    if (!g_capture || fmt == nullptr) return;
    for (usize i = 0; fmt[i] != '\0'; ++i) {
        if (fmt[i] != '%') { capture_char(fmt[i]); continue; }
        ++i;
        // skip flags/width/precision
        while (fmt[i] == '0' || fmt[i] == '-' || fmt[i] == '+' || fmt[i] == ' ' || fmt[i] == '#') ++i;
        while (fmt[i] >= '0' && fmt[i] <= '9') ++i;
        if (fmt[i] == '.') { ++i; while (fmt[i] >= '0' && fmt[i] <= '9') ++i; }
        bool long_flag = false;
        bool long_long_flag = false;
        while (fmt[i] == 'l') {
            if (long_flag) long_long_flag = true;
            long_flag = true;
            ++i;
        }
        if (fmt[i] == 'z') ++i; // size_t
        const char spec = fmt[i];
        if (spec == '\0') break;
        switch (spec) {
            case '%': capture_char('%'); break;
            case 'c': capture_char(static_cast<char>(va_arg(ap, int))); break;
            case 's': capture_cstr(va_arg(ap, const char*)); break;
            case 'd':
            case 'i':
                if (long_long_flag) capture_int(va_arg(ap, long long));
                else if (long_flag) capture_int(va_arg(ap, long));
                else capture_int(va_arg(ap, int));
                break;
            case 'u':
                if (long_long_flag) capture_uint(va_arg(ap, unsigned long long), 10, false);
                else if (long_flag) capture_uint(va_arg(ap, unsigned long), 10, false);
                else capture_uint(va_arg(ap, unsigned int), 10, false);
                break;
            case 'x':
            case 'X':
                if (long_long_flag) capture_uint(va_arg(ap, unsigned long long), 16, spec == 'X');
                else if (long_flag) capture_uint(va_arg(ap, unsigned long), 16, spec == 'X');
                else capture_uint(va_arg(ap, unsigned int), 16, spec == 'X');
                break;
            case 'p': {
                capture_cstr("0x");
                capture_uint(reinterpret_cast<u64>(va_arg(ap, void*)), 16, false);
                break;
            }
            default:
                capture_char('%');
                capture_char(spec);
                break;
        }
    }
}

void capture_timestamp() {
    if (!g_capture || !g_timestamp) return;
    const u64 ticks = timer::ticks();
    const u64 secs = ticks / 100;
    const u64 frac = (ticks % 100) * 100;
    char buf[32];
    // simple "[secs.frac] "
    // manual format
    capture_char('[');
    capture_uint(secs, 10, false);
    capture_char('.');
    // 4 digits
    char f[5] = {'0','0','0','0',0};
    u64 x = frac;
    for (int i = 3; i >= 0; --i) { f[i] = static_cast<char>('0' + (x % 10)); x /= 10; }
    capture_append(f, 4);
    capture_cstr("] ");
    (void)buf;
}

} // namespace

void init() {
    g_console_enabled = console::ready();
}

void timestamp(bool enable) {
    g_timestamp = enable;
}

void console_output(bool enable) {
    g_console_enabled = enable && console::ready();
}


void capture(bool enable) {
    g_capture = enable;
    if (enable) g_capture_len = 0;
}

bool capture_enabled() { return g_capture; }

bool flush_capture(const char* path) {
    if (path == nullptr) return false;
    // Ensure parent dirs exist best-effort.
    (void)vfs::create_directory("/log");
    (void)vfs::create_directory("/log/sys");
    return vfs::write_file(path, g_capture_buf, g_capture_len, false);
}

void vprintf(const char* fmt, va_list ap) {
    int fd = -1;
    if (shell_fd(fd)) {
        format_v(shell_out_char, reinterpret_cast<void*>(static_cast<u64>(fd)),
                 fmt, ap);
        return;
    }
    if (g_timestamp) {
        const u64 ticks = timer::ticks();
        const u64 secs = ticks / 100;
        const u64 frac = (ticks % 100) * 100; // 10 ms resolution, 4 digits
        serial::printf("[%llu.%04llu] ",
                       static_cast<unsigned long long>(secs),
                       static_cast<unsigned long long>(frac));
        if (g_console_enabled) {
            console::printf("[%llu.%04llu] ",
                            static_cast<unsigned long long>(secs),
                            static_cast<unsigned long long>(frac));
        }
        capture_timestamp();
    }
    va_list console_ap;
    va_list capture_ap;
    va_copy(console_ap, ap);
    va_copy(capture_ap, ap);
    serial::vprintf(fmt, ap);
    if (g_console_enabled) console::vprintf(fmt, console_ap);
    capture_vprintf(fmt, capture_ap);
    va_end(console_ap);
    va_end(capture_ap);
}

void printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

void write(const char* data, usize len) {
    int fd = -1;
    if (shell_fd(fd)) {
        (void)syscall::kernel_fd_write(fd, data, len);
        return;
    }
    serial::write(data, len);
    if (g_console_enabled) console::write(data, len);
    capture_append(data, len);
}

} // namespace log
