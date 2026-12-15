/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/string.h"

extern "C" void* memcpy(void* dst, const void* src, usize n) {
    auto* d = static_cast<u8*>(dst);
    auto* s = static_cast<const u8*>(src);
    if (n >= 32) {
        // Large copies: 8 bytes per rep movsq iteration (unaligned-safe).
        usize q = n / 8;
        const usize r = n % 8;
        asm volatile("rep movsq"
                     : "+S"(s), "+D"(d), "+c"(q)
                     :
                     : "memory");
        for (usize i = 0; i < r; ++i) d[i] = s[i];
        return dst;
    }
    for (usize i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}

extern "C" void* memmove(void* dst, const void* src, usize n) {
    auto* d = static_cast<u8*>(dst);
    auto* s = static_cast<const u8*>(src);
    if (d == s || n == 0) return dst;
    if (d < s || d >= s + n) return memcpy(dst, src, n); // safe forward

    // Overlapping backward copy: tail bytes first, then rep movsq with DF=1.
    const usize r = n % 8;
    usize q = n / 8;
    const u8* se = s + n - r;
    u8* de = d + n - r;
    for (usize i = r; i > 0; --i) de[i - 1] = se[i - 1];
    asm volatile("std; rep movsq; cld"
                 : "+S"(se), "+D"(de), "+c"(q)
                 :
                 : "memory");
    return dst;
}

extern "C" void* memset(void* dst, int value, usize n) {
    auto* d = static_cast<u8*>(dst);
    const u8 byte = static_cast<u8>(value);
    if (n >= 32) {
        usize q = n / 8;
        const usize r = n % 8;
        const u64 word = 0x0101010101010101ull * byte;
        asm volatile("rep stosq"
                     : "+D"(d), "+c"(q)
                     : "a"(word)
                     : "memory");
        for (usize i = 0; i < r; ++i) d[i] = byte;
        return dst;
    }
    for (usize i = 0; i < n; ++i) d[i] = byte;
    return dst;
}

extern "C" int memcmp(const void* a, const void* b, usize n) {
    auto* x = static_cast<const u8*>(a);
    auto* y = static_cast<const u8*>(b);
    for (usize i = 0; i < n; ++i) {
        if (x[i] != y[i]) return static_cast<int>(x[i]) - static_cast<int>(y[i]);
    }
    return 0;
}

extern "C" usize strlen(const char* s) {
    usize n = 0;
    while (s[n] != '\0') ++n;
    return n;
}

extern "C" int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return static_cast<unsigned char>(*a) - static_cast<unsigned char>(*b);
}

extern "C" int strcasecmp(const char* a, const char* b) {
    while (*a != '\0' && *b != '\0') {
        int ca = static_cast<unsigned char>(*a);
        int cb = static_cast<unsigned char>(*b);
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return ca - cb;
        ++a;
        ++b;
    }
    return static_cast<unsigned char>(*a) - static_cast<unsigned char>(*b);
}

extern "C" int strncmp(const char* a, const char* b, usize n) {
    for (usize i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca != cb) return ca - cb;
        if (ca == 0) break;
    }
    return 0;
}

extern "C" char* strcpy(char* dst, const char* src) {
    char* out = dst;
    while ((*dst++ = *src++) != '\0') {}
    return out;
}

extern "C" char* strncpy(char* dst, const char* src, usize n) {
    usize i = 0;
    for (; i < n && src[i] != '\0'; ++i) dst[i] = src[i];
    for (; i < n; ++i) dst[i] = '\0';
    return dst;
}

extern "C" char* strchr(const char* s, int c) {
    char needle = static_cast<char>(c);
    while (*s) {
        if (*s == needle) return const_cast<char*>(s);
        ++s;
    }
    return needle == '\0' ? const_cast<char*>(s) : nullptr;
}
