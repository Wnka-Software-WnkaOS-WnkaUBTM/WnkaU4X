/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "wblibc.h"

/*
 * Freestanding formatter.  It writes each formatted run straight to fd 1 with
 * wb_write(); there is no FILE, no locale and no allocation behind it.
 * Supported conversions: %s %c %d %i %u %x %X %p %% and an optional `l`
 * length modifier for the integer conversions.
 */

#define WB_VA_ARG(list, type) __builtin_va_arg(list, type)

static int format_unsigned(wb_u64 value, unsigned base, int uppercase,
                           char* output) {
    char reversed[32];
    int count = 0;

    do {
        const wb_u64 digit = value % (wb_u64)base;
        reversed[count++] = digit < 10
                                ? (char)('0' + (unsigned)digit)
                                : (char)((uppercase ? 'A' : 'a') +
                                         (unsigned)(digit - 10));
        value /= (wb_u64)base;
    } while (value != 0);

    for (int i = 0; i < count; ++i) {
        output[i] = reversed[count - 1 - i];
    }
    return count;
}

static int format_signed(long value, char* output) {
    int prefix = 0;
    wb_u64 magnitude;

    if (value < 0) {
        output[0] = '-';
        prefix = 1;
        /* Avoid overflowing on LONG_MIN. */
        magnitude = (wb_u64)(-(value + 1)) + 1;
    } else {
        magnitude = (wb_u64)value;
    }
    return prefix + format_unsigned(magnitude, 10, 0, output + prefix);
}

static void emit(const char* text, int length, int* total) {
    if (length <= 0) return;
    wb_write(1, text, (wb_usize)length);
    *total += length;
}

int wb_vprintf(const char* format, wb_va_list arguments) {
    int total = 0;

    while (*format != '\0') {
        if (*format != '%') {
            const char* start = format;
            while (*format != '\0' && *format != '%') ++format;
            emit(start, (int)(format - start), &total);
            continue;
        }

        ++format;
        if (*format == '\0') break;

        if (*format == '%') {
            emit("%", 1, &total);
            ++format;
            continue;
        }

        int is_long = 0;
        if (*format == 'l') {
            is_long = 1;
            ++format;
        }

        char buffer[32];
        int count = 0;

        switch (*format) {
            case 's': {
                const char* text = WB_VA_ARG(arguments, const char*);
                if (text == 0) text = "(null)";
                emit(text, (int)wb_strlen(text), &total);
                break;
            }
            case 'c': {
                const char byte = (char)WB_VA_ARG(arguments, int);
                emit(&byte, 1, &total);
                break;
            }
            case 'd':
            case 'i': {
                const long value = is_long ? WB_VA_ARG(arguments, long)
                                           : (long)WB_VA_ARG(arguments, int);
                count = format_signed(value, buffer);
                emit(buffer, count, &total);
                break;
            }
            case 'u': {
                const wb_u64 value =
                    is_long ? (wb_u64)WB_VA_ARG(arguments, unsigned long)
                            : (wb_u64)WB_VA_ARG(arguments, unsigned int);
                count = format_unsigned(value, 10, 0, buffer);
                emit(buffer, count, &total);
                break;
            }
            case 'x':
            case 'X': {
                const wb_u64 value =
                    is_long ? (wb_u64)WB_VA_ARG(arguments, unsigned long)
                            : (wb_u64)WB_VA_ARG(arguments, unsigned int);
                count = format_unsigned(value, 16, *format == 'X', buffer);
                emit(buffer, count, &total);
                break;
            }
            case 'p': {
                const void* pointer = WB_VA_ARG(arguments, const void*);
                buffer[0] = '0';
                buffer[1] = 'x';
                count = 2 + format_unsigned(
                                (wb_u64)(wb_usize)pointer, 16, 0, buffer + 2);
                emit(buffer, count, &total);
                break;
            }
            default:
                /* Unknown conversion: print the letter instead of eating it. */
                emit(format, 1, &total);
                break;
        }
        ++format;
    }

    return total;
}

int wb_printf(const char* format, ...) {
    wb_va_list arguments;
    __builtin_va_start(arguments, format);
    const int result = wb_vprintf(format, arguments);
    __builtin_va_end(arguments);
    return result;
}
