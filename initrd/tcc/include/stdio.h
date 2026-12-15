/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Minimal guest TinyCC header.  `tcc -run` resolves libc symbols from the
 * statically linked tcc process itself. */
#pragma once

#include <stddef.h>

typedef struct _IO_FILE FILE;
extern FILE* stdout;
extern FILE* stderr;
extern FILE* stdin;

int printf(const char* format, ...);
int fprintf(FILE* stream, const char* format, ...);
int puts(const char* text);
int fflush(FILE* stream);
int fputs(const char* text, FILE* stream);
int fputc(int character, FILE* stream);
