/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/format.h"

namespace {

void emit_padding(FormatOut out, void* ctx, char pad, int count) {
    while (count-- > 0) out(ctx, pad);
}

void emit_number(FormatOut out, void* ctx, u64 value, int base, bool upper,
                 bool negative, int width, bool left, bool zero_pad) {
    char tmp[70];
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;

    if (value == 0) {
        tmp[n++] = '0';
    } else {
        while (value != 0) {
            tmp[n++] = digits[value % static_cast<u64>(base)];
            value /= static_cast<u64>(base);
        }
    }
    if (negative) tmp[n++] = '-';

    int padding = width > n ? width - n : 0;
    if (!left) emit_padding(out, ctx, zero_pad ? '0' : ' ', padding);

    // Sign must stay in front of zero padding.
    if (negative && zero_pad && !left) {
        out(ctx, '-');
        emit_padding(out, ctx, '0', padding);
        for (int i = n - 2; i >= 0; --i) out(ctx, tmp[i]);
    } else {
        for (int i = n - 1; i >= 0; --i) out(ctx, tmp[i]);
    }

    if (left) emit_padding(out, ctx, ' ', padding);
}

} // namespace

void format_v(FormatOut out, void* ctx, const char* fmt, va_list ap) {
    for (const char* p = fmt; *p != '\0'; ++p) {
        if (*p != '%') {
            out(ctx, *p);
            continue;
        }

        ++p;
        if (*p == '\0') break;
        if (*p == '%') {
            out(ctx, '%');
            continue;
        }

        bool left = false;
        bool zero_pad = false;
        for (;;) {
            if (*p == '-') {
                left = true;
                ++p;
            } else if (*p == '0') {
                zero_pad = true;
                ++p;
            } else {
                break;
            }
        }

        int width = 0;
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            ++p;
        }

        bool has_precision = false;
        int precision = 0;
        if (*p == '.') {
            ++p;
            has_precision = true;
            if (*p == '*') {
                precision = va_arg(ap, int);
                ++p;
                if (precision < 0) has_precision = false;
            } else {
                while (*p >= '0' && *p <= '9') {
                    precision = precision * 10 + (*p - '0');
                    ++p;
                }
            }
        }

        int longs = 0;
        while (*p == 'l') {
            ++longs;
            ++p;
        }
        if (*p == 'h') {
            ++p;
            if (*p == 'h') ++p;
            longs = -1;
        } else if (*p == 'z' || *p == 'j' || *p == 't') {
            longs = 2;
            ++p;
        }

        switch (*p) {
            case 'c': {
                char c = static_cast<char>(va_arg(ap, int));
                if (!left && width > 1) emit_padding(out, ctx, ' ', width - 1);
                out(ctx, c);
                if (left && width > 1) emit_padding(out, ctx, ' ', width - 1);
                break;
            }
            case 's': {
                const char* s = va_arg(ap, const char*);
                if (s == nullptr) s = "(null)";
                int len = 0;
                while (s[len] != '\0') ++len;
                if (has_precision && precision < len) len = precision;
                if (!left && width > len) emit_padding(out, ctx, ' ', width - len);
                for (int i = 0; i < len; ++i) out(ctx, s[i]);
                if (left && width > len) emit_padding(out, ctx, ' ', width - len);
                break;
            }
            case 'd':
            case 'i': {
                i64 value;
                if (longs >= 2) value = va_arg(ap, i64);
                else if (longs == 1) value = va_arg(ap, long);
                else value = va_arg(ap, int);
                bool negative = value < 0;
                u64 mag = negative ? static_cast<u64>(-(value + 1)) + 1 : static_cast<u64>(value);
                emit_number(out, ctx, mag, 10, false, negative, width, left, zero_pad);
                break;
            }
            case 'u':
            case 'x':
            case 'X':
            case 'o': {
                u64 value;
                if (longs >= 2) value = va_arg(ap, u64);
                else if (longs == 1) value = va_arg(ap, unsigned long);
                else value = va_arg(ap, unsigned int);
                int base = (*p == 'o') ? 8 : ((*p == 'u') ? 10 : 16);
                emit_number(out, ctx, value, base, *p == 'X', false, width, left, zero_pad);
                break;
            }
            case 'p': {
                u64 value = reinterpret_cast<u64>(va_arg(ap, void*));
                if (!left) emit_padding(out, ctx, ' ', width > 18 ? width - 18 : 0);
                out(ctx, '0');
                out(ctx, 'x');
                emit_number(out, ctx, value, 16, false, false, 16, false, true);
                break;
            }
            default:
                out(ctx, '%');
                out(ctx, *p);
                break;
        }
    }
}
