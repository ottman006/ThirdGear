/* ThirdGear launcher: text and shapes on SDL's renderer. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"
#include "ui.h"

SDL_Renderer *ren;
float S = 1, LW = 1280, LH = 720;

static stbtt_fontinfo font[F_COUNT];
typedef struct { int used, font, px, cp; SDL_Texture *t; float adv, ox, oy, w, h; } Glyph;
#define NG 4096
static Glyph glyphs[NG];

int ui_init(const char *assets) {
    static const char *const file[F_COUNT] = {"BarlowCondensed-ExtraBold.ttf", "BarlowCondensed-SemiBold.ttf", "Barlow-Medium.ttf", "Barlow-SemiBold.ttf"};
    char p[1200];
    int i;
    for (i = 0; i < F_COUNT; i++) {
        unsigned char *d;
        snprintf(p, sizeof p, "%s/%s", assets, file[i]);
        d = (unsigned char *)SDL_LoadFile(p, NULL);
        if (!d || !stbtt_InitFont(&font[i], d, 0)) return 0;
    }
    return 1;
}

void ui_reset(void) {
    int i;
    for (i = 0; i < NG; i++) if (glyphs[i].t) SDL_DestroyTexture(glyphs[i].t);
    memset(glyphs, 0, sizeof glyphs);
}

static Glyph *glyph(int f, int px, int cp) {
    unsigned h = ((unsigned)cp * 2654435761u ^ (unsigned)px * 40503u ^ (unsigned)f * 977u) % NG, n;
    Glyph *g;
    int w, hh, x, y, adv, lsb, i;
    float k;
    unsigned char *b;
    for (n = 0; n < NG; n++, h = (h + 1) % NG) {
        g = &glyphs[h];
        if (!g->used) break;
        if (g->font == f && g->px == px && g->cp == cp) return g;
    }
    if (n > NG / 2) { ui_reset(); return glyph(f, px, cp); }
    g = &glyphs[h];
    g->used = 1; g->font = f; g->px = px; g->cp = cp;
    k = stbtt_ScaleForMappingEmToPixels(&font[f], (float)px);
    stbtt_GetCodepointHMetrics(&font[f], cp, &adv, &lsb);
    g->adv = (float)adv * k;
    b = stbtt_GetCodepointBitmap(&font[f], k, k, cp, &w, &hh, &x, &y);
    if (b && w && hh) {
        Uint32 *q = (Uint32 *)malloc((size_t)w * (size_t)hh * 4);
        for (i = 0; i < w * hh; i++) q[i] = 0x00FFFFFFu | (Uint32)b[i] << 24;
        g->t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, hh);
        SDL_UpdateTexture(g->t, NULL, q, w * 4);
        SDL_SetTextureBlendMode(g->t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(g->t, SDL_SCALEMODE_NEAREST);
        g->w = (float)w; g->h = (float)hh; g->ox = (float)x; g->oy = (float)y;
        free(q);
    }
    stbtt_FreeBitmap(b, NULL);
    return g;
}

static int px_of(float size) { int p = (int)(size * S + .5f); return p < 6 ? 6 : p; }

float text_w(int f, float size, const char *s) {
    float w = 0;
    Uint32 c;
    while ((c = SDL_StepUTF8(&s, NULL))) w += glyph(f, px_of(size), (int)c)->adv;
    return w / S;
}

float text(int f, float size, float x, float y, Uint32 col, const char *s) {
    int px = px_of(size), asc, desc, gap;
    float X = x * S, Y, k = stbtt_ScaleForMappingEmToPixels(&font[f], (float)px), lh;
    Uint32 c;
    stbtt_GetFontVMetrics(&font[f], &asc, &desc, &gap);
    lh = (float)(asc - desc) * k;
    Y = floorf(y * S + (float)asc * k + ((float)px * 1.2f - lh) / 2 + .5f);
    while ((c = SDL_StepUTF8(&s, NULL))) {
        Glyph *g = glyph(f, px, (int)c);
        if (g->t) {
            SDL_FRect r = {floorf(X + .5f) + g->ox, Y + g->oy, g->w, g->h};
            SDL_SetTextureColorMod(g->t, (Uint8)(col >> 24), (Uint8)(col >> 16), (Uint8)(col >> 8));
            SDL_SetTextureAlphaMod(g->t, (Uint8)col);
            SDL_RenderTexture(ren, g->t, NULL, &r);
        }
        X += g->adv;
    }
    return X / S - x;
}
float text_r(int f, float size, float x, float y, Uint32 c, const char *s) { float w = text_w(f, size, s); text(f, size, x - w, y, c, s); return w; }
float text_c(int f, float size, float x, float y, Uint32 c, const char *s) { float w = text_w(f, size, s); text(f, size, x - w / 2, y, c, s); return w; }

float text_wrap(int f, float size, float x, float y, float w, Uint32 c, const char *s) {
    char l[600] = "";
    size_t n = 0, last = 0;
    float y0 = y, lh = size * 1.4f;
    while (1) {
        if (!*s || *s == '\n') {
            if (c & 0xFF) text(f, size, x, y, c, l);
            y += lh;
            if (!*s) break;
            s++; n = last = 0; l[0] = 0;
            continue;
        }
        if (*s == ' ') last = n;
        if (n < sizeof l - 1) { l[n++] = *s++; l[n] = 0; }
        else s++;
        if (((unsigned char)*s & 0xC0) != 0x80 && last && text_w(f, size, l) > w) {
            char t[600];
            snprintf(t, sizeof t, "%s", l + last + 1);
            l[last] = 0;
            if (c & 0xFF) text(f, size, x, y, c, l);
            y += lh;
            snprintf(l, sizeof l, "%s", t); n = strlen(l); last = 0;
        }
    }
    return y - y0;
}

float text_cut(int f, float size, float x, float y, float w, Uint32 c, const char *s) {
    char t[1200];
    size_t n;
    if (text_w(f, size, s) <= w) return text(f, size, x, y, c, s);
    snprintf(t, sizeof t - 4, "%s", s);
    n = strlen(t);
    while (n > 1) {
        do n--; while (n && ((unsigned char)t[n] & 0xC0) == 0x80);
        strcpy(t + n, "…");
        if (text_w(f, size, t) <= w) break;
    }
    return text(f, size, x, y, c, t);
}

/* ---- shapes, with edges one pixel soft ---- */
static SDL_FColor fc(Uint32 c, float a) {
    SDL_FColor r = {(float)(c >> 24) / 255, (float)(c >> 16 & 255) / 255, (float)(c >> 8 & 255) / 255, (float)(c & 255) / 255 * a};
    return r;
}
#define SEG 8
static int outline(float x, float y, float w, float h, float r, float grow, SDL_FPoint *p) {
    int i, c, n = 0;
    float cx[4] = {x + w - r, x + r, x + r, x + w - r}, cy[4] = {y + h - r, y + h - r, y + r, y + r};
    for (c = 0; c < 4; c++) for (i = 0; i <= SEG; i++) {
        float a = ((float)c + (float)i / SEG) * 1.5707963f;
        p[n].x = cx[c] + cosf(a) * (r + grow); p[n++].y = cy[c] + sinf(a) * (r + grow);
    }
    return n;
}
#define NP (4 * (SEG + 1))
static void bands(const SDL_FPoint (*p)[NP], const SDL_FColor *c, int k, int fill) {
    SDL_Vertex v[NP * 4 + 1];
    int idx[NP * 3 * 7], n = 0, i, b;
    memset(v, 0, sizeof v);
    for (b = 0; b < k; b++) for (i = 0; i < NP; i++) { v[b * NP + i].position = p[b][i]; v[b * NP + i].color = c[b]; }
    if (fill) for (i = 1; i < NP - 1; i++) { idx[n++] = 0; idx[n++] = i; idx[n++] = i + 1; }
    for (b = 0; b + 1 < k; b++) for (i = 0; i < NP; i++) {
        int j = (i + 1) % NP, A = b * NP, B = A + NP;
        idx[n++] = A + i; idx[n++] = B + i; idx[n++] = B + j; idx[n++] = A + i; idx[n++] = B + j; idx[n++] = A + j;
    }
    SDL_RenderGeometry(ren, NULL, v, k * NP, idx, n);
}
void rrect(float x, float y, float w, float h, float r, Uint32 c) {
    SDL_FPoint p[2][NP];
    SDL_FColor k[2] = {fc(c, 1), fc(c, 0)};
    x *= S; y *= S; w *= S; h *= S; r = SDL_min(r * S, SDL_min(w, h) / 2); if (r < .6f) r = .6f;
    outline(x, y, w, h, r, -.5f, p[0]); outline(x, y, w, h, r, .5f, p[1]);
    bands((const SDL_FPoint (*)[NP])p, k, 2, 1);
}
void rring(float x, float y, float w, float h, float r, float t, Uint32 c) {
    SDL_FPoint p[4][NP];
    SDL_FColor k[4] = {fc(c, 0), fc(c, 1), fc(c, 1), fc(c, 0)};
    x *= S; y *= S; w *= S; h *= S; t *= S; r = SDL_min(r * S, SDL_min(w, h) / 2); if (t < 1) t = 1;
    if (r < t + 1) r = SDL_min(t + 1, SDL_min(w, h) / 2);
    outline(x, y, w, h, r, -t - .5f, p[0]); outline(x, y, w, h, r, -t + .5f, p[1]); outline(x, y, w, h, r, -.5f, p[2]); outline(x, y, w, h, r, .5f, p[3]);
    bands((const SDL_FPoint (*)[NP])p, k, 4, 0);
}
void disc(float cx, float cy, float r, Uint32 c) { rrect(cx - r, cy - r, 2 * r, 2 * r, r, c); }
void tri(float x0, float y0, float x1, float y1, float x2, float y2, Uint32 c) {
    SDL_Vertex v[3];
    memset(v, 0, sizeof v);
    v[0].position.x = x0 * S; v[0].position.y = y0 * S; v[1].position.x = x1 * S; v[1].position.y = y1 * S; v[2].position.x = x2 * S; v[2].position.y = y2 * S;
    v[0].color = v[1].color = v[2].color = fc(c, 1);
    SDL_RenderGeometry(ren, NULL, v, 3, NULL, 0);
    line(x0, y0, x1, y1, .8f, c); line(x1, y1, x2, y2, .8f, c); line(x2, y2, x0, y0, .8f, c);
}
void line(float x0, float y0, float x1, float y1, float t, Uint32 c) {
    float dx = (x1 - x0) * S, dy = (y1 - y0) * S, l = sqrtf(dx * dx + dy * dy), nx, ny, o[4];
    SDL_Vertex v[8];
    int idx[18], n = 0, i;
    if (l < .01f) return;
    nx = -dy / l; ny = dx / l; t = SDL_max(t * S, 1);
    o[0] = -t / 2 - .5f; o[1] = -t / 2 + .5f; o[2] = t / 2 - .5f; o[3] = t / 2 + .5f;
    memset(v, 0, sizeof v);
    for (i = 0; i < 4; i++) {
        v[i].position.x = x0 * S + nx * o[i]; v[i].position.y = y0 * S + ny * o[i];
        v[4 + i].position.x = x1 * S + nx * o[i]; v[4 + i].position.y = y1 * S + ny * o[i];
        v[i].color = v[4 + i].color = fc(c, i == 1 || i == 2 ? 1.0f : 0.0f);
    }
    for (i = 0; i < 3; i++) { idx[n++] = i; idx[n++] = i + 1; idx[n++] = i + 5; idx[n++] = i; idx[n++] = i + 5; idx[n++] = i + 4; }
    SDL_RenderGeometry(ren, NULL, v, 8, idx, n);
}
void shade(float x0, float x1, float a0, float a1) {
    SDL_Vertex v[4];
    static const int idx[6] = {0, 1, 2, 1, 3, 2};
    int i;
    memset(v, 0, sizeof v);
    for (i = 0; i < 4; i++) { v[i].position.x = (i & 1 ? x1 : x0) * S; v[i].position.y = i & 2 ? LH * S : 0; v[i].color.a = i & 1 ? a1 : a0; }
    SDL_RenderGeometry(ren, NULL, v, 4, idx, 6);
}
