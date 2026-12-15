/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Minimal guest TinyCC header: LSSFWO provides these as raw syscalls. */
#pragma once

#include <stddef.h>

typedef long ssize_t;
typedef unsigned int uid_t;
typedef unsigned int gid_t;
typedef int fd_t;

ssize_t read(int fd, void* buffer, size_t count);
ssize_t write(int fd, const void* buffer, size_t count);
int close(int fd);
void _exit(int status);
