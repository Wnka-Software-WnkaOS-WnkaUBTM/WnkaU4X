/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include "../stb_image.h"
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <input.png> <output.bgra>\n", argv[0]);
        return 1;
    }
    FILE* f = fopen(argv[1], "rb");
    if (!f) { perror("open input"); return 1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char* buf = (unsigned char*)malloc((size_t)sz);
    if (!buf) { fclose(f); fprintf(stderr, "oom\n"); return 1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(buf); fprintf(stderr, "read\n"); return 1; }
    fclose(f);

    int w=0,h=0,n=0;
    unsigned char* img = stbi_load_from_memory(buf, (int)sz, &w, &h, &n, 4);
    free(buf);
    if (!img) { fprintf(stderr, "decode failed: %s\n", stbi_failure_reason()); return 1; }

    FILE* out = fopen(argv[2], "wb");
    if (!out) { perror("open output"); stbi_image_free(img); return 1; }
    const uint32_t magic = 0x31505342u; /* 'BSP1' */
    const uint32_t W = (uint32_t)w;
    const uint32_t H = (uint32_t)h;
    fwrite(&magic, 4, 1, out);
    fwrite(&W, 4, 1, out);
    fwrite(&H, 4, 1, out);
    /* convert RGBA to BGRA */
    for (int i = 0; i < w*h; ++i) {
        unsigned char r = img[i*4+0];
        unsigned char g = img[i*4+1];
        unsigned char b = img[i*4+2];
        unsigned char a = img[i*4+3];
        unsigned char px[4] = { b, g, r, a };
        fwrite(px, 4, 1, out);
    }
    fclose(out);
    stbi_image_free(img);
    printf("bootsplash: %dx%d -> %s\n", w, h, argv[2]);
    return 0;
}
