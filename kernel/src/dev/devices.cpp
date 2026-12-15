/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "dev/devices.h"
#include "arch/arch.h"
#include "core/string.h"
#include "dev/tty.h"
#include "drivers/random.h"
#include "drivers/rtc.h"
#include "fs/vfs.h"
#include "user/user.h"

namespace devices {

namespace {

constexpr int EIO = 5, EFAULT = 14, ENOSYS = 38, ENOTTY = 25;
constexpr u64 RTC_RD_TIME = 0x80247009; // _IOR('p', 0x09, struct rtc_time)

i64 discard_read(vfs::Node*, u8*, usize) { return 0; }
i64 discard_write(vfs::Node*, const u8*, usize length) {
    return static_cast<i64>(length);
}
i64 notty_ioctl(vfs::Node*, u64, u64) { return -ENOTTY; }

i64 zero_read(vfs::Node*, u8* buffer, usize length) {
    if (buffer == nullptr) return -EFAULT;
    memset(buffer, 0, length);
    return static_cast<i64>(length);
}

i64 random_read(vfs::Node*, u8* buffer, usize length) {
    if (buffer == nullptr) return -EFAULT;
    if (!random::secure_bytes(buffer, length)) return -ENOSYS;
    return static_cast<i64>(length);
}

i64 tty_read(vfs::Node*, u8* buffer, usize length) {
    return tty::read(reinterpret_cast<char*>(buffer), length);
}

i64 tty_write(vfs::Node*, const u8* buffer, usize length) {
    return tty::write(reinterpret_cast<const char*>(buffer), length);
}

i64 tty_ioctl(vfs::Node*, u64 request, u64 arg) {
    return tty::ioctl(request, arg);
}

usize put_decimal(char* buffer, usize pos, u32 value, usize width) {
    char digits[10];
    usize count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (count < width) digits[count++] = '0';
    while (count != 0) buffer[pos++] = digits[--count];
    return pos;
}

// Days since 1970-01-01 (Howard Hinnant's civil-date algorithm).
i64 days_from_civil(i64 year, unsigned month, unsigned day) {
    year -= month <= 2;
    const i64 era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned mp = month > 2 ? month - 3 : month + 9;
    const unsigned doy = (153 * mp + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<i64>(doe) - 719468;
}

struct WNK_PACKED RtcTime {
    i32 tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year;
    i32 tm_wday, tm_yday, tm_isdst;
};
static_assert(sizeof(RtcTime) == 36);

i64 rtc_read(vfs::Node*, u8* buffer, usize length) {
    if (buffer == nullptr) return -EFAULT;
    rtc::DateTime dt;
    if (!rtc::read(dt)) return -EIO;

    char text[32];
    usize pos = put_decimal(text, 0, dt.year, 4);
    text[pos++] = '-';
    pos = put_decimal(text, pos, dt.month, 2);
    text[pos++] = '-';
    pos = put_decimal(text, pos, dt.day, 2);
    text[pos++] = ' ';
    pos = put_decimal(text, pos, dt.hour, 2);
    text[pos++] = ':';
    pos = put_decimal(text, pos, dt.minute, 2);
    text[pos++] = ':';
    pos = put_decimal(text, pos, dt.second, 2);
    text[pos++] = '\n';

    const usize count = length < pos ? length : pos;
    memcpy(buffer, text, count);
    return static_cast<i64>(count);
}

i64 rtc_ioctl(vfs::Node*, u64 request, u64 arg) {
    if (request != RTC_RD_TIME) return -ENOTTY;
    if (!user::valid_user_range(arg, sizeof(RtcTime))) return -EFAULT;

    rtc::DateTime dt;
    if (!rtc::read(dt)) return -EIO;
    const i64 days = days_from_civil(dt.year, dt.month, dt.day);
    const i64 year_start = days_from_civil(dt.year, 1, 1);

    RtcTime time;
    memset(&time, 0, sizeof(time));
    time.tm_sec = dt.second;
    time.tm_min = dt.minute;
    time.tm_hour = dt.hour;
    time.tm_mday = dt.day;
    time.tm_mon = dt.month - 1;
    time.tm_year = dt.year - 1900;
    i64 weekday = (days + 4) % 7;
    if (weekday < 0) weekday += 7;
    time.tm_wday = static_cast<i32>(weekday);
    time.tm_yday = static_cast<i32>(days - year_start);
    memcpy(reinterpret_cast<void*>(arg), &time, sizeof(time));
    return 0;
}

} // namespace

bool is_tty_node(const vfs::Node* node) {
    return node != nullptr && vfs::is_device(node) &&
           node->device->ioctl == tty_ioctl;
}

void init() {
    tty::init();

    const vfs::DeviceOps null_ops{discard_read, discard_write, notty_ioctl};
    const vfs::DeviceOps zero_ops{zero_read, discard_write, notty_ioctl};
    const vfs::DeviceOps random_ops{random_read, discard_write, notty_ioctl};
    const vfs::DeviceOps tty_ops{tty_read, tty_write, tty_ioctl};
    const vfs::DeviceOps rtc_ops{rtc_read, nullptr, rtc_ioctl};

    vfs::add_device("/dev/null", null_ops);
    vfs::add_device("/dev/zero", zero_ops);
    vfs::add_device("/dev/random", random_ops);
    vfs::add_device("/dev/urandom", random_ops);
    vfs::add_device("/dev/tty", tty_ops);
    vfs::add_device("/dev/rtc", rtc_ops);
}

} // namespace devices
