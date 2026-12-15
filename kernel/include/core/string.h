/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

extern "C" {
void* memcpy(void* dst, const void* src, usize n);
void* memmove(void* dst, const void* src, usize n);
void* memset(void* dst, int value, usize n);
int   memcmp(const void* a, const void* b, usize n);

usize strlen(const char* s);
int   strcmp(const char* a, const char* b);
int   strcasecmp(const char* a, const char* b);
int   strncmp(const char* a, const char* b, usize n);
char* strcpy(char* dst, const char* src);
char* strncpy(char* dst, const char* src, usize n);
char* strchr(const char* s, int c);
}
