/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/rtc.h"
#include "arch/io.h"

namespace {

constexpr u16 CMOS_INDEX = 0x70;
constexpr u16 CMOS_DATA = 0x71;

u8 read_cmos(u8 reg) {
    // Bit 7 of the index port disables NMI while the register is selected.
    const u8 previous = static_cast<u8>(inb(CMOS_INDEX) & 0x80u);
    outb(CMOS_INDEX, static_cast<u8>((reg & 0x7Fu) | 0x80u));
    const u8 value = inb(CMOS_DATA);
    outb(CMOS_INDEX, previous);
    return value;
}

void write_cmos(u8 reg, u8 value) {
    const u8 previous = static_cast<u8>(inb(CMOS_INDEX) & 0x80u);
    outb(CMOS_INDEX, static_cast<u8>((reg & 0x7Fu) | 0x80u));
    outb(CMOS_DATA, value);
    outb(CMOS_INDEX, previous);
}

u8 from_bcd(u8 value, bool binary) {
    if (binary) return value;
    return static_cast<u8>((value >> 4) * 10 + (value & 0x0Fu));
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

} // namespace

namespace rtc {

bool read(DateTime& out) {
    const u8 status_b = read_cmos(0x0B);
    const bool binary = (status_b & 0x04u) != 0;
    const bool hour24 = (status_b & 0x02u) != 0;

    const u8 second_reg = read_cmos(0x00);
    const u8 minute_reg = read_cmos(0x02);
    const u8 hour_reg = read_cmos(0x04);
    const u8 day_reg = read_cmos(0x07);
    const u8 month_reg = read_cmos(0x08);
    const u8 year_reg = read_cmos(0x09);

    u16 year = static_cast<u16>(2000 + from_bcd(year_reg, binary));
    const u8 century = read_cmos(0x32);
    if (century != 0 && century != 0xFF) {
        year = static_cast<u16>(from_bcd(century, binary) * 100 +
                                from_bcd(year_reg, binary));
    }

    u8 hour = from_bcd(static_cast<u8>(hour_reg & 0x7Fu), binary);
    if (!hour24 && (hour_reg & 0x80u) != 0) hour = static_cast<u8>((hour % 12) + 12);
    else if (!hour24 && hour == 12) hour = 0;

    out.year = year;
    out.month = from_bcd(month_reg, binary);
    out.day = from_bcd(day_reg, binary);
    out.hour = hour;
    out.minute = from_bcd(minute_reg, binary);
    out.second = from_bcd(second_reg, binary);
    return present();
}

void enable_periodic() {
    // Register A: 2 Hz periodic rate (0x0F), keep the oscillator divider.
    write_cmos(0x0A, static_cast<u8>((read_cmos(0x0A) & 0xF0u) | 0x06u));
    // Register B: periodic interrupt enable, preserve other settings.
    write_cmos(0x0B, static_cast<u8>(read_cmos(0x0B) | 0x40u));
}

void disable_periodic() {
    write_cmos(0x0B, static_cast<u8>(read_cmos(0x0B) & ~0x40u));
}

u8 reg_c() { return read_cmos(0x0C); }

void clear_periodic() {
    // Reading register C acknowledges the interrupt.
    (void)read_cmos(0x0C);
}

bool epoch_seconds(i64& out) {
    DateTime now;
    if (!read(now)) return false;
    out = days_from_civil(now.year, now.month, now.day) * 86400 +
          static_cast<i64>(now.hour) * 3600 + static_cast<i64>(now.minute) * 60 +
          static_cast<i64>(now.second);
    return true;
}

bool present() {
    DateTime now;
    const u8 status_b = read_cmos(0x0B);
    const bool binary = (status_b & 0x04u) != 0;
    now.year = static_cast<u16>(2000 + from_bcd(read_cmos(0x09), binary));
    now.month = from_bcd(read_cmos(0x08), binary);
    now.day = from_bcd(read_cmos(0x07), binary);
    return now.year >= 2000 && now.year <= 2100 && now.month >= 1 &&
           now.month <= 12 && now.day >= 1 && now.day <= 31;
}

} // namespace rtc