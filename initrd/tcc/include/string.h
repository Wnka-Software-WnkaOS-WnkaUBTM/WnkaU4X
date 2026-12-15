/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Minimal guest TinyCC header. */
#pragma once

#include <stddef.h>

size_t strlen(const char* text);
void* memcpy(void* destination, const void* source, size_t count);
void* memset(void* destination, int value, size_t count);
int memcmp(const void* left, const void* right, size_t count);
int strcmp(const char* left, const char* right);
char* strcpy(char* destination, const char* source);
