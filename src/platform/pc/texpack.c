/* Texture packs. A texture is known by its name: 16 digits made from its size and its texels. "Save the game's
 * textures" writes each one that is used as <name>_<w>x<h>.png; a pack is a folder of pictures with those names
 * (what follows the 16 digits is free), in folders inside it as wanted. A picture may have any size up to 4096; it
 * is fitted over the texture's place. Nothing of a pack or of the game is part of this program. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "plat.h"
#include "rt.h"
#include "texpack.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_TGA
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 4096
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb_image.h"
#pragma GCC diagnostic pop

typedef struct { uint64_t name; char *path; } Pic;
static Pic *g_pic; static int g_npic, g_apic;
static char g_save[1100];
static int g_used;
static uint64_t *g_saved; static uint32_t g_nsaved;            /* names written in this run, or found there: an open table */
#define SAVED 32768u

static uint64_t name_of(const uint32_t *p, uint32_t w, uint32_t h) {
    uint64_t a = 0xcbf29ce484222325ull ^ ((uint64_t)w << 32 | h);
    size_t i, n = (size_t)w * h;
    for (i = 0; i < n; i++) { a = (a ^ p[i]) * 0x100000001B3ull; a ^= a >> 29; }
    a = (a ^ a >> 32) * 0xd6e8feb86659fd93ull;
    return a ^ a >> 32;
}

static int name_read(const char *s, uint64_t *name) {
    uint64_t v = 0;
    int i;
    for (i = 0; i < 16; i++) {
        const char c = s[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v << 4 | (uint64_t)d;
    }
    *name = v;
    return 1;
}
static int by_name(const void *a, const void *b) { const uint64_t x = ((const Pic *)a)->name, y = ((const Pic *)b)->name; return x < y ? -1 : x > y; }

static void scan(const char *dir, int deep) {
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char p[1400];
        struct stat st;
        const char *dot = strrchr(e->d_name, '.');
        uint64_t n;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { if (deep < 6) scan(p, deep + 1); continue; }
        if (!dot || (strcasecmp(dot, ".png") && strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg") && strcasecmp(dot, ".tga")) || !name_read(e->d_name, &n)) continue;
        if (g_npic == g_apic) { g_apic = g_apic ? g_apic * 2 : 256; g_pic = (Pic *)realloc(g_pic, (size_t)g_apic * sizeof *g_pic); }
        g_pic[g_npic].name = n; g_pic[g_npic++].path = strdup(p);
    }
    if (d) closedir(d);
}

static int saved_add(uint64_t n) {       /* 1: new */
    uint32_t i = (uint32_t)n & (SAVED - 1);
    if (!n) n = 1;
    if (g_nsaved > SAVED * 3 / 4) return 0;
    for (; g_saved[i]; i = (i + 1) & (SAVED - 1)) if (g_saved[i] == n) return 0;
    g_saved[i] = n; g_nsaved++;
    return 1;
}

void texpack_start(const char *dir, const char *pack, int save) {
    char p[1100];
    if (!dir[0]) return;
    if (pack[0] && !strchr(pack, '/') && pack[0] != '.') {
        snprintf(p, sizeof p, "%s/%s", dir, pack);
        scan(p, 0);
        qsort(g_pic, (size_t)g_npic, sizeof *g_pic, by_name);
        rt_log("textures: pack \"%s\", %d pictures", pack, g_npic);
    }
    if (save) {
        DIR *d;
        struct dirent *e;
        uint64_t n;
        snprintf(g_save, sizeof g_save, "%s/Saved from the game", dir);
        mkdir(dir, 0777); mkdir(g_save, 0777);
        g_saved = (uint64_t *)calloc(SAVED, sizeof *g_saved);
        if ((d = opendir(g_save))) { while ((e = readdir(d))) if (name_read(e->d_name, &n)) saved_add(n); closedir(d); }
        else g_save[0] = 0;
        rt_log("textures: the game's are saved in %s (%u there)", g_save, g_nsaved);
    }
}

/* a plain PNG: the texels as they are, not made smaller */
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t crc(const uint8_t *p, size_t n) {
    static uint32_t t[256];
    uint32_t c, i, k;
    if (!t[1]) for (i = 0; i < 256; i++) { c = i; for (k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1; t[i] = c; }
    for (c = ~0u; n--; p++) c = t[(c ^ *p) & 255] ^ c >> 8;
    return ~c;
}
static void chunk(FILE *f, const char *kind, uint8_t *b, size_t n) {      /* b has 8 bytes of room in front and 4 behind */
    be32(b - 8, (uint32_t)n); memcpy(b - 4, kind, 4); be32(b + n, crc(b - 4, n + 4));
    fwrite(b - 8, 1, n + 12, f);
}
static void png_write(const char *path, const uint32_t *px, uint32_t w, uint32_t h) {
    const size_t row = (size_t)w * 4 + 1, raw = row * h;
    uint8_t *b = (uint8_t *)malloc(raw + raw / 65535 * 5 + 64), *o = b + 8, *z;
    FILE *f = fopen(path, "wb");
    size_t at = 0;
    uint32_t a = 1, c = 0, x, y;
    if (!f || !b) { if (f) fclose(f); free(b); return; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    be32(o, w); be32(o + 4, h); o[8] = 8; o[9] = 6; o[10] = o[11] = o[12] = 0;
    chunk(f, "IHDR", o, 13);
    z = o; *z++ = 0x78; *z++ = 1;
    for (y = 0; y < h; y++)
        for (x = 0; x < row; x++, at++) {
            const uint32_t v = x ? px[(size_t)y * w + (x - 1) / 4] : 0, k = (x - 1) & 3;
            const uint8_t byte = (uint8_t)(!x ? 0 : k == 3 ? v >> 24 : v >> (16 - 8 * k));
            if (at % 65535 == 0) { const size_t left = raw - at, n = left > 65535 ? 65535 : left; *z++ = left <= 65535; *z++ = (uint8_t)n; *z++ = (uint8_t)(n >> 8); *z++ = (uint8_t)~n; *z++ = (uint8_t)(~n >> 8); }
            *z++ = byte; a = (a + byte) % 65521u; c = (c + a) % 65521u;
        }
    be32(z, c << 16 | a); z += 4;
    chunk(f, "IDAT", o, (size_t)(z - o));
    chunk(f, "IEND", o, 0);
    fclose(f); free(b);
}

uint32_t *texpack_find(const uint32_t *argb, uint32_t w, uint32_t h, uint32_t *nw, uint32_t *nh) {
    uint64_t name;
    int lo = 0, hi = g_npic, x, y, n;
    uint8_t *im;
    if ((!g_npic && !g_save[0]) || !w || !h) return NULL;
    name = name_of(argb, w, h);
    if (g_save[0] && saved_add(name)) {
        char p[1200];
        snprintf(p, sizeof p, "%s/%016llx_%ux%u.png", g_save, (unsigned long long)name, w, h);
        png_write(p, argb, w, h);
    }
    while (lo < hi) { const int m = (lo + hi) / 2; if (g_pic[m].name < name) lo = m + 1; else hi = m; }
    if (lo >= g_npic || g_pic[lo].name != name || !g_pic[lo].path) return NULL;
    if (!(im = stbi_load(g_pic[lo].path, &x, &y, &n, 4))) {
        rt_log("textures: %s: %s", g_pic[lo].path, stbi_failure_reason());
        g_pic[lo].path = NULL;
        return NULL;
    }
    for (n = 0; n < x * y; n++) { uint8_t *p = im + (size_t)n * 4; ((uint32_t *)(void *)im)[n] = (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]; }
    if (!g_used++) rt_log("textures: the pack is in use");
    *nw = (uint32_t)x; *nh = (uint32_t)y;
    return (uint32_t *)(void *)im;
}

uint32_t *texpack_half(const uint32_t *s, uint32_t w, uint32_t h) {
    const uint32_t a = w > 1 ? w / 2 : 1, b = h > 1 ? h / 2 : 1;
    uint32_t *o = (uint32_t *)malloc((size_t)a * b * 4), x, y, k;
    for (y = 0; y < b; y++)
        for (x = 0; x < a; x++) {
            uint32_t sum[3] = {0, 0, 0}, flat[3] = {0, 0, 0}, al = 0;
            for (k = 0; k < 4; k++) {
                const uint32_t sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1), v = s[(size_t)(sy < h ? sy : h - 1) * w + (sx < w ? sx : w - 1)], t = v >> 24;
                const uint32_t c[3] = {v >> 16 & 255, v >> 8 & 255, v & 255};
                int i;
                for (i = 0; i < 3; i++) { sum[i] += c[i] * t; flat[i] += c[i]; }
                al += t;
            }
            /* what cannot be seen has no say in the colour: no dark edges around leaves */
            o[(size_t)y * a + x] = (al + 2) / 4 << 24 | (al ? (sum[0] + al / 2) / al : flat[0] / 4) << 16 | (al ? (sum[1] + al / 2) / al : flat[1] / 4) << 8 | (al ? (sum[2] + al / 2) / al : flat[2] / 4);
        }
    return o;
}
