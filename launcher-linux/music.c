/* ThirdGear launcher: the menu music.
 *
 * The game's own tracks are played from the player's game folder: gamedata/audio/pc/<track>.mus holds
 * the song in sections, and <track>.lin (the race tracks; <track>.map for the showcase ones) says in
 * which order they follow each other and where the song goes on after the last. Nothing is converted or
 * copied. The player's own music (MP3, FLAC, OGG, WAV) is the other source. */
#include <SDL3/SDL.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#include "dr_flac.h"
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_STDIO
#include "stb_vorbis.c"
#undef L
#undef C
#undef R

#include "music.h"

typedef struct Song {
    int16_t *pcm; size_t frames, pos;       /* a decoded file, or one section of a game track */
    int rate, ch;
    uint8_t *mus; size_t nmus;              /* a game track */
    uint8_t *lin; int nsec, sec;
} Song;

static SDL_Mutex *m;
static SDL_Thread *thr;
static SDL_AudioStream *out;
static SDL_AtomicInt quit;
static char want[1200], now_name[200];      /* under m */
static int want_kind, want_gen;             /* under m; kind 0 none, 1 a game track, 2 a folder */
static int skip_gen;
static float vol = 0.5f, fade = 0, fade_to = 1, fade_step = 1.0f / 60;

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return p[3] | p[2] << 8 | p[1] << 16 | (uint32_t)p[0] << 24; }

static uint8_t *slurp(const char *path, size_t *n) { return (uint8_t *)SDL_LoadFile(path, n); }

static void song_free(Song *s) {
    free(s->pcm); SDL_free(s->mus); SDL_free(s->lin);
    memset(s, 0, sizeof *s);
}

/* ---- the game's tracks: EA's ADPCM, 28 samples a block, two predictor coefficients ---- */
static int16_t clip(int v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

static int section(Song *s, int k) {
    static const int c1[4] = {0, 240, 460, 392}, c2[4] = {0, 0, -208, -220};
    size_t p = be32(s->lin + 12 + (size_t)s->nsec * 28 + 16u * s->lin[11] + 4u * (size_t)k), end = s->nmus;
    size_t cap = 0;
    s->frames = s->pos = 0;
    while (p + 8 <= end) {
        const uint8_t *b = s->mus + p;
        uint32_t size = le32(b + 4);
        if (size < 8 || p + size > end) break;
        if (!memcmp(b, "SCEl", 4)) break;
        if (!memcmp(b, "SCDl", 4) && size >= 8 + 12) {
            const uint8_t *q = b + 8, *e = b + size;
            uint32_t n = le32(q), i;
            int cur[2], prev[2], c;
            if (n > 1u << 20) return 0;
            cur[0] = (int16_t)(q[4] | q[5] << 8); prev[0] = (int16_t)(q[6] | q[7] << 8);
            cur[1] = (int16_t)(q[8] | q[9] << 8); prev[1] = (int16_t)(q[10] | q[11] << 8);
            q += 12;
            if (s->frames + n > cap) {
                int16_t *t;
                cap = (s->frames + n) * 2;
                t = (int16_t *)realloc(s->pcm, cap * 4);
                if (!t) return 0;
                s->pcm = t;
            }
            for (i = 0; i < n; ) {
                int f[2], sh[2], j;
                if (q + 2 > e) break;
                f[0] = q[0] >> 4 & 3; f[1] = q[0] & 3; sh[0] = 20 - (q[1] >> 4); sh[1] = 20 - (q[1] & 15);
                q += 2;
                for (j = 0; j < 28 && i < n && q < e; j++, i++, q++) {
                    int nib[2] = {(int8_t)(*q & 0xF0) >> 4, (int8_t)(*q << 4) >> 4};
                    for (c = 0; c < 2; c++) {
                        int v = (int)((unsigned)nib[c] << sh[c]);
                        v = clip((v + cur[c] * c1[f[c]] + prev[c] * c2[f[c]] + 0x80) >> 8);
                        prev[c] = cur[c]; cur[c] = v;
                        s->pcm[2 * s->frames + (size_t)c] = (int16_t)v;
                    }
                    s->frames++;
                }
            }
        }
        p += size;
    }
    return s->frames > 0;
}

static int next_section(Song *s) {
    const uint8_t *r = s->lin + 12 + (size_t)s->sec * 28;
    return r[2] && r[6] < s->nsec ? r[6] : s->lin[5];
}

static int open_game(Song *s, const char *base) {
    char p[1300];
    size_t n = 0;
    snprintf(p, sizeof p, "%s.mus", base);
    s->mus = slurp(p, &s->nmus);
    snprintf(p, sizeof p, "%s.lin", base);
    s->lin = slurp(p, &n);
    if (!s->lin) { snprintf(p, sizeof p, "%s.map", base); s->lin = slurp(p, &n); }
    if (!s->mus || !s->lin || n < 12 || memcmp(s->lin, "PFDx", 4)) return 0;
    s->nsec = s->lin[6];
    if (!s->nsec || n < 12 + (size_t)s->nsec * 28 + 16u * s->lin[11] + 4u * (size_t)s->nsec || s->lin[5] >= s->nsec) return 0;
    s->sec = s->lin[5];
    s->rate = 22050; s->ch = 2;
    return section(s, s->sec);
}

/* ---- the player's own files ---- */
static int is_song(const char *n) {
    const char *e = strrchr(n, '.');
    return e && n[0] != '.' && (!strcasecmp(e, ".mp3") || !strcasecmp(e, ".flac") || !strcasecmp(e, ".ogg") || !strcasecmp(e, ".wav"));
}

static int open_file(Song *s, const char *path) {
    size_t n = 0;
    uint8_t *d;
    const char *e = strrchr(path, '.');
    if (!e || !(d = slurp(path, &n))) return 0;
    if (!strcasecmp(e, ".mp3")) {
        drmp3_config c; drmp3_uint64 f = 0;
        drmp3_int16 *q = drmp3_open_memory_and_read_pcm_frames_s16(d, n, &c, &f, NULL);
        if (q) { s->pcm = (int16_t *)malloc(f * c.channels * 2); if (s->pcm) memcpy(s->pcm, q, f * c.channels * 2); drmp3_free(q, NULL); s->frames = f; s->rate = (int)c.sampleRate; s->ch = (int)c.channels; }
    } else if (!strcasecmp(e, ".flac")) {
        unsigned ch = 0, rate = 0; drflac_uint64 f = 0;
        drflac_int16 *q = drflac_open_memory_and_read_pcm_frames_s16(d, n, &ch, &rate, &f, NULL);
        if (q) { s->pcm = (int16_t *)malloc(f * ch * 2); if (s->pcm) memcpy(s->pcm, q, f * ch * 2); drflac_free(q, NULL); s->frames = f; s->rate = (int)rate; s->ch = (int)ch; }
    } else if (!strcasecmp(e, ".ogg")) {
        int ch = 0, rate = 0; short *q = NULL;
        int f = stb_vorbis_decode_memory(d, (int)n, &ch, &rate, &q);
        if (f > 0) { s->pcm = q; s->frames = (size_t)f; s->rate = rate; s->ch = ch; } else free(q);
    } else {
        SDL_AudioSpec sp, to; Uint8 *w = NULL, *c = NULL; Uint32 wn = 0; int cn = 0;
        if (SDL_LoadWAV(path, &sp, &w, &wn)) {
            to = sp; to.format = SDL_AUDIO_S16;
            if (SDL_ConvertAudioSamples(&sp, w, (int)wn, &to, &c, &cn)) {
                s->pcm = (int16_t *)malloc((size_t)cn); if (s->pcm) memcpy(s->pcm, c, (size_t)cn);
                s->frames = (size_t)cn / (2u * (size_t)sp.channels); s->rate = sp.freq; s->ch = sp.channels; SDL_free(c);
            }
            SDL_free(w);
        }
    }
    SDL_free(d);
    return s->pcm && s->frames;
}

/* one song of the folder, not the one just played */
static int open_folder(Song *s, const char *dir, char *last, size_t lastn) {
    char name[256][256], p[1500];
    int n = 0, k, tries;
    struct dirent *e;
    DIR *d = opendir(dir);
    if (!d) return 0;
    while (n < 256 && (e = readdir(d))) if (is_song(e->d_name)) snprintf(name[n++], 256, "%s", e->d_name);
    closedir(d);
    for (tries = 0; n && tries < 8; tries++) {
        k = (int)SDL_rand(n);
        if (n > 1 && !strcmp(name[k], last)) k = (k + 1) % n;
        snprintf(p, sizeof p, "%s/%s", dir, name[k]);
        if (open_file(s, p)) {
            char *x;
            snprintf(last, lastn, "%s", name[k]);
            SDL_LockMutex(m); snprintf(now_name, sizeof now_name, "%s", name[k]); if ((x = strrchr(now_name, '.'))) *x = 0; SDL_UnlockMutex(m);
            return 1;
        }
        song_free(s);
    }
    return 0;
}

static int player(void *arg) {
    Song s = {0};
    char cur[1200] = "", last[256] = "";
    int kind = 0, gen = -1, sk = 0, ok = 0;
    (void)arg;
    while (!SDL_GetAtomicInt(&quit)) {
        int changed;
        SDL_LockMutex(m);
        changed = gen != want_gen || sk != skip_gen;
        gen = want_gen; sk = skip_gen; kind = want_kind;
        if (changed) { snprintf(cur, sizeof cur, "%s", want); now_name[0] = 0; }
        SDL_UnlockMutex(m);
        if (changed) {
            song_free(&s);
            SDL_ClearAudioStream(out);
            ok = kind == 1 ? open_game(&s, cur) : kind == 2 ? open_folder(&s, cur, last, sizeof last) : 0;
            if (ok) { SDL_AudioSpec sp = {SDL_AUDIO_S16, s.ch, s.rate}; SDL_SetAudioStreamFormat(out, &sp, NULL); fade = 0; }
        }
        if (fade != fade_to) fade = fade < fade_to ? SDL_min(fade + fade_step, fade_to) : SDL_max(fade - fade_step, fade_to);
        SDL_SetAudioStreamGain(out, vol * vol * fade);
        while (ok && SDL_GetAudioStreamQueued(out) < s.rate * s.ch * 2 / 2) {      /* half a second ahead */
            size_t n = SDL_min(s.frames - s.pos, 4096);
            SDL_PutAudioStreamData(out, s.pcm + s.pos * (size_t)s.ch, (int)(n * (size_t)s.ch * 2));
            s.pos += n;
            if (s.pos >= s.frames) {
                if (kind == 1) { s.sec = next_section(&s); ok = section(&s, s.sec); }
                else { song_free(&s); ok = open_folder(&s, cur, last, sizeof last); if (ok) { SDL_AudioSpec sp = {SDL_AUDIO_S16, s.ch, s.rate}; SDL_SetAudioStreamFormat(out, &sp, NULL); } }
            }
        }
        SDL_Delay(16);
    }
    song_free(&s);
    return 0;
}

int music_start(void) {
    SDL_AudioSpec sp = {SDL_AUDIO_S16, 2, 22050};
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return 0;
    out = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &sp, NULL, NULL);
    if (!out) return 0;
    SDL_SetAudioStreamGain(out, 0);
    m = SDL_CreateMutex();
    SDL_SetAtomicInt(&quit, 0);
    SDL_ResumeAudioStreamDevice(out);
    thr = SDL_CreateThread(player, "music", NULL);
    return thr != NULL;
}

void music_stop(void) {
    if (thr) { SDL_SetAtomicInt(&quit, 1); SDL_WaitThread(thr, NULL); thr = NULL; }
    if (out) { SDL_DestroyAudioStream(out); out = NULL; }
}

void music_play(int kind, const char *what, const char *title) {
    if (!thr) return;
    SDL_LockMutex(m);
    if (kind != want_kind || strcmp(want, what)) { want_kind = kind; snprintf(want, sizeof want, "%s", what); want_gen++; }
    (void)title;
    SDL_UnlockMutex(m);
}

void music_next(void) { if (thr) { SDL_LockMutex(m); skip_gen++; SDL_UnlockMutex(m); } }
void music_volume(float v) { vol = v; }
/* on 1: fades in over a second; 0: fades out (ms) */
void music_on(int on, int ms) { fade_step = 16.0f / (float)(ms > 16 ? ms : 16); fade_to = on ? 1 : 0; }
int music_silent(void) { return !thr || fade <= 0; }

void music_name(char *o, size_t n) {
    o[0] = 0;
    if (!thr) return;
    SDL_LockMutex(m); snprintf(o, n, "%s", now_name); SDL_UnlockMutex(m);
}

int music_folder_has_songs(const char *dir) {
    struct dirent *e; int r = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    while (!r && (e = readdir(d))) r = is_song(e->d_name);
    closedir(d);
    return r;
}

/* test: writes the first sec seconds of a game track, as played, to a raw s16 stereo file */
int music_dump(const char *base, const char *file, int sec) {
    Song s = {0};
    size_t left = (size_t)sec * 22050;
    FILE *f = fopen(file, "wb");
    if (!f) return 1;
    if (!open_game(&s, base)) { fclose(f); return 2; }
    while (left) {
        size_t n = SDL_min(left, s.frames);
        fwrite(s.pcm, 4, n, f); left -= n;
        s.sec = next_section(&s);
        if (left && !section(&s, s.sec)) break;
    }
    fclose(f); song_free(&s);
    return left != 0;
}
