/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// CMOS real-time clock (MC146818 / compatible).  Reads wall-clock time from
// the RTC registers through I/O ports 0x70 (index) and 0x71 (data).  The
// driver handles both BCD and binary modes and 12/24-hour clocks.
namespace rtc {

struct DateTime {
    u16 year = 0;
    u8 month = 0;
    u8 day = 0;
    u8 hour = 0;
    u8 minute = 0;
    u8 second = 0;
};

// Fills `out` with the current date/time.  Returns false when the clock is
// not set (all-zero date).
bool read(DateTime& out);

// True when the RTC responds with a plausible date.
bool present();

// Seconds since 1970-01-01 UTC, converted from the CMOS date/time.
bool epoch_seconds(i64& out);

// Periodic interrupt (IRQ8) control used by the IOAPIC delivery test.
void enable_periodic();
void disable_periodic();
void clear_periodic();
u8 reg_c();

} // namespace rtc