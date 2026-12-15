/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include <cstdarg>

namespace serial {

void init();
void putc(char c);
void puts(const char* s);
void write(const char* data, usize len);
void vprintf(const char* fmt, va_list ap);
void printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Non-blocking; returns -1 when the receive FIFO is empty.
int try_getc();
// Non-destructive readiness check used by poll().
bool input_ready();

} // namespace serial
