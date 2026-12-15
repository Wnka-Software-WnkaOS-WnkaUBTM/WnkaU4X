/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Minimal guest TinyCC header. */
#pragma once

#include <stddef.h>

void exit(int status);
int atexit(void (*function)(void));
void* malloc(size_t size);
void* calloc(size_t count, size_t size);
void* realloc(void* pointer, size_t size);
void free(void* pointer);
long strtol(const char* text, char** end, int base);
