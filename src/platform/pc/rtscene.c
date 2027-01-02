/* The track comes from the game's own file, which it opened last (tr??.frd), and from its textures (tr??0.qfs) where
 * they have holes. The cars come from the game's memory: their models lie there as in their files. Facts about both
 * files: Denis Auroux's notes and the OpenNFS project. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rtscene.h"
#include "rt.h"
#include "x86.h"

extern char rt_track_file[1024];         /* win_kernel.c */

/* ---- reading ------------------------------------------------------------------------ */
typedef struct Buf { uint8_t *b; size_t n, p; int bad; } Buf;
static int slurp(const char *f, Buf *o) {
    FILE *h = fopen(f, "rb");
    long n;
    memset(o, 0, sizeof *o);
    if (!h) return 0;
    fseek(h, 0, SEEK_END); n = ftell(h); fseek(h, 0, SEEK_SET);
    if (n > 0 && n < (64 << 20) && (o->b = (uint8_t *)malloc((size_t)n)) != NULL) o->n = fread(o->b, 1, (size_t)n, h);
    fclose(h);
    return o->n > 0;
}
static const uint8_t *take(Buf *b, size_t n) {
    static const uint8_t none[64];
    if (b->bad || n > b->n - b->p) { b->bad = 1; return none; }
    b->p += n;
    return b->b + b->p - n;
}
static uint32_t u32(Buf *b) { uint32_t v; memcpy(&v, take(b, 4), 4); return v; }
static uint32_t count(Buf *b) { uint32_t v = u32(b); if (v > 200000) { b->bad = 1; v = 0; } return v; }
static uint16_t r16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t r32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* EA's RefPack */
static uint8_t *unpack(const Buf *in, size_t *size) {
    const uint8_t *b = in->b, *e = in->b + in->n;
    size_t n, k = 0;
    uint8_t *o;
    if (in->n < 10 || (b[0] & 0xFE) != 0x10 || b[1] != 0xFB) return NULL;
    n = (size_t)b[2] << 16 | (size_t)b[3] << 8 | b[4];
    if (!n || !(o = (uint8_t *)malloc(n))) return NULL;
    b += b[0] & 1 ? 8 : 5;
    while (b + 4 <= e || (b < e && *b >= 0xE0)) {
        uint32_t a = b[0], l, m = 0, d = 0;
        int end = 0;
        if (a < 0x80) { l = a & 3; m = (a >> 2 & 7) + 3; d = (a & 0x60) << 3 | b[1]; d++; b += 2; }
        else if (a < 0xC0) { l = b[1] >> 6; m = (a & 0x3F) + 4; d = ((b[1] & 0x3Fu) << 8 | b[2]) + 1; b += 3; }
        else if (a < 0xE0) { l = a & 3; m = ((a & 0xC) << 6 | b[3]) + 5; d = ((a & 0x10) << 12 | (uint32_t)b[1] << 8 | b[2]) + 1; b += 4; }
        else if (a < 0xFC) { l = ((a & 0x1F) + 1) * 4; b++; }
        else { l = a & 3; b++; end = 1; }
        if (l > (size_t)(e - b) || l + m > n - k || (m && d > k + l)) break;
        memcpy(o + k, b, l); k += l; b += l;
        while (m--) { o[k] = o[k - d]; k++; }
        if (end) break;
    }
    if (k != n) { free(o); return NULL; }
    *size = n;
    return o;
}

/* each texture's holes: has[i] 0 not there, 1 solid, 2 with holes, 3 nothing in it */
#define NTEX 1024
static void masks(const char *qfs, uint32_t *mask, uint8_t *has) {
    Buf f;
    uint8_t *s;
    size_t n = 0, i, cnt;
    memset(has, 0, NTEX);
    if (!slurp(qfs, &f)) return;
    s = unpack(&f, &n); free(f.b);
    if (!s || n < 16 || memcmp(s, "SHPI", 4)) { free(s); return; }
    cnt = r32(s + 8);
    for (i = 0; i < cnt && 24 + 8 * i <= n; i++) {
        const uint8_t *e = s + 16 + 8 * i;
        char nm[5] = {(char)e[0], (char)e[1], (char)e[2], (char)e[3], 0};
        const size_t at = r32(e + 4);
        const unsigned long id = strtoul(nm, NULL, 10);
        uint32_t w, h, x, y, full = 0, *m = mask + 128 * id;
        if (e[0] < '0' || e[0] > '9' || id >= NTEX || at + 16 > n) continue;
        w = r16(s + at + 4); h = r16(s + at + 6);
        has[id] = 1;
        if (s[at] != 0x7E || !w || !h || at + 16 + (size_t)w * h * 2 > n) continue;           /* 1555: the top bit */
        memset(m, 0, 512);
        for (y = 0; y < 64; y++) for (x = 0; x < 64; x++) {
            const uint32_t q = r16(s + at + 16 + 2 * ((size_t)(y * h / 64) * w + x * w / 64)) >> 15;
            m[y * 2 + x / 32] |= q << (x & 31); full += q;
        }
        has[id] = full == 4096 ? 1 : full < 8 ? 3 : 2;
    }
    free(s);
}

/* ---- the track ---------------------------------------------------------------------- */
typedef struct Poly { uint16_t v[4], tex; } Poly;
typedef struct Out { float *pos[2]; uint32_t *attr[2]; uint32_t n[2], a[2]; } Out;
typedef struct TexInfo { float c[8]; uint16_t q; uint8_t how, lane; } TexInfo;
typedef struct Late { const uint8_t *poly; uint32_t n; const uint8_t *vert; uint32_t nv; float ref[3]; } Late;     /* textures come last in the file */

static void put(Out *o, int k, const float p[3][3], const float uv[3][2], uint32_t mask) {
    uint32_t i;
    if (o->n[k] == o->a[k]) {
        o->a[k] = o->a[k] ? o->a[k] * 2 : 16384;
        o->pos[k] = (float *)realloc(o->pos[k], (size_t)o->a[k] * 36); o->attr[k] = (uint32_t *)realloc(o->attr[k], (size_t)o->a[k] * 16);
    }
    memcpy(o->pos[k] + 9 * (size_t)o->n[k], p, 36);
    for (i = 0; i < 3; i++) {
        const float u = uv[i][0] < 0 ? 0 : uv[i][0] > 1 ? 1 : uv[i][0], w = uv[i][1] < 0 ? 0 : uv[i][1] > 1 ? 1 : uv[i][1];
        o->attr[k][4 * (size_t)o->n[k] + i] = (uint32_t)(u * 65535.0f) | (uint32_t)(w * 65535.0f) << 16;
    }
    o->attr[k][4 * (size_t)o->n[k] + 3] = mask;
    o->n[k]++;
}

int rtscene_track(const char *frd, const char *qfs, RtMesh *m) {
    Buf f;
    uint32_t nb, i, j, k, nl = 0, al = 0, nt;
    Late *l = NULL;
    const uint8_t **vert; uint32_t *nv, *np;
    uint8_t has[NTEX];
    uint32_t *mask;
    TexInfo *t;
    Out o;
    static const float zero[3];
    memset(m, 0, sizeof *m); memset(&o, 0, sizeof o);
    if (!slurp(frd, &f)) return 0;
    take(&f, 28); nb = u32(&f) + 1;
    if (nb > 500) { free(f.b); return 0; }
    vert = (const uint8_t **)calloc(nb, sizeof *vert); nv = (uint32_t *)calloc(nb, 4); np = (uint32_t *)calloc(nb, 4);
#define LATE(P, N, VT, NV, R) do { if (nl == al) { al = al ? al * 2 : 1024; l = (Late *)realloc(l, al * sizeof *l); } l[nl].poly = (P); l[nl].n = (N); l[nl].vert = (VT); l[nl].nv = (NV); \
        memcpy(l[nl].ref, (R), 12); nl++; } while (0)
    for (i = 0; i < nb && !f.bad; i++) {
        uint32_t c[8];
        take(&f, 60); nv[i] = count(&f); take(&f, 20);
        vert[i] = take(&f, (size_t)nv[i] * 12); take(&f, (size_t)nv[i] * 4); take(&f, 0x12C * 4);
        for (k = 0; k < 8; k++) c[k] = k ? count(&f) : u32(&f);
        np[i] = c[2];
        take(&f, (size_t)c[1] * 8); take(&f, (size_t)c[2] * 8); take(&f, (size_t)c[3] * 12); take(&f, (size_t)c[4] * 20); take(&f, (size_t)c[5] * 20); take(&f, (size_t)c[6] * 16); take(&f, (size_t)c[7] * 16);
    }
    for (i = 0; i < nb && !f.bad; i++) {
        for (k = 0; k < 7; k++) {
            const uint32_t n = count(&f);
            const uint8_t *p;
            if (!n) continue;
            if (count(&f) != n) f.bad = 1;
            p = take(&f, (size_t)n * 14);
            if (k == 4 && !f.bad) LATE(p, n, vert[i], nv[i], zero);         /* the finest of three; 5 and 6 are markings on it */
        }
        for (k = 0; k < 4; k++) {
            if (!count(&f)) continue;
            for (j = count(&f); j && !f.bad; j--) if (u32(&f) == 1) { const uint32_t n = count(&f); const uint8_t *p = take(&f, (size_t)n * 14); if (!f.bad) LATE(p, n, vert[i], nv[i], zero); }
        }
    }
    for (i = 0; i < 4 * nb + 1 && !f.bad; i++)
        for (j = count(&f); j && !f.bad; j--) {
            const uint32_t kind = u32(&f);
            const uint8_t *v, *p;
            float ref[3];
            uint32_t n, q;
            take(&f, 8);
            if (kind == 4) { memcpy(ref, take(&f, 12), 12); take(&f, 4); }
            else if (kind == 3) {        /* it moves: where it starts */
                const uint8_t *key;
                take(&f, 20); n = r16(take(&f, 2)); take(&f, 2); key = take(&f, (size_t)n * 20);
                if (!n || f.bad) { f.bad = 1; break; }
                for (k = 0; k < 3; k++) ref[k] = (float)(int32_t)r32(key + 4 * k) / 65536.0f;
            } else { f.bad = 1; break; }
            n = count(&f); v = take(&f, (size_t)n * 12); take(&f, (size_t)n * 4);
            q = count(&f); p = take(&f, (size_t)q * 14);
            if (!f.bad && kind == 4) LATE(p, q, v, n, ref);
        }
    nt = count(&f);
    t = (TexInfo *)calloc(nt + 1, sizeof *t);
    for (i = 0; i < nt && !f.bad; i++) {
        const uint8_t *p = take(&f, 47);
        memcpy(t[i].c, p + 8, 32); t[i].how = p[40]; t[i].lane = p[44]; t[i].q = r16(p + 45);
    }
    if (f.bad) { free(t); free(l); free(vert); free(nv); free(np); free(f.b); return 0; }
    mask = (uint32_t *)calloc(NTEX, 512);
    masks(qfs, mask, has);
    for (i = 0; i < nl; i++)
        for (j = 0; j < l[i].n; j++) {
            static const int corner[2][3] = {{0, 1, 2}, {0, 2, 3}};
            Poly p;
            const TexInfo *x;
            int a, c, q, kind;
            memcpy(&p, l[i].poly + 14 * (size_t)j, 10);
            if (p.tex >= nt) continue;
            x = &t[p.tex]; kind = x->q < NTEX ? has[x->q] : 1;
            if (kind == 3 || x->lane) continue;
            for (a = 0; a < 2; a++) {
                float P[3][3], uv[3][2];
                int ok = 1;
                for (c = 0; c < 3 && ok; c++) {
                    const int y = corner[a][c];
                    if (p.v[y] >= l[i].nv) { ok = 0; break; }
                    memcpy(P[c], l[i].vert + 12 * (size_t)p.v[y], 12);
                    for (q = 0; q < 3; q++) P[c][q] += l[i].ref[q];
                    uv[c][0] = x->c[2 * y]; uv[c][1] = x->c[2 * y + 1];
                }
                if (!ok || p.v[corner[a][0]] == p.v[corner[a][1]] || p.v[corner[a][1]] == p.v[corner[a][2]] || p.v[corner[a][0]] == p.v[corner[a][2]]) continue;
                put(&o, kind == 2, P, uv, x->q);
            }
        }
    m->nopaque = o.n[0]; m->ntri = o.n[0] + o.n[1]; m->nmask = NTEX; m->mask = mask;
    m->pos = (float *)malloc((size_t)m->ntri * 36 + 36); m->attr = (uint32_t *)malloc((size_t)m->ntri * 16 + 16);
    for (i = 0, k = 0; i < 2; i++) if (o.n[i]) {
        memcpy(m->pos + 9 * (size_t)k, o.pos[i], (size_t)o.n[i] * 36); memcpy(m->attr + 4 * (size_t)k, o.attr[i], (size_t)o.n[i] * 16); k += o.n[i];
    }
    free(o.pos[0]); free(o.pos[1]); free(o.attr[0]); free(o.attr[1]); free(t); free(l); free(vert); free(nv); free(np); free(f.b);
    return m->ntri > 0;
}
void rtscene_free(RtMesh *m) { free(m->pos); free(m->attr); free(m->mask); memset(m, 0, sizeof *m); }

/* ---- the cars ------------------------------------------------------------------------ */
#define RAM(a) ((a) >= 0x400000u && (a) < 0x0F000000u)
#define MODEL 0x1F04u                    /* how long a model's head is */
#define CAR_LIFT 0.146f                  /* the game draws cars this much higher than where they are */

static int part(uint32_t model, const char *name) {
    const uint32_t n = LD32(model + 0xF8u);
    uint32_t i;
    for (i = 0; i < n && i < 64; i++) if (!strncmp((const char *)X86_PTR(model + 0xE04u + 64u * i), name, 64)) return (int)i;
    return -1;
}
static int car_mesh(uint32_t model, RtMesh *m) {
    int k = part(model, "high body");
    uint32_t fv, nv, ft, nt, i, v, t;
    float off[3];
    memset(m, 0, sizeof *m);
    if (k < 0) k = part(model, "medium body");
    if (k < 0) k = part(model, "small body");
    if (k < 0) return 0;
    for (i = 0; i < 3; i++) off[i] = LDF32(model + 0xFCu + 12u * (uint32_t)k + 4u * i);
    fv = LD32(model + 0x3FCu + 4u * (uint32_t)k); nv = LD32(model + 0x4FCu + 4u * (uint32_t)k); ft = LD32(model + 0x5FCu + 4u * (uint32_t)k); nt = LD32(model + 0x6FCu + 4u * (uint32_t)k);
    v = model + MODEL + LD32(model + 0x10u) + 12u * fv; t = model + MODEL + LD32(model + 0x18u) + 56u * ft;
    if (!nt || nt > 5000 || nv > 5000 || !RAM(v) || !RAM(t)) return 0;
    m->pos = (float *)malloc((size_t)nt * 36); m->attr = (uint32_t *)calloc(nt, 16);
    for (i = 0; i < nt; i++) {
        uint32_t c, q;
        for (c = 0; c < 3; c++) {
            const uint32_t x = LD32(t + 56u * i + 4u + 4u * c);
            for (q = 0; q < 3; q++) m->pos[9 * m->ntri + 3 * c + q] = x < nv ? LDF32(v + 12u * x + 4u * q) + off[q] : 0;
        }
        m->ntri++;
    }
    m->nopaque = m->ntri;
    return 1;
}

/* models lie at the same place for other cars in another race: what is in their head tells them apart */
static uint32_t print_of(uint32_t model) {
    uint32_t h = model, i;
    for (i = 0; i < 64; i++) h = (h ^ LD32(model + 4u * i)) * 16777619u;
    return h;
}
#define MESHES 256
static uint32_t g_print[MESHES]; static int g_id[MESHES], g_nmesh = 1;

static RtLight *light(RtScene *s, const float m[12], const float at[3], float r, float g, float b, float range) {
    RtLight *l;
    int i;
    if (s->nlight >= RT_LIGHTS) return NULL;
    l = &s->light[s->nlight++];
    memset(l, 0, sizeof *l);
    for (i = 0; i < 3; i++) l->pos[i] = m[4 * i] * at[0] + m[4 * i + 1] * at[1] + m[4 * i + 2] * at[2] + m[4 * i + 3];
    l->color[0] = r; l->color[1] = g; l->color[2] = b; l->range = range;
    return l;
}

void rtscene_now(RtScene *s, void (*mesh)(int id, RtMesh *m)) {
    static char have[1024];
    static int track;
    const uint32_t cam[2] = {LD32(0x5E10B0u), LD32(0x5E10B4u)}, now = LD32(0x7D3684u);
    const uint32_t players = RAM(cam[1]) ? 2 : 1;
    uint32_t i, k;
    memset(s, 0, sizeof *s);
    if (strcmp(have, rt_track_file)) {
        char q[1100];
        RtMesh m;
        size_t n = strlen(rt_track_file);
        snprintf(have, sizeof have, "%s", rt_track_file);
        memcpy(q, have, n + 1);
        if (n > 4) snprintf(q + n - 4, sizeof q - n + 4, "%s", have[n - 1] == 'D' ? "0.QFS" : "0.qfs");
        if (rtscene_track(have, q, &m)) {
            rt_log("gfx: the track in three dimensions: %u triangles, %u of them with holes", m.ntri, m.ntri - m.nopaque);
            track++; mesh(0, &m);
        } else { rt_log("gfx: %s is not a track that can be read: no ray tracing on it", have); track = 0; }
    }
    s->track = track;
    for (i = 0; i < 3; i++) s->sun[i] = LDF32(0x55D280u + 4u * i);
    { const float l = sqrtf(s->sun[0] * s->sun[0] + s->sun[1] * s->sun[1] + s->sun[2] * s->sun[2]); for (i = 0; i < 3; i++) s->sun[i] = l > 0 ? s->sun[i] / l : i == 1; }
    s->rain = LD32(0x6FD4CCu) != 0;
    for (k = 0; k < 16; k++) {           /* the cars, near ones first would be better: the lights run out */
        const uint32_t c = LD32(0x5EFAC8u + 4u * k), model = RAM(c) ? LD32(c + 0x8A4u) : 0;
        float m[12], d[2] = {0, 0};
        float lamp[2][3];
        uint32_t h, j, n, nlamp = 0;
        int id = -1;
        if (!RAM(c)) break;
        if (!RAM(model) || LD32(model + 0xF8u) > 64u || s->ncar >= RT_CARS) continue;
        for (i = 0; i < 3; i++) {
            for (j = 0; j < 3; j++) m[4 * i + j] = LDF32(c + 0xC0u + 4u * (3u * j + i));
            m[4 * i + 3] = LDF32(c + 0x98u + 4u * i);
            for (j = 0; j < 2; j++) { const float q = RAM(cam[j]) ? m[4 * i + 3] - LDF32(cam[j] + 0x14u + 4u * i) : 1e4f; d[j] += q * q; }
        }
        for (i = 0; i < 3; i++) m[4 * i + 3] += m[4 * i + 1] * CAR_LIFT;
        if (d[0] > 250.0f * 250.0f && d[1] > 250.0f * 250.0f) continue;       /* far from both players */
        h = print_of(model);
        for (i = 1; i < (uint32_t)g_nmesh; i++) if (g_print[i] == h) id = g_id[i];
        if (id < 0 && g_nmesh < MESHES) {
            RtMesh q;
            id = car_mesh(model, &q) ? g_nmesh : 0;
            g_print[g_nmesh] = h; g_id[g_nmesh++] = id;
            if (id) mesh(id, &q);
        }
        if (id <= 0) continue;
        s->car[s->ncar].mesh = id; memcpy(s->car[s->ncar++].m, m, sizeof m);
        /* its lights: where they sit and what they are is in the model */
        n = LD32(model + 0x34u);
        for (i = 0; i < n && i < 16; i++) {
            const char *nm = (const char *)X86_PTR(model + 0xA04u + 64u * i);
            const uint32_t on = LD32(c + 0x660u);
            float at[3];
            RtLight *l;
            for (j = 0; j < 3; j++) at[j] = LDF32(model + 0x38u + 12u * i + 4u * j);
            if (nm[0] == 'H' && on) {
                for (j = 0; j < 3; j++) { lamp[nlamp > 0][j] = at[j]; }
                nlamp++;
            } else if (nm[0] == 'S' && LD8(c + 0x200u) & 0x20 && LD32(c + 0x734u)) {
                const uint32_t rgb = LD32(c + (nm[2] == 'L' ? 0x7A4u : 0x7A8u));
                float f = (float)(now & 31u) / 16.0f, v[3];          /* as the game has its bulbs: one grows as the other fades */
                if (f > 1.0f) f = 2.0f - f;
                if (nm[2] != 'L') f = 1.0f - f;
                for (j = 0; j < 3; j++) { v[j] = (float)(rgb >> (16 - 8 * j) & 255) / 255.0f; v[j] = v[j] * v[j] * v[j]; }        /* the bulbs are pale, their light is not */
                at[1] += 0.12f;
                if (f > 0.03f && (l = light(s, m, at, v[0] * f * 3.0f, v[1] * f * 3.0f, v[2] * f * 3.0f, 60.0f)) != NULL) l->size = 0.25f;
            }
        }
        if (nlamp) {                     /* both headlights as one, which is two lamps wide */
            const uint32_t high = LD32(c + 0x660u) == 2;
            float mid[3], b = high ? 1.15f : 1.0f, ahead = 0;
            RtLight *l;
            for (j = 0; j < 3; j++) mid[j] = nlamp > 1 ? (lamp[0][j] + lamp[1][j]) * 0.5f : lamp[0][j];
            mid[2] += 0.10f;
            if (k >= players) {          /* others: theirs should not take over, least of all from behind, where their shadows would be all there is to see */
                for (j = 0; j < 2; j++) if (RAM(cam[j])) {
                    float q = 0;
                    for (i = 0; i < 3; i++) q += (m[4 * i + 3] - LDF32(cam[j] + 0x14u + 4u * i)) * LDF32(cam[j] + 0x44u + 4u * i);
                    q = (q - 2.0f) / 14.0f; if (q > ahead) ahead = q;
                }
                b *= 0.07f + 0.48f * (ahead > 1.0f ? 1.0f : ahead);
            }
            if ((l = light(s, m, mid, b, b * 0.95f, b * 0.84f, high ? 110.0f : 90.0f)) != NULL) {
                l->spot = 1; l->wide = 0.89f; l->size = 0.12f;
                for (j = 0; j < 3; j++) {
                    l->dir[j] = m[4 * j + 2] - m[4 * j + 1] * 0.025f;        /* ahead, and a little down */
                    if (nlamp > 1) l->side[j] = m[4 * j] * (lamp[1][0] - lamp[0][0]) * 0.5f;
                }
            }
        }
    }
}
