/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/*
 * Wnka Terminal Lab / Userspace ABI Test Suite
 * Static PIE glibc / LSSFWO (Linux Sub-System For WnkaOS) test
 *
 * Interactive commands plus `suite` (alias: `bench`) that exercises:
 *   malloc/calloc/realloc/free, memcpy/memmove/memcmp,
 *   fopen/fread/fwrite, stat/fstat, clock_gettime, strtol overflow,
 *   UTF-8 aware count/reverse, and TLS-backed errno.
 */

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define INPUT_SIZE 256
#define SUITE_TMP  "/suite.tmp"

static int g_total;
static int g_passed;

static void suite_begin(void) {
    g_total = 0;
    g_passed = 0;
}

static void report(const char *name, int ok) {
    printf("%s: %s\n", name, ok ? "ok" : "FAIL");
    ++g_total;
    if (ok) ++g_passed;
}

static void suite_end(void) {
    printf("LSSFWO-SUITE %d/%d\n", g_passed, g_total);
    puts(g_passed == g_total && g_total != 0 ? "LSSFWO-SUITE-OK"
                                              : "LSSFWO-SUITE-FAIL");
}

/* --- UTF-8 helpers ------------------------------------------------------- */

static size_t utf8_sequence_length(const unsigned char *p) {
    unsigned char c = p[0];
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

static int utf8_valid_sequence(const unsigned char *p, size_t len) {
    if (len == 1) return p[0] < 0x80;
    for (size_t i = 1; i < len; ++i) {
        if ((p[i] & 0xC0) != 0x80) return 0;
    }
    if (len == 2 && p[0] < 0xC2) return 0;                    /* overlong */
    if (len == 3 && p[0] == 0xE0 && p[1] < 0xA0) return 0;    /* overlong */
    if (len == 3 && p[0] == 0xED && p[1] >= 0xA0) return 0;   /* surrogate */
    if (len == 4 && p[0] == 0xF0 && p[1] < 0x90) return 0;    /* overlong */
    if (len == 4 && p[0] == 0xF4 && p[1] >= 0x90) return 0;   /* > U+10FFFF */
    return 1;
}

static size_t utf8_char_count(const char *s) {
    size_t count = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p != 0) {
        size_t len = utf8_sequence_length(p);
        if (!utf8_valid_sequence(p, len)) len = 1;
        p += len;
        ++count;
    }
    return count;
}

/* Reverse complete UTF-8 sequences, never individual bytes. */
static void reverse_text(char *s) {
    size_t starts[INPUT_SIZE + 1];
    size_t count = 0;
    const unsigned char *p = (const unsigned char *)s;

    while (*p != 0) {
        starts[count++] = (size_t)(p - (const unsigned char *)s);
        size_t len = utf8_sequence_length(p);
        if (!utf8_valid_sequence(p, len)) len = 1;
        p += len;
    }
    starts[count] = strlen(s);

    char reversed[INPUT_SIZE + 1];
    size_t pos = 0;
    for (size_t i = count; i > 0; --i) {
        size_t begin = starts[i - 1];
        size_t len = starts[i] - begin;
        memcpy(reversed + pos, s + begin, len);
        pos += len;
    }
    reversed[pos] = '\0';
    memcpy(s, reversed, pos + 1);
}

/* --- Interactive commands ------------------------------------------------ */

static void print_help(void) {
    puts("");
    puts("Commands:");
    puts("  help           Show this help");
    puts("  suite / bench  Run the full userspace ABI test suite");
    puts("  alloc          malloc/calloc/realloc/free checks");
    puts("  mem            memcpy/memmove/memcmp checks");
    puts("  stdio          fopen/fread/fwrite checks");
    puts("  stat           stat/fstat checks");
    puts("  clock          clock_gettime timing check");
    puts("  overflow       strtol overflow check");
    puts("  unicode        UTF-8 byte/character count and reverse");
    puts("  upper TEXT     Convert to uppercase (ASCII)");
    puts("  lower TEXT     Convert to lowercase (ASCII)");
    puts("  reverse TEXT   Reverse UTF-8 characters");
    puts("  count TEXT     Count bytes, characters and words");
    puts("  hex TEXT       Show hexadecimal bytes");
    puts("  number TEXT    Parse a signed integer");
    puts("  errno          Test errno / TLS (single thread)");
    puts("  exit           Exit the program");
    puts("");
}

static char *skip_spaces(char *s) {
    while (*s && isspace((unsigned char)*s))
        ++s;
    return s;
}

static void convert_case(char *s, int upper) {
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        *s = (char)(upper ? toupper(c) : tolower(c));
    }
}

static void count_text(const char *s) {
    size_t bytes = strlen(s);
    size_t chars = utf8_char_count(s);
    size_t words = 0;
    int inside_word = 0;

    for (; *s; ++s) {
        if (isspace((unsigned char)*s)) {
            inside_word = 0;
        } else if (!inside_word) {
            ++words;
            inside_word = 1;
        }
    }

    printf("Bytes:      %zu\n", bytes);
    printf("Characters: %zu\n", chars);
    printf("Words:      %zu\n", words);
}

static void hex_dump(const char *s) {
    printf("HEX: ");
    for (size_t i = 0; s[i]; ++i)
        printf("%02X ", (unsigned char)s[i]);
    puts("");
}

static void parse_number(const char *s) {
    char *end = NULL;

    errno = 0;
    long value = strtol(s, &end, 0);
    if (s == end) {
        puts("Error: no number found");
        return;
    }
    if (errno == ERANGE) {
        puts("Error: number out of range");
        return;
    }

    printf("Decimal: %ld\n", value);
    printf("Hex:     0x%lX\n", (unsigned long)value);
    end = skip_spaces(end);
    if (*end)
        printf("Remaining: %s\n", end);
}

/* --- ABI benchmark checks ------------------------------------------------ */

static void test_alloc_sizes(void) {
    static const size_t sizes[] = {
        1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 4096, 16384, 65536
    };
    int ok = 1;

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        size_t size = sizes[i];
        unsigned char *p = (unsigned char *)malloc(size);
        if (p == NULL) {
            ok = 0;
            break;
        }
        for (size_t j = 0; j < size; ++j)
            p[j] = (unsigned char)(j ^ size);
        for (size_t j = 0; j < size; ++j) {
            if (p[j] != (unsigned char)(j ^ size)) {
                ok = 0;
                break;
            }
        }
        free(p);
    }
    printf("malloc sizes checked: %zu\n", sizeof(sizes) / sizeof(sizes[0]));
    report("malloc-sizes", ok);
}

static void test_alloc_zero(void) {
    int ok = 1;
    unsigned int *p = (unsigned int *)calloc(32, sizeof(*p));

    if (p == NULL) {
        ok = 0;
    } else {
        for (size_t i = 0; i < 32; ++i) {
            if (p[i] != 0) ok = 0;
            p[i] = (unsigned int)i;
        }
        unsigned int *q = (unsigned int *)realloc(p, 64 * sizeof(*q));
        if (q == NULL) {
            ok = 0;
        } else {
            p = q;
            for (size_t i = 0; i < 32; ++i) {
                if (p[i] != (unsigned int)i) ok = 0;
            }
        }
        free(p);
    }
    report("calloc-realloc-free", ok);
}

static void test_mem(void) {
    unsigned char src[128];
    unsigned char dst[160];
    int ok = 1;

    for (size_t i = 0; i < sizeof(src); ++i)
        src[i] = (unsigned char)(i + 1);
    memset(dst, 0xA5, sizeof(dst));

    memcpy(dst, src, sizeof(src));
    if (memcmp(dst, src, sizeof(src)) != 0) ok = 0;

    memmove(dst + 16, dst, sizeof(src));
    if (memcmp(dst + 16, src, sizeof(src)) != 0) ok = 0;

    report("memcpy-memmove-memcmp", ok);
}

static void test_stdio(void) {
    FILE *in = fopen("/README.txt", "rb");
    unsigned char buf[64];
    size_t n = in != NULL ? fread(buf, 1, sizeof(buf), in) : 0;
    int ok = in != NULL && n != 0;

    if (in != NULL) fclose(in);
    if (ok) {
        ok = fwrite(buf, 1, n, stdout) == n;
        fflush(stdout);
    }
    report("fopen-fread-fwrite", ok);

    FILE *out = fopen(SUITE_TMP, "wb");
    static const char text[] = "wnka-suite-io";
    ok = out != NULL;
    if (ok) {
        ok = fwrite(text, 1, sizeof(text) - 1, out) == sizeof(text) - 1;
        fclose(out);
    }

    FILE *check = ok ? fopen(SUITE_TMP, "rb") : NULL;
    char readback[32] = {0};
    size_t got = check != NULL ? fread(readback, 1, sizeof(readback) - 1, check) : 0;
    if (check != NULL) fclose(check);
    ok = ok && got == sizeof(text) - 1 && memcmp(readback, text, got) == 0;
    remove(SUITE_TMP);
    report("fopen-write-readback", ok);
}

static void test_stat(void) {
    struct stat path_stat;
    struct stat fd_stat;
    int ok = stat("/README.txt", &path_stat) == 0;
    FILE *f = ok ? fopen("/README.txt", "rb") : NULL;

    if (f != NULL) {
        ok = fstat(fileno(f), &fd_stat) == 0 &&
             fd_stat.st_size == path_stat.st_size;
        fclose(f);
    } else {
        ok = 0;
    }
    report("stat-fstat", ok);
}

static void spin(void) {
    volatile unsigned long sink = 0;
    for (unsigned long i = 0; i < 5000000UL; ++i)
        sink += i;
    (void)sink;
}

static void test_clock(void) {
    struct timespec before;
    struct timespec after;
    long long ns = 0;
    int ok = clock_gettime(CLOCK_MONOTONIC, &before) == 0;

    for (int attempt = 0; ok && attempt < 4 && ns == 0; ++attempt) {
        spin();
        if (clock_gettime(CLOCK_MONOTONIC, &after) != 0) {
            ok = 0;
            break;
        }
        ns = (long long)(after.tv_sec - before.tv_sec) * 1000000000LL +
             (long long)after.tv_nsec - (long long)before.tv_nsec;
    }
    if (ns < 0) ok = 0;
    printf("clock delta: %lld ns\n", ns);
    report("clock_gettime", ok && ns > 0);
}

static void test_strtol(void) {
    char *end = NULL;
    errno = 0;
    long overflow = strtol("9223372036854775808", &end, 10);
    int ok = overflow == LONG_MAX && errno == ERANGE && end != NULL;

    errno = 0;
    long value = strtol("  -42xyz", &end, 10);
    ok = ok && value == -42 && end != NULL && *end == 'x';
    errno = 0;
    report("strtol-overflow", ok);
}

static void test_unicode(void) {
    char text[] = "Привет";
    size_t bytes = strlen(text);
    size_t chars = utf8_char_count(text);

    reverse_text(text);
    printf("unicode: %zu bytes, %zu chars -> %s\n", bytes, chars, text);
    report("utf8-reverse", bytes == 12 && chars == 6 &&
                           strcmp(text, "тевирП") == 0);
}

static void test_errno(void) {
    errno = EDOM;
    int first = errno;
    errno = ERANGE;
    int second = errno;

    printf("errno first:  %d\n", first);
    printf("errno second: %d\n", second);
    puts("note: TLS is verified in one thread; clone is still deferred");
    report("errno-tls", first == EDOM && second == ERANGE);
}

static void run_suite(void) {
    suite_begin();
    test_alloc_sizes();
    test_alloc_zero();
    test_mem();
    test_stdio();
    test_stat();
    test_clock();
    test_strtol();
    test_unicode();
    test_errno();
    suite_end();
}

static void execute(char *line) {
    char *command = skip_spaces(line);
    if (!*command) return;

    char *argument = command;
    while (*argument && !isspace((unsigned char)*argument))
        ++argument;
    if (*argument) {
        *argument++ = '\0';
        argument = skip_spaces(argument);
    }

    if (!strcmp(command, "help")) {
        print_help();
    } else if (!strcmp(command, "suite") || !strcmp(command, "bench")) {
        run_suite();
    } else if (!strcmp(command, "alloc")) {
        test_alloc_sizes();
        test_alloc_zero();
    } else if (!strcmp(command, "mem")) {
        test_mem();
    } else if (!strcmp(command, "stdio")) {
        test_stdio();
    } else if (!strcmp(command, "stat")) {
        test_stat();
    } else if (!strcmp(command, "clock")) {
        test_clock();
    } else if (!strcmp(command, "overflow")) {
        test_strtol();
    } else if (!strcmp(command, "unicode")) {
        test_unicode();
    } else if (!strcmp(command, "upper")) {
        convert_case(argument, 1);
        printf("%s\n", argument);
    } else if (!strcmp(command, "lower")) {
        convert_case(argument, 0);
        printf("%s\n", argument);
    } else if (!strcmp(command, "reverse")) {
        reverse_text(argument);
        printf("%s\n", argument);
    } else if (!strcmp(command, "count")) {
        count_text(argument);
    } else if (!strcmp(command, "hex")) {
        hex_dump(argument);
    } else if (!strcmp(command, "number")) {
        parse_number(argument);
    } else if (!strcmp(command, "errno")) {
        test_errno();
    } else if (!strcmp(command, "exit")) {
        exit(0);
    } else {
        printf("Unknown command: %s\n", command);
        puts("Type 'help' for available commands.");
    }
}

int main(void) {
    char line[INPUT_SIZE];

    puts("================================");
    puts("       Wnka Terminal Lab");
    puts("   Userspace ABI Test Suite");
    puts("================================");
    puts("Type 'help' to begin, or 'suite' to run all checks.\n");

    for (;;) {
        printf("wnka> ");
        fflush(stdout);

        if (fgets(line, sizeof(line), stdin) == NULL) {
            puts("\nEOF: shutting down.");
            break;
        }

        size_t len = strlen(line);
        if (len && line[len - 1] == '\n')
            line[len - 1] = '\0';

        execute(line);
    }

    puts("Wnka Terminal Lab finished.");
    return 0;
}
