/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Verify that the in-guest GNU as produced a valid x86-64 ELF object. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MAX_OBJECT (1u << 20)

static unsigned char object[MAX_OBJECT];

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i)
        v = (v << 8) | p[i];
    return v;
}

static int named(const unsigned char *strtab, uint64_t size, uint32_t off,
                 const char *name)
{
    size_t len = strlen(name);
    if (off >= size || size - off <= len)
        return 0;
    return memcmp(strtab + off, name, len) == 0 && strtab[off + len] == 0;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/mnt/as-test.o";
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("as-check: cannot open %s\n", path);
        return 1;
    }
    size_t size = fread(object, 1, sizeof(object), f);
    int extra = fgetc(f);
    fclose(f);
    if (extra != EOF || size < 64) {
        printf("as-check: bad object size %zu\n", size);
        return 1;
    }
    if (memcmp(object, "\177ELF", 4) != 0 || object[4] != 2 ||
        object[5] != 1 || object[6] != 1) {
        printf("as-check: not a little-endian ELF64 file\n");
        return 1;
    }
    if (rd16(object + 16) != 1 || rd16(object + 18) != 62) {
        printf("as-check: not an x86-64 relocatable object\n");
        return 1;
    }

    uint64_t shoff = rd64(object + 40);
    unsigned shentsize = rd16(object + 58);
    unsigned shnum = rd16(object + 60);
    unsigned shstrndx = rd16(object + 62);
    if (shentsize != 64 || shnum == 0 || shstrndx >= shnum ||
        shoff > size || (size - shoff) / 64 < shnum) {
        printf("as-check: bad ELF section table\n");
        return 1;
    }

    const unsigned char *sh = object + shoff;
    const unsigned char *strsh = sh + (size_t)shstrndx * shentsize;
    uint64_t stroff = rd64(strsh + 24);
    uint64_t strsize = rd64(strsh + 32);
    if (stroff > size || strsize > size - stroff) {
        printf("as-check: bad section name table\n");
        return 1;
    }
    const unsigned char *strtab = object + stroff;

    for (unsigned i = 0; i < shnum; ++i) {
        const unsigned char *s = sh + (size_t)i * shentsize;
        if (!named(strtab, strsize, rd32(s), ".text"))
            continue;
        uint64_t off = rd64(s + 24);
        uint64_t len = rd64(s + 32);
        static const unsigned char expect[] = {
            0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3
        };
        if (len < sizeof(expect) || off > size || sizeof(expect) > size - off ||
            memcmp(object + off, expect, sizeof(expect)) != 0) {
            printf("as-check: .text does not contain mov $42,%%eax; ret\n");
            return 1;
        }
        printf("AS-CHECK-OK size=%zu text=%llu\n", size,
               (unsigned long long)len);
        return 0;
    }
    printf("as-check: no .text section\n");
    return 1;
}
