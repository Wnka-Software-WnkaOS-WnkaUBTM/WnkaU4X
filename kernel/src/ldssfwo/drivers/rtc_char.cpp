/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "ldssfwo/ldssfwo.h"
#include "core/string.h"
#include "drivers/rtc.h"
#include "user/user.h"

namespace ldssfwo {
namespace {

// Subset of Linux drivers/rtc/rtc-cmos.c.  It keeps the Linux rtc_time ABI
// and RTC_RD_TIME request while reading the existing CMOS RTC driver.
struct RtcTime {
    i32 tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year;
    i32 tm_wday, tm_yday, tm_isdst;
};
static_assert(sizeof(RtcTime) == 36);

constexpr u64 RTC_RD_TIME = ioc_read('p', 0x09, sizeof(RtcTime));
constexpr u64 RTC_SET_TIME = ioc_write('p', 0x0a, sizeof(RtcTime));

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

int device_open(File* file) {
    file->private_data = nullptr;
    return 0;
}
int device_release(File*) { return 0; }

// Linux rtc_read() returns seconds since 1970 as a little-endian u32.
i64 device_read(File*, u8* buffer, usize length) {
    if (buffer == nullptr) return -EFAULT;
    if (length < sizeof(u32)) return -EINVAL;

    i64 seconds = 0;
    if (!rtc::epoch_seconds(seconds)) return -EIO;
    const u32 value = static_cast<u32>(seconds);
    memcpy(buffer, &value, sizeof(value));
    return sizeof(value);
}

i64 device_write(File*, const u8*, usize) { return -EINVAL; }

i64 device_ioctl(File*, u64 request, u64 argument) {
    if (request == RTC_SET_TIME) return -EINVAL;
    if (request != RTC_RD_TIME) return -ENOTTY;
    if (ioc_size(request) != sizeof(RtcTime) ||
        !user::valid_user_range(argument, sizeof(RtcTime))) {
        return -EFAULT;
    }

    rtc::DateTime now;
    if (!rtc::read(now)) return -EIO;
    const i64 days = days_from_civil(now.year, now.month, now.day);
    const i64 year_start = days_from_civil(now.year, 1, 1);

    RtcTime time;
    memset(&time, 0, sizeof(time));
    time.tm_sec = now.second;
    time.tm_min = now.minute;
    time.tm_hour = now.hour;
    time.tm_mday = now.day;
    time.tm_mon = now.month - 1;
    time.tm_year = now.year - 1900;
    i64 weekday = (days + 4) % 7;
    if (weekday < 0) weekday += 7;
    time.tm_wday = static_cast<i32>(weekday);
    time.tm_yday = static_cast<i32>(days - year_start);
    time.tm_isdst = 0;
    memcpy(reinterpret_cast<void*>(argument), &time, sizeof(time));
    return 0;
}

i64 device_lseek(File*, i64, int) { return -ESPIPE; }

const FileOperations rtc_ops{device_open, device_release, device_read,
                             device_write, device_ioctl, device_lseek, nullptr};
const Driver rtc_driver{"ldssfwo_rtc", 10, 0, DRIVER_FLAG_CHAR, 0, &rtc_ops};

} // namespace

bool register_rtc_driver() { return register_driver(rtc_driver); }

} // namespace ldssfwo
