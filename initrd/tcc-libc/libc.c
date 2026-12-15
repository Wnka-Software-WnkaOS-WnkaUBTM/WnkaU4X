/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Minimal freestanding libc for guest TinyCC on LSSFWO.
 *
 * This is intentionally tiny: enough C runtime for `tcc -static` and
 * `tcc -run` programs that use stdio/stdlib/string/unistd.  It talks to the
 * kernel through the same x86-64 Linux syscall ABI as the host-built static
 * glibc programs; no host headers or shared objects are used.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef unsigned long uptr;

enum {
    SYS_read       = 0,
    SYS_write      = 1,
    SYS_close      = 3,
    SYS_brk        = 12,
    SYS_exit_group = 231,
};

static long sys1(long number, long arg1) {
    long result;
    __asm__ __volatile__("syscall"
                         : "=a"(result)
                         : "a"(number), "D"(arg1)
                         : "rcx", "r11", "memory");
    return result;
}

static long sys3(long number, long arg1, long arg2, long arg3) {
    long result;
    __asm__ __volatile__("syscall"
                         : "=a"(result)
                         : "a"(number), "D"(arg1), "S"(arg2), "d"(arg3)
                         : "rcx", "r11", "memory");
    return result;
}

ssize_t read(int fd, void* buffer, size_t count) {
    return (ssize_t)sys3(SYS_read, fd, (long)(uptr)buffer, (long)count);
}

ssize_t write(int fd, const void* buffer, size_t count) {
    return (ssize_t)sys3(SYS_write, fd, (long)(uptr)buffer, (long)count);
}

int close(int fd) {
    return (int)sys1(SYS_close, fd);
}

static int write_all(FILE* stream, const char* text, size_t length);

void _exit(int status) {
    sys1(SYS_exit_group, status);
    for (;;) {
    }
}

/* stdio ------------------------------------------------------------------ */

struct _IO_FILE {
    int fd;
};

static struct _IO_FILE stdin_file  = {0};
static struct _IO_FILE stdout_file = {1};
static struct _IO_FILE stderr_file = {2};

FILE* stdin  = &stdin_file;
FILE* stdout = &stdout_file;
FILE* stderr = &stderr_file;

int fflush(FILE* stream) {
    (void)stream;
    return 0;
}

int fputc(int character, FILE* stream) {
    char byte = (char)character;
    if (write_all(stream, &byte, 1) < 0) return -1;
    return character;
}

int fputs(const char* text, FILE* stream) {
    if (write_all(stream, text, strlen(text)) < 0) return -1;
    return 0;
}

int puts(const char* text) {
    if (write_all(stdout, text, strlen(text)) < 0) return -1;
    if (write_all(stdout, "\n", 1) < 0) return -1;
    return 0;
}

static int write_all(FILE* stream, const char* text, size_t length) {
    size_t done = 0;
    while (done < length) {
        ssize_t count = write(stream->fd, text + done, length - done);
        if (count <= 0) return -1;
        done += (size_t)count;
    }
    return (int)done;
}

static size_t format_unsigned(char* output, unsigned long value,
                              unsigned base, int uppercase) {
    static const char lower[] = "0123456789abcdef";
    static const char upper[] = "0123456789ABCDEF";
    const char* digits = uppercase ? upper : lower;
    char reversed[32];
    size_t length = 0;
    size_t i;

    if (value == 0) {
        reversed[length++] = '0';
    }
    while (value != 0) {
        reversed[length++] = digits[value % base];
        value /= base;
    }
    for (i = 0; i < length; ++i) output[i] = reversed[length - 1 - i];
    return length;
}

static size_t format_signed(char* output, long value) {
    size_t prefix = 0;
    if (value < 0) {
        output[0] = '-';
        prefix = 1;
        value = -value;
    }
    return prefix + format_unsigned(output + prefix,
                                    (unsigned long)value, 10, 0);
}

static size_t format_pointer(char* output, void* pointer) {
    output[0] = '0';
    output[1] = 'x';
    return 2 + format_unsigned(output + 2,
                               (unsigned long)(uptr)pointer, 16, 0);
}

static int format_write(FILE* stream, const char* format, va_list args) {
    int total = 0;

    while (*format != '\0') {
        char buffer[40];
        const char* text = buffer;
        size_t length = 0;
        int is_long = 0;
        char spec;

        if (*format != '%') {
            char byte = *format++;
            if (write_all(stream, &byte, 1) < 0) return -1;
            ++total;
            continue;
        }

        ++format;
        if (*format == '\0') break;
        if (*format == '%') {
            if (write_all(stream, "%", 1) < 0) return -1;
            ++total;
            ++format;
            continue;
        }
        if (*format == 'l') {
            is_long = 1;
            ++format;
        }
        spec = *format++;

        switch (spec) {
        case 's': {
            const char* value = va_arg(args, const char*);
            if (value == NULL) value = "(null)";
            text = value;
            length = strlen(value);
            break;
        }
        case 'c':
            buffer[0] = (char)va_arg(args, int);
            length = 1;
            break;
        case 'd':
            length = format_signed(
                buffer, is_long ? va_arg(args, long) : va_arg(args, int));
            break;
        case 'u':
            length = format_unsigned(
                buffer,
                is_long ? va_arg(args, unsigned long)
                        : va_arg(args, unsigned int),
                10, 0);
            break;
        case 'x':
            length = format_unsigned(
                buffer,
                is_long ? va_arg(args, unsigned long)
                        : va_arg(args, unsigned int),
                16, 0);
            break;
        case 'X':
            length = format_unsigned(
                buffer,
                is_long ? va_arg(args, unsigned long)
                        : va_arg(args, unsigned int),
                16, 1);
            break;
        case 'p':
            length = format_pointer(buffer, va_arg(args, void*));
            break;
        default:
            buffer[0] = '%';
            buffer[1] = spec;
            length = 2;
            break;
        }

        if (write_all(stream, text, length) < 0) return -1;
        total += (int)length;
    }
    return total;
}

int printf(const char* format, ...) {
    va_list args;
    int result;
    va_start(args, format);
    result = format_write(stdout, format, args);
    va_end(args);
    return result;
}

int fprintf(FILE* stream, const char* format, ...) {
    va_list args;
    int result;
    va_start(args, format);
    result = format_write(stream, format, args);
    va_end(args);
    return result;
}

/* malloc ----------------------------------------------------------------- */

struct alloc_header {
    size_t size;
    size_t magic;
};

#define ALLOC_MAGIC ((size_t)0x574b4e55)

static char* heap_end;

static void* grow_heap(size_t size) {
    uptr aligned;
    uptr next;

    if (heap_end == NULL) {
        long current = sys1(SYS_brk, 0);
        if (current < 0) return (void*)-1;
        heap_end = (char*)current;
    }

    aligned = ((uptr)heap_end + 15) & ~(uptr)15;
    next = aligned + size;
    if (next < aligned) return (void*)-1;
    if (sys1(SYS_brk, (long)next) != (long)next) return (void*)-1;
    heap_end = (char*)next;
    return (void*)aligned;
}

void* malloc(size_t size) {
    struct alloc_header* header;
    void* base;

    if (size == 0) size = 1;
    size = (size + 15) & ~(size_t)15;
    base = grow_heap(size + sizeof(struct alloc_header));
    if (base == (void*)-1) return NULL;

    header = (struct alloc_header*)base;
    header->size = size;
    header->magic = ALLOC_MAGIC;
    return (void*)(header + 1);
}

void* calloc(size_t count, size_t size) {
    size_t total = count * size;
    void* pointer = malloc(total);
    if (pointer != NULL) memset(pointer, 0, total);
    return pointer;
}

void* realloc(void* pointer, size_t size) {
    struct alloc_header* header;
    size_t old_size;
    void* fresh;

    if (pointer == NULL) return malloc(size);
    if (size == 0) {
        free(pointer);
        return NULL;
    }

    header = (struct alloc_header*)pointer - 1;
    old_size = header->magic == ALLOC_MAGIC ? header->size : size;
    fresh = malloc(size);
    if (fresh == NULL) return NULL;
    memcpy(fresh, pointer, old_size < size ? old_size : size);
    return fresh;
}

void free(void* pointer) {
    (void)pointer; /* bump allocator: no reuse, so nothing to release yet */
}

/* string ----------------------------------------------------------------- */

size_t strlen(const char* text) {
    size_t length = 0;
    while (text[length] != '\0') ++length;
    return length;
}

void* memcpy(void* destination, const void* source, size_t count) {
    unsigned char* out = (unsigned char*)destination;
    const unsigned char* in = (const unsigned char*)source;
    size_t i;
    for (i = 0; i < count; ++i) out[i] = in[i];
    return destination;
}

void* memset(void* destination, int value, size_t count) {
    unsigned char* out = (unsigned char*)destination;
    size_t i;
    for (i = 0; i < count; ++i) out[i] = (unsigned char)value;
    return destination;
}

int memcmp(const void* left, const void* right, size_t count) {
    const unsigned char* a = (const unsigned char*)left;
    const unsigned char* b = (const unsigned char*)right;
    size_t i;
    for (i = 0; i < count; ++i) {
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    }
    return 0;
}

int strcmp(const char* left, const char* right) {
    while (*left != '\0' && *left == *right) {
        ++left;
        ++right;
    }
    return (int)(unsigned char)*left - (int)(unsigned char)*right;
}

char* strcpy(char* destination, const char* source) {
    char* out = destination;
    while ((*out++ = *source++) != '\0') {
    }
    return destination;
}

/* stdlib ----------------------------------------------------------------- */

static int digit_value(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

long strtol(const char* text, char** end, int base) {
    unsigned long value = 0;
    int negative = 0;
    int digit;

    while (*text == ' ' || *text == '\t' || *text == '\n' ||
           *text == '\r' || *text == '\f' || *text == '\v') {
        ++text;
    }
    if (*text == '-' || *text == '+') {
        negative = *text == '-';
        ++text;
    }
    if (base == 0) {
        base = 10;
        if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
            base = 16;
            text += 2;
        }
    }
    while ((digit = digit_value(*text)) >= 0 && digit < base) {
        value = value * (unsigned long)base + (unsigned long)digit;
        ++text;
    }
    if (end != NULL) *end = (char*)text;
    return negative ? -(long)value : (long)value;
}
