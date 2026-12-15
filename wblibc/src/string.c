/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "wblibc.h"

/* Small freestanding string layer.  No libc headers, no hidden dependencies. */

wb_usize wb_strlen(const char* text) {
    wb_usize length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

char* wb_strcpy(char* destination, const char* source) {
    char* out = destination;
    while ((*out++ = *source++) != '\0') {
        /* copy until the terminator is in place */
    }
    return destination;
}

int wb_strcmp(const char* left, const char* right) {
    while (*left != '\0' && *left == *right) {
        ++left;
        ++right;
    }
    return (int)(unsigned char)*left - (int)(unsigned char)*right;
}

void* wb_memcpy(void* destination, const void* source, wb_usize length) {
    unsigned char* out = (unsigned char*)destination;
    const unsigned char* in = (const unsigned char*)source;
    for (wb_usize i = 0; i < length; ++i) {
        out[i] = in[i];
    }
    return destination;
}

void* wb_memset(void* destination, int value, wb_usize length) {
    unsigned char* out = (unsigned char*)destination;
    const unsigned char byte = (unsigned char)value;
    for (wb_usize i = 0; i < length; ++i) {
        out[i] = byte;
    }
    return destination;
}

int wb_memcmp(const void* left, const void* right, wb_usize length) {
    const unsigned char* a = (const unsigned char*)left;
    const unsigned char* b = (const unsigned char*)right;
    for (wb_usize i = 0; i < length; ++i) {
        if (a[i] != b[i]) {
            return (int)a[i] - (int)b[i];
        }
    }
    return 0;
}
