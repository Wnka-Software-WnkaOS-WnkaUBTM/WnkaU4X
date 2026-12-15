/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include <cstdarg>
#include "types.h" // needed for usize

namespace log {

void init(); 
void vprintf(const char* fmt, va_list ap);
void printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// NEW:
void write(const char* data, usize len);

// Prepends "[S.FFFF] " uptime stamps (PIT ticks) to every printf.
void timestamp(bool enable);

void console_output(bool enable);

// Boot log capture (in-memory). When enabled, log output is also appended to
// a fixed buffer that can be flushed to a file later.
void capture(bool enable);
bool capture_enabled();
bool flush_capture(const char* path);

} // namespace log