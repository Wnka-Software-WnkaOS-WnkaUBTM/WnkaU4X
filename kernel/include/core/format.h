/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include <cstdarg>

using FormatOut = void (*)(void* ctx, char c);

// Freestanding printf core: %c %s %d %i %u %x %X %o %p %%; flags '-' and
// '0'; width, precision (including %.*s), and length h/hh/l/ll/z/j/t.
void format_v(FormatOut out, void* ctx, const char* fmt, va_list ap);
