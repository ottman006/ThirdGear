/* ThirdGear: the launcher. Finds the player's own copy of the game, sets it up once, keeps the port's
 * options and starts it. Unofficial; not affiliated with EA. MIT licence, see LICENSE. */
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STB_IMAGE_STATIC
#include "stb_image.h"
#include "ui.h"
#include "music.h"
#include "setup.h"
#include "update.h"
#include "meet.h"

#ifndef TG_VERSION
#define TG_VERSION "dev"
#endif
#define VERSION TG_VERSION
#define WHITE 0xFFFFFFFFu
#define SOFT  0xDFE3EEFFu
#define AMBER 0xFFA22EFFu
#define DARK  0x1D0D12FFu
#define RED   0xFF7468FFu
#define GREEN 0x8EE28AFFu
#define PATCH_URL "https://veg.by/en/projects/nfs3/"

enum { S_HOME, S_FIRST, S_BROWSE, S_SETUP, S_FAILED, S_GFX, S_CTRL, S_TEST, S_FOLDER, S_MUSIC, S_START, S_WHERE, S_UPDATE, S_MEET, S_ENTRY, S_CHEATS, S_PACKS, S_HEAVY };
static int screen = S_HOME, screen_after_browse;

static char here[1024], assets[1100], kit[1100], game_exe[1100], self[1100];
/* base: the folder with everything of ThirdGear's; in it: */
static char base[1024], saves[1060], settings[1060], built[1060], logs[1060];
static char home[1024], root[1024], note[400], info[400];
static int root_state;                   /* 0 good, 1 none chosen, 2 not there or not the game, 3 another patch version */
static SDL_Window *win;
static int quit, focused = 1;

/* ======== small files ======== */
typedef struct { char k[40], v[1100]; } KV;
typedef struct { const char *name; KV kv[64]; int n; } Conf;
static Conf port = {"port.txt", {{"", ""}}, 0}, mine = {"launcher.txt", {{"", ""}}, 0};

static char *trim(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && strchr(" \t\r\n", e[-1])) *--e = 0;
    return s;
}
static void conf_load(Conf *c) {
    char p[1200], l[1400], *q;
    FILE *f;
    c->n = 0;
    snprintf(p, sizeof p, "%s/%s", settings, c->name);
    if (!(f = fopen(p, "r"))) return;
    while (c->n < 64 && fgets(l, sizeof l, f)) {
        if (l[0] == '#' || l[0] == ';' || !(q = strchr(l, '='))) continue;
        *q++ = 0;
        snprintf(c->kv[c->n].k, sizeof c->kv[0].k, "%s", trim(l));
        snprintf(c->kv[c->n++].v, sizeof c->kv[0].v, "%s", trim(q));
    }
    fclose(f);
}
static const char *conf_get(Conf *c, const char *k, const char *def) {
    int i;
    for (i = c->n - 1; i >= 0; i--) if (!strcmp(c->kv[i].k, k)) return c->kv[i].v;
    return def;
}
/* the key's line gets the value, or the file a new line; every other line stays as it is */
static void conf_set(Conf *c, const char *k, const char *v) {
    char p[1200], t[1210], l[1400], key[1400], *q;
    FILE *f, *o;
    int i, done = 0;
    for (i = c->n - 1; i >= 0 && strcmp(c->kv[i].k, k); i--) ;
    if (i < 0 && c->n < 64) { i = c->n++; snprintf(c->kv[i].k, sizeof c->kv[i].k, "%s", k); }
    if (i >= 0) { if (!strcmp(c->kv[i].v, v) && v[0]) return; snprintf(c->kv[i].v, sizeof c->kv[i].v, "%s", v); }
    snprintf(p, sizeof p, "%s/%s", settings, c->name); snprintf(t, sizeof t, "%s.new", p);
    if (!(o = fopen(t, "w"))) return;
    if ((f = fopen(p, "r"))) {
        while (fgets(l, sizeof l, f)) {
            snprintf(key, sizeof key, "%s", l);
            if (l[0] != '#' && l[0] != ';' && (q = strchr(key, '=')) && (*q = 0, !strcmp(trim(key), k))) { fprintf(o, "%s = %s\n", k, v); done = 1; continue; }
            fputs(l, o);
            if (!strchr(l, '\n')) fputc('\n', o);
        }
        fclose(f);
    }
    if (!done) fprintf(o, "%s = %s\n", k, v);
    if (!fclose(o)) rename(t, p);
}
static int conf_int(Conf *c, const char *k, int def) { const char *v = conf_get(c, k, NULL); return v && *v ? atoi(v) : def; }
static void conf_seti(Conf *c, const char *k, int v) { char b[20]; snprintf(b, sizeof b, "%d", v); conf_set(c, k, b); }

static int is_dir(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
static int is_file(const char *p) { struct stat s; return !stat(p, &s) && S_ISREG(s.st_mode); }
static void parent_of(char *p) { char *s = strrchr(p, '/'); if (s == p) p[1] = 0; else if (s) *s = 0; }

/* name in dir whatever its capitals (the CD has FEDATA): Linux tells them apart */
static int find_nocase(char *out, size_t n, const char *dir, const char *name) {
    struct dirent *e;
    DIR *d;
    snprintf(out, n, "%s/%s", dir, name);
    if (!access(out, F_OK)) return 1;
    if (!(d = opendir(dir))) return 0;
    while ((e = readdir(d))) if (!strcasecmp(e->d_name, name)) { snprintf(out, n, "%s/%s", dir, e->d_name); closedir(d); return 1; }
    closedir(d);
    return 0;
}

/* ======== the game folder ======== */
static int exe_right(const char *p) {            /* Modern Patch v1.6.1's nfs3.exe, as src/runtime/core.c checks it */
    size_t n = 0, i;
    Uint64 h = 0xcbf29ce484222325ull;
    Uint8 *d = (Uint8 *)SDL_LoadFile(p, &n);
    for (i = 0; d && i < n; i++) h = (h ^ d[i]) * 0x100000001b3ull;
    SDL_free(d);
    return n == 1698304 && h == 0x43b4c48eea3c5843ull;
}
static int folder_state(const char *dir) {
    char p[1400];
    if (!dir[0]) return 1;
    if (!find_nocase(p, sizeof p, dir, "fedata") || !find_nocase(p, sizeof p, dir, "gamedata") || !find_nocase(p, sizeof p, dir, "nfs3.exe")) return 2;
    return exe_right(p) ? 0 : 3;
}
static void folder_load(void) {
    char p[1200];
    FILE *f;
    root[0] = 0;
    snprintf(p, sizeof p, "%s/gamefolder.txt", settings);
    if ((f = fopen(p, "r"))) { if (!fgets(root, sizeof root, f)) root[0] = 0; fclose(f); root[strcspn(root, "\r\n")] = 0; }
    root_state = folder_state(root);
}
/* RecompLauncher (recomplauncher.com) starts us with RECOMPLAUNCHER=1, a folder for all that we write, and the game's
 * folder as --game; it updates us itself. recomplauncher.json tells it so. */
static int managed;
static char game_given[1100];
static void folder_given(void) {
    char p[1400], *r;
    FILE *f;
    if (!game_given[0] || folder_state(game_given)) return;
    r = realpath(game_given, NULL);
    snprintf(root, sizeof root, "%s", r ? r : game_given); free(r);
    root_state = 0;
    snprintf(p, sizeof p, "%s/gamefolder.txt", settings);
    if ((f = fopen(p, "w"))) { fprintf(f, "%s\n", root); fclose(f); }
}
static void after_folder(void);
static void music_sync(void);

static const char *state_text(int s) {
    return s == 2 ? "That folder is not the game folder. Pick the one that has nfs3.exe, fedata and gamedata in it."
         : s == 3 ? "That is the game, but not with Modern Patch v1.6.1. Put that patch in the folder first (it replaces some files), then pick it again."
         : "";
}
/* a folder was picked */
static void folder_pick(const char *dir) {
    char p[1400], best[1300] = "";
    int s = folder_state(dir), t;
    if (s == 2) {                                 /* perhaps one folder further down */
        struct dirent *e;
        DIR *d = opendir(dir);
        int k = 0;
        while (d && k < 200 && (e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            if (!is_dir(p)) continue;
            k++; t = folder_state(p);
            if (t == 0 || (t == 3 && s != 3)) { snprintf(best, sizeof best, "%s", p); s = t; if (!t) break; }
        }
        if (d) closedir(d);
        if (best[0]) dir = best;
    }
    if (s) { snprintf(note, sizeof note, "%s", state_text(s)); screen = root_state ? S_FIRST : S_FOLDER; return; }
    {
        FILE *f;
        char *r = realpath(dir, NULL);
        snprintf(root, sizeof root, "%s", r ? r : dir);
        free(r);
        snprintf(p, sizeof p, "%s/gamefolder.txt", settings);
        if ((f = fopen(p, "w"))) { fprintf(f, "%s\n", root); fclose(f); }
    }
    root_state = 0; note[0] = 0;
    music_sync();                                 /* the song starts right here */
    after_folder();
}

static void begin_setup(void) {
    char p[1400], l[1100];
    find_nocase(p, sizeof p, root, "nfs3.exe");
    snprintf(l, sizeof l, "%s/setup.log", logs);
    setup_begin(kit, built, l, p);
    screen = S_SETUP;
}
static void after_folder(void) {
    if (setup_ready(kit, built)) screen = S_HOME; else begin_setup();
}

/* ======== other programs: with the player's own home, also in a portable AppImage ======== */
static void run_desktop(const char *prog, const char *arg) {
    pid_t pid = fork();
    if (pid > 0) { waitpid(pid, NULL, 0); return; }
    if (pid < 0) return;
    if (fork()) _exit(0);
    setsid();
    setenv("HOME", home, 1);
    if (getenv("APPIMAGE")) unsetenv("XDG_CONFIG_HOME");
    { int n = open("/dev/null", O_RDWR); if (n >= 0) { dup2(n, 1); dup2(n, 2); } }
    execlp(prog, prog, arg, (char *)NULL);
    _exit(127);
}

/* ======== sound ======== */
static int muted;
static const struct { const char *id, *name; } track[] = {
    {"lostrock", "Lost Canyons, rock"}, {"losttech", "Lost Canyons, techno"}, {"homerock", "Hometown, rock"}, {"hometech", "Hometown, techno"},
    {"alpirock", "Rocky Pass, rock"}, {"alpitech", "Rocky Pass, techno"}, {"atlarock", "Atlantica, rock"}, {"atlatech", "Atlantica, techno"},
    {"emprrock", "Empire City, rock"}, {"emprtech", "Empire City, techno"},
    {"show1", "Showcase 1"}, {"show2", "Showcase 2"}, {"show3", "Showcase 3"}, {"show4", "Showcase 4"}, {"show5", "Showcase 5"}, {"show6", "Showcase 6"}, {"show7", "Showcase 7"},
};
#define NTRACK ((int)(sizeof track / sizeof track[0]))
static int track_now(void) { const char *t = conf_get(&mine, "track", "show2"); int i; for (i = 0; i < NTRACK; i++) if (!strcmp(t, track[i].id)) return i; return 11; }
static int own_music(void) { const char *d = conf_get(&mine, "music_folder", ""); return !strcmp(conf_get(&mine, "music", "game"), "own") && d[0] && is_dir(d); }

static void music_sync(void) {
    char p[1400], q[1500];
    muted = conf_int(&mine, "mute", 0);
    music_volume((float)conf_int(&mine, "volume", 50) / 100.0f * 1.4f);
    if (own_music()) music_play(2, conf_get(&mine, "music_folder", ""), "");
    else if (!root_state) {
        int k = track_now(), ok;
        ok = find_nocase(p, sizeof p, root, "gamedata") && (snprintf(q, sizeof q, "%s", p), find_nocase(p, sizeof p, q, "audio"))
             && (snprintf(q, sizeof q, "%s", p), find_nocase(p, sizeof p, q, "pc"));
        if (ok) { char f[40]; snprintf(q, sizeof q, "%s", p); snprintf(f, sizeof f, "%s.mus", track[k].id); ok = find_nocase(p, sizeof p, q, f); }
        if (ok) { p[strlen(p) - 4] = 0; music_play(1, p, track[k].name); } else music_play(0, "", "");
    } else music_play(0, "", "");
    music_on(!muted, 700);
}
static void toggle_mute(void) { muted = !muted; if (settings[0]) conf_seti(&mine, "mute", muted); music_on(!muted, 250); }

/* ======== controllers ======== */
#define MAXP 8
static SDL_Gamepad *pads[MAXP];
static int npads, testpad, use_pad;      /* use_pad: the last thing touched was a controller: its buttons are shown */
static SDL_GamepadType glyph_type;
static char last_press[60];

static int steam_double(SDL_JoystickID id) {     /* as src/platform/pc/input_sdl.c */
    int i, n = 0, r = 0;
    SDL_JoystickID *a;
    if (SDL_GetJoystickVendorForID(id) != 0x28de || SDL_GetJoystickProductForID(id) != 0x11ff) return 0;
    a = SDL_GetGamepads(&n);
    for (i = 0; a && i < n; i++) if (a[i] != id && SDL_GetJoystickVendorForID(a[i]) == 0x28de && SDL_GetJoystickProductForID(a[i]) != 0x11ff) r = 1;
    SDL_free(a);
    return r;
}
static void pads_scan(void) {
    int i, n = 0;
    SDL_JoystickID *a;
    for (i = 0; i < npads; i++) SDL_CloseGamepad(pads[i]);
    npads = 0;
    a = SDL_GetGamepads(&n);
    for (i = 0; a && i < n && npads < MAXP; i++) if (!steam_double(a[i]) && (pads[npads] = SDL_OpenGamepad(a[i]))) npads++;
    SDL_free(a);
    if (testpad >= npads) testpad = 0;
}
static const char *btn_name(SDL_Gamepad *p, int b) {
    switch (p ? SDL_GetGamepadButtonLabel(p, (SDL_GamepadButton)b) : SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN) {
    case SDL_GAMEPAD_BUTTON_LABEL_A: return "A"; case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
    case SDL_GAMEPAD_BUTTON_LABEL_X: return "X"; case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
    case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "Cross"; case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "Circle";
    case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return "Square"; case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "Triangle";
    default: break;
    }
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return "A"; case SDL_GAMEPAD_BUTTON_EAST: return "B"; case SDL_GAMEPAD_BUTTON_WEST: return "X"; case SDL_GAMEPAD_BUTTON_NORTH: return "Y";
    case SDL_GAMEPAD_BUTTON_BACK: return "View"; case SDL_GAMEPAD_BUTTON_GUIDE: return "Guide"; case SDL_GAMEPAD_BUTTON_START: return "Menu";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "Left stick click"; case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "Right stick click";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "Left bumper"; case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "Right bumper";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "D-pad up"; case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "D-pad down";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "D-pad left"; case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "D-pad right";
    case SDL_GAMEPAD_BUTTON_MISC1: return "Extra button"; case SDL_GAMEPAD_BUTTON_TOUCHPAD: return "Touchpad click";
    case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: return "Back button R4"; case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: return "Back button L4";
    case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: return "Back button R5"; case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: return "Back button L5";
    default: return "Another button";
    }
}

/* ======== what the person does, in one frame ======== */
enum { N_UP = 1, N_DOWN = 2, N_LEFT = 4, N_RIGHT = 8, N_OK = 16, N_BACK = 32 };
static unsigned nav;
static float mx = -1, my = -1, wheel;
static int clicked, mouse_moved;
static int focus, count, focus_screen = -1, focus_set;
static float scroll, scroll_to;

static int hover(float x, float y, float w, float h) { return mx >= x && mx < x + w && my >= y && my < y + h; }
static int item(float x, float y, float w, float h, int *focused_out) {      /* one thing that can be chosen; 1 when it was */
    int id = count++, f;
    if (!use_pad && mouse_moved && hover(x, y, w, h)) focus = id;
    f = focus == id;
    *focused_out = f;
    return (f && (nav & N_OK)) || (clicked && hover(x, y, w, h));
}
static int button(float x, float y, float w, float h, float size, const char *s, int main_) {
    int f, r = item(x, y, w, h, &f), heavy = main_ == 1;
    if (main_ == 1) rrect(x, y, w, h, 10, f ? 0xFFB554FF : AMBER);
    else { rrect(x, y, w, h, 10, f ? 0x26222AE6 : 0x08080A9E); rring(x, y, w, h, 10, f ? 2.5f : 1, f ? AMBER : 0xFFFFFF47); }
    if (main_ == 1 && f) rring(x - 4, y - 4, w + 8, h + 8, 13, 2.5f, WHITE);
    text(heavy ? F_TITLE : F_HEAD, size, x + (w < 200 ? 20 : 28), y + (h - size * 1.2f) / 2, heavy ? DARK : WHITE, s);
    return r;
}

/* ======== pictures ======== */
static SDL_Texture *bg[3];
static int bgw = 1, bgh = 1;
static SDL_Texture *load_tex(const char *name) {
    char p[1300];
    int w, h, n;
    SDL_Texture *t;
    unsigned char *d;
    snprintf(p, sizeof p, "%s/%s", assets, name);
    if (!(d = stbi_load(p, &w, &h, &n, 4))) return NULL;
    t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    SDL_UpdateTexture(t, NULL, d, w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    stbi_image_free(d);
    bgw = w; bgh = h;
    return t;
}
static float lamp(float t) { return t < 0 || t > 1 ? 0 : SDL_min(1, SDL_min(t / .14f, (1 - t) / .3f)); }

static void background(void) {
    float W = LW * S, H = LH * S, k = SDL_max(W / (float)bgw, H / (float)bgh), t;
    SDL_FRect r = {W - (float)bgw * k, (H - (float)bgh * k) / 2, (float)bgw * k, (float)bgh * k};
    r.x = (W - r.w) * .65f;
    SDL_SetRenderDrawColor(ren, 8, 8, 10, 255);
    SDL_RenderClear(ren);
    if (bg[0]) SDL_RenderTexture(ren, bg[0], NULL, &r);
    if (conf_int(&mine, "lights", 1)) {
        t = (float)(SDL_GetTicks() % 1400) / 700.0f;
        if (bg[1] && lamp(t) > 0) { SDL_SetTextureAlphaModFloat(bg[1], lamp(t)); SDL_RenderTexture(ren, bg[1], NULL, &r); }
        if (bg[2] && lamp(t - 1) > 0) { SDL_SetTextureAlphaModFloat(bg[2], lamp(t - 1)); SDL_RenderTexture(ren, bg[2], NULL, &r); }
    }
    shade(0, LW * .5f, .62f, 0);
}

static void speaker(float x, float y, int off, Uint32 c) {       /* about 40 wide, 32 high */
    rrect(x, y + 10, 10, 12, 1.5f, c);
    tri(x + 6, y + 16, x + 20, y + 2, x + 20, y + 30, c);
    if (off) { line(x + 27, y + 9, x + 41, y + 23, 3.4f, c); line(x + 41, y + 9, x + 27, y + 23, 3.4f, c); }
    else {
        int i, k;
        for (k = 0; k < 2; k++) for (i = -4; i < 4; i++) {
            float r = k ? 21 : 13, a = (float)i * .2f, b = (float)(i + 1) * .2f;
            line(x + 18 + cosf(a) * r, y + 16 + sinf(a) * r, x + 18 + cosf(b) * r, y + 16 + sinf(b) * r, 3.2f, c);
        }
    }
}

static void keycap(float x, float y, const char *s, float *w) {
    float tw = text_w(F_BOLD, 15, s), W = SDL_max(tw + 16, 28);
    rrect(x, y, W, 26, 6, 0xFFFFFF24); rring(x, y, W, 26, 6, 1, 0xFFFFFF70);
    text(F_BOLD, 15, x + (W - tw) / 2, y + 4, WHITE, s);
    *w = W;
}
static SDL_Gamepad *pad0(void) { return npads ? pads[0] : NULL; }

/* drawn last on every screen, so that it is also last in the list (up from the top reaches it) */
static void mute_button(void) {
    float w = 132, h = 72, x = LW - 56 - w, y = 48, k;
    int f;
    if (item(x, y, w, h, &f)) toggle_mute();
    rrect(x, y, w, h, 12, f ? 0x26222AE6 : 0x08080AB4);
    rring(x, y, w, h, 12, f ? 2.5f : 1, f ? AMBER : 0xFFFFFF47);
    speaker(x + 22, y + 20, muted, muted ? RED : WHITE);
    keycap(x + w - 22 - (use_pad && strlen(btn_name(pad0(), SDL_GAMEPAD_BUTTON_NORTH)) > 1 ? 40 : 24), y + 23, use_pad ? (strlen(btn_name(pad0(), SDL_GAMEPAD_BUTTON_NORTH)) > 1 ? "Tri" : btn_name(pad0(), SDL_GAMEPAD_BUTTON_NORTH)) : "M", &k);
    text_r(F_TEXT, 14, x + w - 2, y + h + 6, SOFT, muted ? "Sound is off" : "Mute");
}
static void hints(int back, int change) {
    float x = 72, y = LH - 44, w;
    SDL_Gamepad *p = pad0();
    keycap(x, y, use_pad ? btn_name(p, SDL_GAMEPAD_BUTTON_SOUTH) : "Enter", &w); x += w + 8; x += text(F_TEXT, 15, x, y + 4, SOFT, "Select") + 22;
    if (back) { keycap(x, y, use_pad ? btn_name(p, SDL_GAMEPAD_BUTTON_EAST) : "Esc", &w); x += w + 8; x += text(F_TEXT, 15, x, y + 4, SOFT, "Back") + 22; }
    if (change) { keycap(x, y, use_pad ? "D-pad" : "Left / Right", &w); x += w + 8; text(F_TEXT, 15, x, y + 4, SOFT, "Change"); }
}

/* ======== list pages: rows with a value that left and right change ======== */
#define PX 72.0f
#define PW 660.0f
#define PY 128.0f
#define RH 46.0f
static float row_y, page_h;
static const char *help;
static void page_begin(const char *title) {
    text(F_TITLE, 60, PX, 40, WHITE, title);
    page_h = LH - PY - 128;
    rrect(PX - 16, PY - 12, PW + 32, page_h + 24, 14, 0x08080AC4);
    row_y = PY - scroll; help = "";
    { SDL_Rect c = {(int)((PX - 16) * S), (int)(PY * S), (int)((PW + 32) * S), (int)(page_h * S)}; SDL_SetRenderClipRect(ren, &c); }
}
static int experimental;                 /* the next row is something ThirdGear adds to the game: it says so */
/* returns -1, +1 for a change, 2 for "chosen", 0 for nothing; val NULL: a plain button row */
static int row(const char *label, const char *val, const char *h, int arrows) {
    float y = row_y, x = PX, vis = y > PY - RH && y < PY + page_h;
    int f = 0, r = 0, ok;
    float save = my;
    if (my < PY || my >= PY + page_h) my = -1000;
    ok = item(x, y, PW, RH - 4, &f);
    if (f) {
        help = h;
        if (use_pad || !mouse_moved) {             /* keep it in view */
            if (y < PY) scroll_to = SDL_max(0, scroll + y - PY);
            if (y + RH > PY + page_h) scroll_to = scroll + y + RH - PY - page_h;
        }
        if (arrows && nav & N_LEFT) r = -1;
        if (arrows && nav & N_RIGHT) r = 1;
    }
    if (ok && !r) r = arrows ? (clicked && hover(x + 300, y, 60, RH) ? -1 : 1) : 2;
    if (vis) {
        if (f) { rrect(x, y, PW, RH - 4, 8, 0xFFFFFF1F); rrect(x, y + 6, 4, RH - 16, 2, AMBER); }
        text(F_HEAD, 24, x + 18, y + 7, WHITE, label);
        if (experimental) {
            const float bx = x + 18 + text_w(F_HEAD, 24, label) + 12, bw = text_w(F_BOLD, 12, "EXPERIMENTAL") + 14;
            rring(bx, y + 11, bw, 20, 5, 1, AMBER); text_c(F_BOLD, 12, bx + bw / 2, y + 14, AMBER, "EXPERIMENTAL");
        }
        if (val && arrows) {
            Uint32 c = f ? AMBER : 0xFFFFFF8C;
            float cy = y + (RH - 4) / 2;
            tri(x + 322, cy, x + 332, cy - 8, x + 332, cy + 8, c); tri(x + PW - 20, cy, x + PW - 30, cy - 8, x + PW - 30, cy + 8, c);
            text_c(F_BOLD, 18, x + (322 + PW - 20) / 2, y + 10, WHITE, val);
        } else if (val) text_r(F_TEXT, 17, x + PW - 20, y + 11, SOFT, val);
    }
    my = save;
    row_y += RH;
    experimental = 0;
    return r;
}
static void page_end(void) {
    float total = row_y + scroll - PY, over = SDL_max(0, total - page_h);
    SDL_SetRenderClipRect(ren, NULL);
    if (wheel != 0 && hover(PX, PY, PW, page_h)) scroll_to -= wheel * 60;
    scroll_to = SDL_clamp(scroll_to, 0, over);
    scroll += (scroll_to - scroll) * .3f;
    if (SDL_fabsf(scroll_to - scroll) < .5f) scroll = scroll_to;
    if (over > 0) { float th = page_h * page_h / total; rrect(PX + PW + 4, PY + (page_h - th) * (scroll / over), 5, th, 2, 0xFFFFFF66); }
    text_wrap(F_TEXT, 16, PX, LH - 108, PW, SOFT, help);
    if (button(PX + PW - 120, 56, 120, 44, 22, "Back", 0)) nav |= N_BACK;
    mute_button();
    hints(1, screen != S_BROWSE && screen != S_FOLDER);
}
static int step(int i, int d, int n) { return (i + d + n) % n; }
typedef struct { const char *v, *name; } Opt;
static void choice(Conf *c, const char *label, const char *key, const char *def, const Opt *o, int n, const char *h) {
    const char *v = conf_get(c, key, def);
    int i, k = -1, r;
    for (i = 0; i < n; i++) if (!strcasecmp(v, o[i].v)) k = i;
    r = row(label, k < 0 ? v : o[k].name, h, 1);
    if (r) conf_set(c, key, o[k < 0 ? 0 : step(k, r > 0 ? 1 : -1, n)].v);
}
#define CHOICE(c, l, k, d, h, ...) do { static const Opt o_[] = {__VA_ARGS__}; choice(c, l, k, d, o_, (int)(sizeof o_ / sizeof o_[0]), h); } while (0)
#define ONOFF {"0", "Off"}, {"1", "On"}

/* ======== options ======== */
static Opt res[40];
static char res_s[40][2][32];
static int nres;
static void res_list(void) {
    static const int std[][2] = {{1280, 720}, {1280, 800}, {1366, 768}, {1600, 900}, {1920, 1080}, {1920, 1200}, {2560, 1080}, {2560, 1440}, {2560, 1600}, {3440, 1440}, {3840, 2160}};
    const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    int w = dm ? (int)((float)dm->w * dm->pixel_density + .5f) : 1920, h = dm ? (int)((float)dm->h * dm->pixel_density + .5f) : 1080, i;
    nres = 0;
    snprintf(res_s[0][1], 32, "Your screen's (%d x %d)", w, h); res[nres].v = "auto"; res[nres++].name = res_s[0][1];
    for (i = 0; i < (int)(sizeof std / sizeof std[0]); i++) if (std[i][0] <= w && std[i][1] <= h) {
        snprintf(res_s[nres][0], 32, "%dx%d", std[i][0], std[i][1]); snprintf(res_s[nres][1], 32, "%d x %d", std[i][0], std[i][1]);
        res[nres].v = res_s[nres][0]; res[nres].name = res_s[nres][1]; nres++;
    }
}
static void ensure_port(void) {                    /* the game itself writes port.txt, with its explanations */
    char p[1200];
    snprintf(p, sizeof p, "%s/port.txt", settings);
    if (!is_file(p)) {
        pid_t pid = fork();
        int st;
        if (!pid) { execl(game_exe, game_exe, "--data", saves, "--settings", settings, "--write-config", (char *)NULL); _exit(127); }
        if (pid > 0) waitpid(pid, &st, 0);
    }
    conf_load(&port);
}
static int sure, asked, update_back = S_HOME;

/* texture packs: each a folder in Textures. What the game's own pictures are saved to is not one. */
#define SAVED_DIR "Saved from the game"
static Opt pack[41];
static char pack_s[40][60];
static int npack, npic;
static void tex_dir(char *b, size_t n) { snprintf(b, n, "%s/Textures", base); }
static void packs_list(void) {
    char p[1200], q[1500];
    DIR *d;
    struct dirent *e;
    pack[0].v = ""; pack[0].name = "Off"; npack = 1; npic = 0;
    tex_dir(p, sizeof p); mkdir(p, 0755);
    if (!(d = opendir(p))) return;
    while ((e = readdir(d)) && npack < 41) {
        snprintf(q, sizeof q, "%s/%s", p, e->d_name);
        if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof pack_s[0] || !strcmp(e->d_name, SAVED_DIR) || !is_dir(q)) continue;
        snprintf(pack_s[npack - 1], sizeof pack_s[0], "%s", e->d_name);
        pack[npack].v = pack[npack].name = pack_s[npack - 1]; npack++;
    }
    closedir(d);
    snprintf(q, sizeof q, "%s/" SAVED_DIR, p);
    if ((d = opendir(q))) { while ((e = readdir(d))) npic += e->d_name[0] != '.'; closedir(d); }
}
static const char *pack_now(void) { const char *v = conf_get(&port, "texture_pack", ""); return *v ? v : "None"; }
static void scr_packs(void) {
    char t[160], p[1200];
    float y;
    page_begin("Texture packs");
    if (npack > 1) choice(&port, "Use this pack", "texture_pack", "", pack, npack, "From the next start of the game. Large packs make races take longer to load.");
    else row("Use this pack", "None yet", "A pack is a folder. Put it in the Textures folder, then open this page again.", 0);
    if (row("Textures folder", "Open", "Packs go in here, a folder each.", 0)) { tex_dir(p, sizeof p); mkdir(p, 0755); run_desktop("xdg-open", p); }
    CHOICE(&port, "Save the game's textures", "texture_save", "0", "For making a pack: writes each texture that you see in the game to the Textures folder. Switch it off when you have them.", ONOFF);
    y = row_y + 14;
    text(F_BOLD, 16, PX + 18, y, AMBER, "Making a pack"); y += 28;
    y += text_wrap(F_TEXT, 16, PX + 18, y, PW - 40, SOFT, "1. Switch on Save the game's textures, and drive the tracks and cars you want to change.") + 6;
    y += text_wrap(F_TEXT, 16, PX + 18, y, PW - 40, SOFT, "2. In the Textures folder, make a folder with your pack's name. Copy pictures from \"" SAVED_DIR "\" into it and make them better. Any size up to 4096 works. Keep the first 16 characters of their names.") + 6;
    y += text_wrap(F_TEXT, 16, PX + 18, y, PW - 40, SOFT, "3. Share only pictures you made yourself. The game's own belong to EA.") + 12;
    if (npic) { snprintf(t, sizeof t, "%d textures saved so far", npic); text(F_BOLD, 16, PX + 18, y, GREEN, t); }
    page_end();
}

/* Ray tracing with edge smoothing or supersampling brings even strong cards down. So these two go off when it comes on,
 * and come back as they were when it goes off; who turns one on all the same is asked first. */
static int rt_active(void) { return !strcasecmp(conf_get(&port, "renderer", "opengl"), "vulkan") && !strcasecmp(conf_get(&port, "ray_tracing", "off"), "on"); }
static void rt_sync(void) {
    const int low = conf_int(&mine, "rt_low", 0), on = rt_active();
    char v[40];
    if (on && !low) {
        snprintf(v, sizeof v, "%s", conf_get(&port, "antialias", "4")); conf_set(&mine, "rt_was_antialias", v);
        snprintf(v, sizeof v, "%s", conf_get(&port, "supersample", "1")); conf_set(&mine, "rt_was_supersample", v);
        conf_set(&port, "antialias", "0"); conf_set(&port, "supersample", "1"); conf_set(&mine, "rt_low", "1");
    } else if (!on && low) {
        if (!strcmp(conf_get(&port, "antialias", "4"), "0")) { snprintf(v, sizeof v, "%s", conf_get(&mine, "rt_was_antialias", "4")); conf_set(&port, "antialias", v); }
        if (!strcmp(conf_get(&port, "supersample", "1"), "1")) { snprintf(v, sizeof v, "%s", conf_get(&mine, "rt_was_supersample", "1")); conf_set(&port, "supersample", v); }
        conf_set(&mine, "rt_low", "0");
    }
}
static char heavy_key[20], heavy_val[20];
static int heavy_focus, heavy_back; static float heavy_scroll;
/* after the row that changes key: it went from off to on while ray tracing is on */
static int heavy_ask(const char *key, const char *off, const char *was) {
    const char *v = conf_get(&port, key, off);
    if (!rt_active() || strcmp(was, off) || !strcmp(v, off)) return 0;
    snprintf(heavy_key, sizeof heavy_key, "%s", key); snprintf(heavy_val, sizeof heavy_val, "%s", v);
    conf_set(&port, key, off);
    heavy_focus = focus; heavy_scroll = scroll; screen = S_HEAVY; focus = 0; focus_set = 1;
    return 1;
}
static void scr_heavy(void) {
    const int ss = !strcmp(heavy_key, "supersample");
    char t[400];
    int done = 0;
    text(F_TITLE, 60, PX, 40, WHITE, "This will slow it down");
    rrect(PX - 16, 116, PW + 32, 250, 14, 0x08080AC4);
    snprintf(t, sizeof t, "%s %sx with ray tracing", ss ? "Supersampling" : "Edge smoothing", heavy_val);
    text(F_HEAD, 26, PX + 8, 134, AMBER, t);
    text_wrap(F_TEXT, 18, PX + 8, 180, PW - 20, SOFT, ss ? "Supersampling has a major impact on performance with ray tracing on: all the rays are followed again for the larger picture. Even an RX 6800 XT slows down a lot." :
              "Edge smoothing has a major impact on performance with ray tracing on. Even an RX 6800 XT slows down a lot.");
    text_wrap(F_TEXT, 18, PX + 8, 290, PW - 20, SOFT, "If races are not smooth, turn it off again first.");
    if (button(PX, 396, 250, 60, 28, "Keep it off", 1)) done = 1;
    if (button(PX + 268, 400, 250, 52, 22, "Turn it on anyway", 0)) { conf_set(&port, heavy_key, heavy_val); done = 1; }
    if (nav & N_BACK) { nav &= ~(unsigned)N_BACK; done = 1; }
    mute_button();
    { float w; keycap(PX, LH - 44, use_pad ? "D-pad" : "Arrows", &w); text(F_TEXT, 15, PX + w + 8, LH - 40, SOFT, "Choose"); }
    if (done) { screen = S_GFX; focus = heavy_focus; focus_set = 1; heavy_back = 1; }
}
static void scr_gfx(void) {
    char was[40];
    if (heavy_back) { scroll = scroll_to = heavy_scroll; heavy_back = 0; }
    rt_sync();
    page_begin("Graphics and sound");
    choice(&port, "Resolution", "resolution", "auto", res, nres, "How sharp races are. A lower one runs faster on weak graphics.");
    experimental = !strcasecmp(conf_get(&port, "renderer", "opengl"), "vulkan"); CHOICE(&port, "Graphics engine", "renderer", "opengl", "Vulkan is new, and has the effects below, from glow to speed blur. Without those the two look the same. Where it does not start, OpenGL takes over.", {"opengl", "OpenGL"}, {"vulkan", "Vulkan (new)"});
    CHOICE(&port, "Full screen", "fullscreen", "0", "Start in full screen. Alt+Enter switches while you play.", ONOFF);
    CHOICE(&port, "Picture shape", "aspect", "16:9", "Widescreen shows more to the sides. 4:3 is the original picture.", {"16:9", "Widescreen"}, {"4:3", "Original 4:3"});
    snprintf(was, sizeof was, "%s", conf_get(&port, "antialias", "4"));
    CHOICE(&port, "Edge smoothing", "antialias", "4", rt_active() ? "Smooths jagged edges. Has a major impact on performance with ray tracing on." : "Smooths jagged edges. Turn it down if races are not smooth.", {"0", "Off"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"});
    if (heavy_ask("antialias", "0", was)) { page_end(); return; }
    CHOICE(&port, "Road sharpness", "anisotropy", "16", "Keeps the road sharp in the distance.", {"1", "Lowest"}, {"2", "2x"}, {"4", "4x"}, {"8", "8x"}, {"16", "Highest"});
    experimental = 1; CHOICE(&port, "Sharp menus", "sharp_menus", "off", "The cars in the menus at your screen's full resolution, and crisp text and buttons. Everything stays the same size.", {"off", "Off"}, {"on", "On"});
    snprintf(was, sizeof was, "%s", conf_get(&port, "supersample", "1"));
    experimental = 1; CHOICE(&port, "Supersampling", "supersample", "1", rt_active() ? "Cleaner fences, wires and trees. Has a major impact on performance with ray tracing on." : "Cleaner fences, wires and trees, but VERY heavy on the graphics card: 1.5x is twice the work, 2x four times. If the game slows down, turn this off first.", {"1", "Off"}, {"1.5", "1.5x"}, {"2", "2x"});
    if (heavy_ask("supersample", "1", was)) { page_end(); return; }
    if (!strcasecmp(conf_get(&port, "renderer", "opengl"), "vulkan")) {
        experimental = 1; CHOICE(&port, "Ray tracing", "ray_tracing", "off", "Real shadows, and police lights on the road. Needs an RX 6000, RTX 2000 or newer. Turns Edge smoothing and Supersampling off, as they slow it down a lot.", {"off", "Off"}, {"on", "On"});
        experimental = 1; CHOICE(&port, "Glow", "glow", "off", "Headlights, tail lights, police lights, street lamps and the sun glow.", {"off", "Off"}, {"soft", "Soft"}, {"strong", "Strong"});
        experimental = 1; CHOICE(&port, "Colors", "colors", "original", "While you drive, F10 or pressing the right stick in goes to the next one.", {"original", "Original"}, {"vivid", "Vivid"}, {"sunset", "Warm sunset"});
        experimental = 1; CHOICE(&port, "Contact shading", "contact_shading", "off", "Darkens where cars meet the road and trees the ground, so that they do not seem to float.", {"off", "Off"}, {"soft", "Soft"}, {"strong", "Strong"});
        experimental = 1; CHOICE(&port, "Fog and headlights", "lighting", "original", "Smooth: fog fades evenly, and headlights light up the road itself. On built-in graphics, set Edge smoothing to 2x or Off with this.", {"original", "Original"}, {"smooth", "Smooth"});
        experimental = 1; CHOICE(&port, "Wet roads", "wet_roads", "off", "When it rains, roads turn dark and mirror cars, trees and the sky. Turn on weather in the game's race options. Heavy on built-in graphics.", {"off", "Off"}, {"soft", "Soft"}, {"strong", "Strong"});
        experimental = 1; CHOICE(&port, "Sun rays", "sun_rays", "off", "By day, rays of light fall past trees and hills when you drive toward the sun.", {"off", "Off"}, {"soft", "Soft"}, {"strong", "Strong"});
        experimental = 1; CHOICE(&port, "Speed blur", "speed_blur", "off", "The edges of the picture streak past the faster you go. Your car and the road ahead stay sharp.", {"off", "Off"}, {"soft", "Soft"}, {"strong", "Strong"});
    } else {
        experimental = 1; row("Ray tracing", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
        experimental = 1; row("Glow", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
        experimental = 1; row("Colors", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
        experimental = 1; row("Contact shading", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
        experimental = 1; row("Fog and headlights", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
        experimental = 1; row("Wet roads", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
        experimental = 1; row("Sun rays", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
        experimental = 1; row("Speed blur", "Needs Vulkan", "Set Graphics engine to Vulkan to use this.", 0);
    }
    experimental = 1; if (row("Texture packs", pack_now(), "Sharper pictures for roads, cars and scenery, made by players.", 0)) { packs_list(); screen = S_PACKS; return; }
    CHOICE(&port, "Smooth distance", "mipmaps", "1", "On stops far scenery from shimmering. Off is the original look.", ONOFF);
    CHOICE(&port, "FPS counter", "fps_counter", "0", "Shows frames per second and the graphics engine. F11 switches it while you play.", ONOFF);
    CHOICE(&port, "3D sound", "sound_3d", "1", "Lets you choose 3D sound in the game's own sound menu.", ONOFF);
    CHOICE(&port, "Speakers", "sound_channels", "0", "For 3D sound. Automatic follows your system.", {"0", "Automatic"}, {"2", "Stereo"}, {"4", "Quad"}, {"6", "5.1"}, {"8", "7.1"});
    CHOICE(&port, "Language", "language", "game", "The game's text. Speech follows when your copy has it.", {"game", "As your copy"}, {"english", "English"}, {"german", "German"}, {"french", "French"}, {"spanish", "Spanish"}, {"italian", "Italian"}, {"swedish", "Swedish"});
    if (row("Menu music", "Choose", "The song this launcher plays, its volume, or your own music.", 0)) { screen = S_MUSIC; return; }
    CHOICE(&mine, "Police lights", "lights", "1", "The flashing lights behind this menu.", ONOFF);
    CHOICE(&mine, "Skip this launcher", "skip", "0", "Goes straight into the game next time. Press any button or key while it starts to get this launcher back.", ONOFF);
    if (row("ThirdGear's files", "Open", "The folder with your saves, settings, built game and logs.", 0)) run_desktop("xdg-open", base);
    if (!managed) CHOICE(&mine, "Look for updates", "updates", "1", "Asks GitHub for a newer version when this launcher opens. Nothing is installed without asking you.", ONOFF);
    {
        Update u;
        update_poll(&u);
        if (!managed && row("Check for updates now", u.state == U_CHECKING ? "Checking..." : u.state == U_FOUND ? "New version" : u.state == U_FAILED && asked ? "No answer" : u.state == U_NONE && asked ? "You have the newest" : "v" VERSION,
                u.state == U_FAILED && asked ? u.error : "Looks for a newer ThirdGear on its GitHub page.", 0)) {
            if (u.state == U_FOUND) { screen = S_UPDATE; update_back = S_GFX; return; }
            asked = 1; conf_set(&mine, "skip_version", "-"); conf_set(&mine, "update_later", "0"); update_check(VERSION);
        }
    }
    if (row(sure ? "Press again to reset" : "Reset settings", "", "Puts graphics, sound and controller settings back to the start. Saves are kept.", 0)) {
        if (sure++) { char p[1200]; snprintf(p, sizeof p, "%s/port.txt", settings); unlink(p); ensure_port(); conf_set(&mine, "rt_low", "0"); sure = 0; }
    }
    if (nav & (N_UP | N_DOWN)) sure = 0;
    page_end();
}

static void pick_folder(int after);
static void scr_music(void) {
    char v[300];
    int r, k = track_now(), own = own_music(), vol = conf_int(&mine, "volume", 50);
    page_begin("Menu music");
    if (row("Music", muted ? "Off" : "On", "Also the M key, or the top face button of a controller.", 1)) toggle_mute();
    snprintf(v, sizeof v, "%d%%", vol);
    if ((r = row("Volume", v, "Only for this launcher. The game has its own volume.", 1))) { vol = SDL_clamp(vol + (r > 0 ? 10 : -10), 10, 100); conf_seti(&mine, "volume", vol); music_sync(); }
    if ((r = row("Song", own ? "From your folder" : track[k].name, "The game's own songs, played from your game folder.", 1))) {
        conf_set(&mine, "music", "game");
        if (!own) conf_set(&mine, "track", track[step(k, r > 0 ? 1 : -1, NTRACK)].id);
        music_sync();
    }
    if (row("Use my own music", own ? "Change folder" : "Choose folder", "Plays the MP3, OGG, FLAC and WAV files of a folder, in any order.", 0)) { pick_folder(S_MUSIC); return; }
    if (own && row("Next song", "", "", 0)) music_next();
    if (own) { music_name(v, sizeof v); if (v[0]) text_cut(F_TEXT, 17, PX + 18, row_y + 12, PW - 40, AMBER, v); }
    else if (note[0]) text_wrap(F_TEXT, 17, PX + 18, row_y + 12, PW - 40, RED, note);
    page_end();
}

static void scr_ctrl(void) {
    static const char *const bk[4] = {"back_r4", "back_l4", "back_r5", "back_l5"}, *const bl[4] = {"Back button R4", "Back button L4", "Back button R5", "Back button L5"},
                      *const bd[4] = {"shift_up", "shift_down", "lights", "horn"};
    static const Opt act[] = {{"shift_up", "Shift up"}, {"shift_down", "Shift down"}, {"handbrake", "Handbrake"}, {"camera", "Camera"}, {"horn", "Horn / siren"},
                              {"reset_car", "Reset car"}, {"look_behind", "Look behind"}, {"lights", "Headlights"}, {"spike_strip", "Spike strip"}, {"color_look", "Next colors"}, {"none", "Nothing"}};
    char v[200];
    int i;
    page_begin("Controllers");
    snprintf(v, sizeof v, "%s", npads ? SDL_GetGamepadName(pads[testpad]) ? SDL_GetGamepadName(pads[testpad]) : "Controller" : "None connected");
    if (text_w(F_TEXT, 17, v) > 380) { v[38] = 0; }
    i = row("Connected", v, npads > 1 ? "More than one is connected: left and right choose which one to test." : npads ? "" : "Plug one in or switch it on; it shows up here by itself.", npads > 1);
    if (i && npads > 1) testpad = step(testpad, i > 0 ? 1 : -1, npads);
    if (row("Test buttons and rumble", npads ? "Start" : "", "Shows every button, stick and trigger as you press it.", 0) && npads) { screen = S_TEST; last_press[0] = 0; return; }
    CHOICE(&port, "Rumble", "rumble", "high", "Bumps, skids and crashes felt in the controller.", {"off", "Off"}, {"low", "Low"}, {"high", "High"});
    for (i = 0; i < 4; i++) choice(&port, bl[i], bk[i], bd[i], act, 10, "For controllers with buttons on the back: Steam Controller, Steam Deck, Xbox Elite, DualSense Edge.");
    CHOICE(&port, "Wheel: turn for full lock", "wheel_lock", "270", "Steering wheels: how far you turn, side to side, for full steering. Only used with the wheel's range set below.", {"180", "180 degrees"}, {"270", "270 degrees"}, {"360", "360 degrees"}, {"540", "540 degrees"}, {"900", "900 degrees"});
    CHOICE(&port, "Wheel: its own range", "wheel_rotation", "0", "How far your wheel can turn. As the original uses all of it.", {"0", "As the original"}, {"270", "270 degrees"}, {"540", "540 degrees"}, {"900", "900 degrees"}, {"1080", "1080 degrees"});
    CHOICE(&port, "Wheel: force", "wheel_force", "100", "How strongly a steering wheel pushes back.", {"0", "Off"}, {"50", "50%"}, {"100", "100%"}, {"150", "150%"}, {"200", "200%"});
    CHOICE(&port, "Wheel: flip force", "wheel_invert", "0", "Turn this on if the wheel pushes the wrong way.", ONOFF);
    page_end();
}

/* ======== the controller test ======== */
static void tkey(float x, float y, float w, float h, const char *s, int on, int has) {
    if (!has) return;
    rrect(x, y, w, h, SDL_min(w, h) / 2 > 12 ? 10 : 6, on ? AMBER : 0xFFFFFF1A); rring(x, y, w, h, SDL_min(w, h) / 2 > 12 ? 10 : 6, 1, on ? AMBER : 0xFFFFFF59);
    text_c(F_BOLD, 15, x + w / 2, y + (h - 18) / 2, on ? DARK : WHITE, s);
}
static void tstick(float cx, float cy, float ax, float ay, int on) {
    disc(cx, cy, 52, 0xFFFFFF14); rring(cx - 52, cy - 52, 104, 104, 52, 1, 0xFFFFFF59);
    disc(cx + ax * 34, cy + ay * 34, 22, on ? AMBER : WHITE);
}
static void scr_test(void) {
    static Uint64 held, shook;
    SDL_Gamepad *p = npads ? pads[testpad] : NULL;
    float x = PX, y = 128, W = 760, lt, rt;
    int i;
    nav = 0;
    if (!p) { screen = S_CTRL; return; }
#define B(b) SDL_GetGamepadButton(p, SDL_GAMEPAD_BUTTON_##b)
#define H(b) SDL_GamepadHasButton(p, SDL_GAMEPAD_BUTTON_##b)
#define A(a) ((float)SDL_GetGamepadAxis(p, SDL_GAMEPAD_AXIS_##a) / 32767.0f)
    lt = A(LEFT_TRIGGER); rt = A(RIGHT_TRIGGER);
    text(F_TITLE, 60, PX, 40, WHITE, "Controller test");
    rrect(x - 16, y - 12, W + 32, 470, 14, 0x08080AC4);
    text_cut(F_HEAD, 24, x + 12, y, 460, WHITE, SDL_GetGamepadName(p) ? SDL_GetGamepadName(p) : "Controller");
    text_r(F_TEXT, 16, x + W - 12, y + 5, AMBER, last_press);
    for (i = 0; i < 2; i++) {                     /* triggers */
        float v = i ? rt : lt, bx = i ? x + W - 212 : x + 12;
        rrect(bx, y + 46, 200, 26, 8, 0xFFFFFF1A);
        if (v > .02f) rrect(i ? bx + 200 - 200 * v : bx, y + 46, SDL_max(200 * v, 10), 26, 8, AMBER);
        text_c(F_BOLD, 15, bx + 100, y + 50, v > .5f ? DARK : WHITE, i ? "Right trigger" : "Left trigger");
    }
    tkey(x + 12, y + 84, 200, 30, "Left bumper", B(LEFT_SHOULDER), H(LEFT_SHOULDER));
    tkey(x + W - 212, y + 84, 200, 30, "Right bumper", B(RIGHT_SHOULDER), H(RIGHT_SHOULDER));
    tkey(x + 262, y + 84, 72, 30, "View", B(BACK), H(BACK)); tkey(x + 344, y + 84, 72, 30, "Guide", B(GUIDE), H(GUIDE)); tkey(x + 426, y + 84, 72, 30, "Menu", B(START), H(START));
    tkey(x + 344, y + 122, 72, 30, "Extra", B(MISC1), H(MISC1));
    { float cx = x + 72, cy = y + 190; tkey(cx - 17, cy - 52, 34, 34, "", B(DPAD_UP), 1); tkey(cx - 17, cy + 18, 34, 34, "", B(DPAD_DOWN), 1); tkey(cx - 52, cy - 17, 34, 34, "", B(DPAD_LEFT), 1); tkey(cx + 18, cy - 17, 34, 34, "", B(DPAD_RIGHT), 1); }
    { float cx = x + W - 72, cy = y + 190;
      const char *n[4] = {btn_name(p, 3), btn_name(p, 0), btn_name(p, 2), btn_name(p, 1)};
      for (i = 0; i < 4; i++) if (strlen(n[i]) > 1) n[i] = i == 0 ? "Tri" : i == 1 ? "×" : i == 2 ? "Sq" : "O";
      tkey(cx - 19, cy - 58, 38, 38, n[0], B(NORTH), 1); tkey(cx - 19, cy + 20, 38, 38, n[1], B(SOUTH), 1); tkey(cx - 58, cy - 19, 38, 38, n[2], B(WEST), 1); tkey(cx + 20, cy - 19, 38, 38, n[3], B(EAST), 1); }
    tstick(x + 232, y + 200, A(LEFTX), A(LEFTY), B(LEFT_STICK)); tstick(x + W - 232, y + 200, A(RIGHTX), A(RIGHTY), B(RIGHT_STICK));
    text_c(F_TEXT, 13, x + 232, y + 256, SOFT, "Left stick"); text_c(F_TEXT, 13, x + W - 232, y + 256, SOFT, "Right stick");
    {                                             /* touch pads: where the fingers are */
        int n = SDL_GetNumGamepadTouchpads(p), k;
        for (i = 0; i < n && i < 2; i++) {
            float w = n > 1 ? 130 : 210, h = 100, tx = n > 1 ? (i ? x + W / 2 + 12 : x + W / 2 - 142) : x + W / 2 - 105, ty = y + 290;
            rrect(tx, ty, w, h, 10, B(TOUCHPAD) ? 0xFFA22E66 : 0xFFFFFF14); rring(tx, ty, w, h, 10, 1, 0xFFFFFF59);
            for (k = 0; k < SDL_GetNumGamepadTouchpadFingers(p, i); k++) {
                bool down; float fx, fy, pr;
                if (SDL_GetGamepadTouchpadFinger(p, i, k, &down, &fx, &fy, &pr) && down) disc(tx + 8 + fx * (w - 16), ty + 8 + fy * (h - 16), 8, AMBER);
            }
        }
        if (n) text_c(F_TEXT, 13, x + W / 2, y + 394, SOFT, n > 1 ? "Trackpads" : "Touchpad");
    }
    tkey(x + 12, y + 290, 190, 34, "Back L4", B(LEFT_PADDLE1), H(LEFT_PADDLE1)); tkey(x + 12, y + 332, 190, 34, "Back L5", B(LEFT_PADDLE2), H(LEFT_PADDLE2));
    tkey(x + W - 202, y + 290, 190, 34, "Back R4", B(RIGHT_PADDLE1), H(RIGHT_PADDLE1)); tkey(x + W - 202, y + 332, 190, 34, "Back R5", B(RIGHT_PADDLE2), H(RIGHT_PADDLE2));
    text(F_TEXT, 16, x + 12, y + 418, SOFT, SDL_GetBooleanProperty(SDL_GetGamepadProperties(p), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)
         ? "Squeeze the triggers to feel the rumble: left is the heavy one, right the light one." : "This controller reports no rumble.");
    if (SDL_GetTicks() - shook > 50) { shook = SDL_GetTicks(); SDL_RumbleGamepad(p, (Uint16)(SDL_max(0, lt) * 65535), (Uint16)(SDL_max(0, rt) * 65535), 150); }
    if (!B(EAST)) held = 0; else if (!held) held = SDL_GetTicks();
    {
        float q = held ? (float)(SDL_GetTicks() - held) / 900.0f : 0;
        if (button(PX, LH - 100, 300, 48, 22, "", 0) || q >= 1) { SDL_RumbleGamepad(p, 0, 0, 0); held = 0; screen = S_CTRL; }
        if (q > 0) rrect(PX + 2, LH - 98, SDL_min(1, q) * 296, 44, 8, 0xFFA22E88);
        { char t[80]; snprintf(t, sizeof t, "Hold %s to go back", btn_name(p, SDL_GAMEPAD_BUTTON_EAST)); text(F_HEAD, 22, PX + 24, LH - 90, WHITE, t); }
    }
    mute_button();
#undef B
#undef H
#undef A
}

/* ======== picking a folder: the desktop's own window, or the list here (controllers, Game Mode) ======== */
static SDL_Mutex *dlg_m;
static char dlg_dir[1024];
static int dlg_state;                              /* 1 waiting, 2 picked, 3 cancelled, 4 there is none */
static char br_dir[1024], br_name[400][256];
static int br_n, br_ok;

static int by_name(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }
static void browse(const char *dir) {
    struct dirent *e;
    char p[1400];
    DIR *d = opendir(dir);
    if (!d) return;
    if (dir != br_dir) snprintf(br_dir, sizeof br_dir, "%s", dir);
    br_n = 0;
    while (br_n < 400 && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", br_dir, e->d_name);
        if (is_dir(p)) snprintf(br_name[br_n++], sizeof br_name[0], "%s", e->d_name);
    }
    closedir(d);
    qsort(br_name, (size_t)br_n, sizeof br_name[0], by_name);
    br_ok = screen_after_browse == S_MUSIC ? music_folder_has_songs(br_dir) : find_nocase(p, sizeof p, br_dir, "nfs3.exe");
    scroll = scroll_to = 0; focus = br_ok ? 0 : 1; focus_set = 1;
}
static void SDLCALL dlg_done(void *u, const char *const *files, int filter) {
    (void)u; (void)filter;
    SDL_LockMutex(dlg_m);
    if (dlg_state != 1) { SDL_UnlockMutex(dlg_m); return; }        /* no longer waited for */
    dlg_state = !files ? 4 : files[0] ? 2 : 3;
    if (files && files[0]) snprintf(dlg_dir, sizeof dlg_dir, "%s", files[0]);
    SDL_UnlockMutex(dlg_m);
}
static void browse_open(void) {
    const char *from = screen_after_browse == S_MUSIC ? conf_get(&mine, "music_folder", home) : root[0] ? root : home;
    char p[1024];
    snprintf(p, sizeof p, "%s", from);
    if (from == root && root[0]) parent_of(p);
    screen = S_BROWSE; focus_screen = S_BROWSE;
    browse(is_dir(p) ? p : home);
}
static void pick_folder(int after) {
    int i, game_mode = getenv("GAMESCOPE_WAYLAND_DISPLAY") != NULL || getenv("SteamDeck") != NULL;
    screen_after_browse = after; note[0] = 0;
    if (use_pad || game_mode || getenv("TG_BROWSER")) { browse_open(); return; }
    SDL_LockMutex(dlg_m);
    i = dlg_state; dlg_state = i == 1 ? 0 : 1;
    SDL_UnlockMutex(dlg_m);
    if (i == 1) { browse_open(); return; }         /* asked again while the desktop's window is out: the list here */
    SDL_ShowOpenFolderDialog(dlg_done, NULL, win, root[0] ? root : home, false);
}
static void picked(const char *dir) {
    if (screen_after_browse != S_MUSIC) { folder_pick(dir); return; }
    screen = S_MUSIC;
    if (!music_folder_has_songs(dir)) { snprintf(note, sizeof note, "No MP3, OGG, FLAC or WAV files were found in that folder."); return; }
    conf_set(&mine, "music_folder", dir); conf_set(&mine, "music", "own"); note[0] = 0;
    music_sync();
}
static void dlg_poll(void) {
    int s;
    char d[1024];
    SDL_LockMutex(dlg_m); s = dlg_state; snprintf(d, sizeof d, "%s", dlg_dir); if (s > 1) dlg_state = 0; SDL_UnlockMutex(dlg_m);
    if (s == 2) picked(d);
    if (s == 4) browse_open();
}
static void scr_browse(void) {
    char t[1400], go[1024] = "";
    int i, music = screen_after_browse == S_MUSIC;
    page_begin(music ? "Music folder" : "Game folder");
    i = row(br_ok ? (music ? "Use this folder" : "This is it: use this folder") : "Use this folder", "", music ? "It plays the songs in it." : "The folder that has nfs3.exe, fedata and gamedata in it.", 0);
    if (i) { picked(br_dir); return; }
    if (strcmp(br_dir, "/") && row("Up one folder", "", br_dir, 0)) { snprintf(go, sizeof go, "%s", br_dir); parent_of(go); }
    if (row("Home", "", home, 0)) snprintf(go, sizeof go, "%s", home);
    snprintf(t, sizeof t, "/run/media/%s", getpwuid(getuid()) ? getpwuid(getuid())->pw_name : "");
    if (!is_dir(t)) snprintf(t, sizeof t, "/run/media");
    if (is_dir(t) && row("Other drives", "", t, 0)) snprintf(go, sizeof go, "%s", t);
    for (i = 0; i < br_n; i++) {
        char full[1300];
        snprintf(full, sizeof full, "%s/%s", strcmp(br_dir, "/") ? br_dir : "", br_name[i]);
        if (row(br_name[i], "Open", full, 0)) snprintf(go, sizeof go, "%s", full);
    }
    page_end();
    if (nav & N_BACK) { nav &= ~(unsigned)N_BACK; screen = screen_after_browse == S_MUSIC ? S_MUSIC : root_state ? S_FIRST : S_FOLDER; return; }
    if (go[0]) browse(go);
}

static void window_close_all(void);
static int update_offer(Update *u);
static float news_y;
/* ======== the other screens ======== */
static void title(void) {
    text(F_TITLE, 96, PX - 2, 62, WHITE, "ThirdGear");
    text_wrap(F_TEXT, 18, PX, 176, 420, SOFT, "A native Linux port for your own copy of Need for Speed III");
}
static void footer(const char *a, Uint32 c) {
    if (a[0]) text_wrap(F_BOLD, 15, PX, LH - 88 - text_wrap(F_BOLD, 15, PX, 0, 420, 0, a), 420, c, a);
    text(F_TEXT, 15, PX, LH - 84, SOFT, "Unofficial. Not affiliated with EA.   v" VERSION);
}
static int play;

/* ======== multiplayer ======== */
#define NFRIEND 8
static const char *friend_key(int i) { static char k[NFRIEND][12]; snprintf(k[i], sizeof k[i], "friend%d", i + 1); return k[i]; }
static void meet_sync(void) {
    const char *a[NFRIEND], *n = conf_get(&mine, "player_name", "");
    int i, k = 0;
    if (!n[0]) { char b[24]; snprintf(b, sizeof b, "Player %d", 100 + (int)SDL_rand(900)); conf_set(&mine, "player_name", b); n = conf_get(&mine, "player_name", "Player"); }
    for (i = 0; i < NFRIEND; i++) { const char *v = conf_get(&mine, friend_key(i), ""); if (v[0]) a[k++] = v; }
    meet_set(n, conf_int(&mine, "visible", 1), conf_int(&mine, "tailscale", 1), a, k);
}
/* typing, also with a controller */
static char entry[64], entry_title[60], entry_help[200];
static int entry_kind, ex, ey, entry_shift, entry_grid;        /* 1 the name, 2 a friend's address */
static void entry_open(int kind, const char *title_, const char *help_, const char *now) {
    entry_kind = kind; ex = 0; ey = 1; entry_grid = 0; entry_shift = kind == 1 && !now[0];
    snprintf(entry, sizeof entry, "%s", now); snprintf(entry_title, sizeof entry_title, "%s", title_); snprintf(entry_help, sizeof entry_help, "%s", help_);
    note[0] = 0; screen = S_ENTRY;
    SDL_StartTextInput(win);
}
static void entry_add(const char *t) {
    size_t max = entry_kind == 1 ? 24 : 60;
    for (; *t; t++) {
        unsigned char c = (unsigned char)*t;
        if (strlen(entry) >= max) break;
        if (entry_kind == 2 && !(SDL_isalnum(c) || c == '.' || c == '-')) continue;
        if (c < ' ' || c == 127) continue;
        { size_t n = strlen(entry); entry[n] = (char)c; entry[n + 1] = 0; }
    }
    { size_t n = strlen(entry), k = n; while (k && ((unsigned char)entry[k - 1] & 0xC0) == 0x80) k--;      /* a letter that was cut off goes whole */
      if (k && (unsigned char)entry[k - 1] >= 0xC0) { unsigned char c = (unsigned char)entry[k - 1]; size_t want = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2; if (n - (k - 1) < want) entry[k - 1] = 0; } }
}
static void entry_del(void) { size_t n = strlen(entry); while (n && ((unsigned char)entry[n - 1] & 0xC0) == 0x80) n--; if (n) n--; entry[n] = 0; }
static void entry_close(int keep) {
    char *t = trim(entry);
    int i;
    SDL_StopTextInput(win);
    screen = S_MEET;
    if (!keep || !t[0]) return;
    if (entry_kind == 1) conf_set(&mine, "player_name", t);
    else {
        for (i = 0; i < NFRIEND; i++) if (!strcmp(conf_get(&mine, friend_key(i), ""), t)) return;
        for (i = 0; i < NFRIEND && conf_get(&mine, friend_key(i), "")[0]; i++) ;
        if (i < NFRIEND) conf_set(&mine, friend_key(i), t);
    }
    meet_sync();
}
static void scr_entry(void) {
    static const char *const keys[4] = {"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm.'_"};
    static const char *const low[4] = {"Shift", "Space", "Delete", "Done"};
    int x, y;
    float kx = PX, ky = 290, w = 60, h = 52;
    text(F_TITLE, 60, PX, 40, WHITE, entry_title);
    text_wrap(F_TEXT, 17, PX, 116, 660, SOFT, entry_help);
    rrect(PX, 200, 660, 62, 10, 0x08080AC4); rring(PX, 200, 660, 62, 10, 1.5f, AMBER);
    { float e = text_cut(F_BOLD, 26, PX + 20, 214, 610, WHITE, entry); if (SDL_GetTicks() / 500 % 2) rrect(PX + 22 + e, 214, 2.5f, 34, 1, AMBER); }
    if (nav & N_UP) ey = (ey + 4) % 5;
    if (nav & N_DOWN) ey = (ey + 1) % 5;
    { int n = ey < 4 ? 10 : 4; if (nav & (N_UP | N_DOWN)) ex = ey == 4 ? ex * 4 / 10 : (nav & N_UP && ey == 3) ? ex * 10 / 4 : ex; if (ex >= n) ex = n - 1; if (nav & N_LEFT) ex = (ex + n - 1) % n; if (nav & N_RIGHT) ex = (ex + 1) % n; }
    for (y = 0; y < 5; y++) for (x = 0; x < (y < 4 ? 10 : 4); x++) {
        float W = y < 4 ? w : 159, X = kx + (float)x * (W + 7), Y = ky + (float)y * (h + 7);
        int f = ex == x && ey == y && (use_pad || entry_grid), hit;
        char t[12];
        if (mouse_moved && hover(X, Y, W, h)) { ex = x; ey = y; }
        hit = (f && nav & N_OK) || (clicked && hover(X, Y, W, h));
        if (y < 4) { t[0] = entry_shift ? (char)SDL_toupper(keys[y][x]) : keys[y][x]; t[1] = 0; } else snprintf(t, sizeof t, "%s", low[x]);
        rrect(X, Y, W, h, 8, f ? AMBER : y == 4 && x == 0 && entry_shift ? 0xFFFFFF50 : 0x08080AC4); rring(X, Y, W, h, 8, 1, 0xFFFFFF47);
        text_c(F_HEAD, 24, X + W / 2, Y + 11, f ? DARK : WHITE, t);
        if (!hit) continue;
        if (y < 4) { entry_add(t); if (entry_shift && !SDL_isdigit(t[0])) entry_shift = 0; }
        else if (x == 0) entry_shift = !entry_shift;
        else if (x == 1) entry_add(" ");
        else if (x == 2) entry_del();
        else { entry_close(1); return; }
    }
    focus = -1;                                    /* Enter is for the keys above */
    mute_button();
    if (use_pad || entry_grid) hints(1, 0);
    else { float k, X = PX; keycap(X, LH - 44, "Enter", &k); X += k + 8; X += text(F_TEXT, 15, X, LH - 40, SOFT, "Done") + 22; keycap(X, LH - 44, "Esc", &k); text(F_TEXT, 15, X + k + 8, LH - 40, SOFT, "Cancel"); }
}
static int meet_was;                              /* how many players were listed last time */
static void scr_meet(void) {
    static int rem = -1;
    Found f[64];
    int i, ts_, pcs, sec, n = meet_list(f, 64, &ts_, &pcs, &sec), nf = 0;
    char v[120], h[260];
    static char hs[72][260];
    page_begin("Multiplayer");
    {   /* players come and go above the other rows: the chosen row stays chosen */
        if (n != meet_was && focus >= meet_was) { focus += n - meet_was; if (focus < 0) focus = 0; }
        meet_was = n;
    }
    for (i = 0; i < n; i++) {
        int other = strcmp(f[i].version, VERSION) != 0;
        snprintf(v, sizeof v, "%s%s%s", other ? "has version " : "", other ? f[i].version : "", other ? "" : f[i].playing ? "In the game" : "In the launcher");
        if (other) snprintf(hs[i], sizeof hs[i], "%s has version %s and you have %s. Race with the same version: update the older one.", f[i].name, f[i].version, VERSION);
        else snprintf(hs[i], sizeof hs[i], "%s, at %s. To race, both start the game and choose Connect Players, then LAN and friends.", f[i].far ? "Over Tailscale or the internet" : "On your network", f[i].ip);
        row(f[i].name, v, hs[i], 0);
        if (!other && row_y - RH > PY - 5 && row_y - RH < PY + page_h - 20) disc(PX + PW - 34 - text_w(F_TEXT, 17, v), row_y - RH + 21, 5, GREEN);
    }
    if (!n) {
        const char *t = sec < 0 ? "The search could not start: another program on this PC uses UDP port 21799." : sec < 9 ? "Looking for players..."
            : sec < 30 ? "Nobody found yet. Open this Multiplayer screen on the other PC too: then the two get through most firewalls by themselves."
            : "Still nobody. Check that both PCs are on the same network (not guest Wi-Fi) and have the same version of ThirdGear. If they do, allow UDP ports 21799 to 21815 in the firewall of both.";
        row_y += 8 + text_wrap(F_TEXT, 17, PX + 18, row_y + 6, PW - 40, sec < 9 && sec >= 0 ? SOFT : WHITE, t) + 8;
    }
    {
        int same = 0;
        for (i = 0; i < n; i++) same += !strcmp(f[i].version, VERSION);
        if (!same) snprintf(v, sizeof v, n ? "Nobody with your version" : "Nobody here yet"); else snprintf(v, sizeof v, same == 1 ? "1 player ready" : "%d players ready", same);
    }
    if (row("Start the game", v, "Wait until everybody you race with is listed above, then all start. In the game: Connect Players, LAN and friends. One creates a game, the others join it.", 0) && !root_state && setup_ready(kit, built)) { play = 1; return; }
    if (row("Your name", conf_get(&mine, "player_name", ""), "What others see here. In races the game uses the player name you set there.", 0)) { entry_open(1, "Your name", "What other ThirdGear players see in their list.", conf_get(&mine, "player_name", "")); return; }
    i = conf_int(&mine, "visible", 1);
    if (row("Others can find you", i ? "On" : "Off", "Shows your name and version to ThirdGear players on your network. Off: you still see them.", 1)) { conf_seti(&mine, "visible", !i); meet_sync(); }
    i = conf_int(&mine, "tailscale", 1);
    if (!i) snprintf(v, sizeof v, "Off"); else if (ts_ == TS_ON) snprintf(v, sizeof v, pcs == 1 ? "On, 1 PC" : "On, %d PCs", pcs); else snprintf(v, sizeof v, "On, not running");
    if (row("Look on Tailscale", v, "Tailscale joins PCs over the internet as if they were at home. ThirdGear looks on the PCs in it by itself.", 1)) { conf_seti(&mine, "tailscale", !i); meet_sync(); }
    for (i = 0; i < NFRIEND; i++) {
        const char *a = conf_get(&mine, friend_key(i), "");
        Found g;
        if (!a[0]) continue;
        nf++;
        snprintf(h, sizeof h, "Friend at %s", a);
        if (meet_friend(a, &g)) snprintf(v, sizeof v, "%s", g.name); else snprintf(v, sizeof v, "Not there now");
        if (row(h, rem == i ? "Press again to remove" : v, "A saved address. Press to remove it.", 0)) {
            if (rem == i) { conf_set(&mine, friend_key(i), ""); meet_sync(); rem = -1; } else rem = i;
        }
    }
    if (nav & (N_UP | N_DOWN | N_BACK)) rem = -1;
    if (nf < NFRIEND && row("Add a friend", "Type address", "For a friend on a VPN that the search does not reach: the address of their PC in it.", 0)) { entry_open(2, "Add a friend", "The address of their PC, such as 100.64.0.2, or its name on your VPN.", ""); return; }
    page_end();
}
static void scr_home(void) {
    float y = 262;
    title();
    if (button(PX, y, 400, 68, 36, "Play", 1)) {
        if (root_state) { snprintf(note, sizeof note, "%s", state_text(root_state)); screen = S_FIRST; }
        else if (!setup_ready(kit, built)) begin_setup();
        else play = 1;
    }
    if (button(PX, y + 78, 400, 48, 24, "Multiplayer", 0)) screen = S_MEET;
    {
        Found f[64];
        int n = meet_list(f, 64, NULL, NULL, NULL);
        char t[40];
        if (n) { snprintf(t, sizeof t, n == 1 ? "1 player found" : "%d players found", n); text_r(F_BOLD, 15, PX + 380, y + 92, GREEN, t); }
    }
    if (button(PX, y + 133, 400, 48, 24, "Graphics and sound", 0)) screen = S_GFX;
    if (button(PX, y + 188, 400, 48, 24, "Controllers", 0)) screen = S_CTRL;
    if (button(PX, y + 243, 196, 48, 24, "Game folder", 0)) screen = S_FOLDER;
    if (button(PX + 204, y + 243, 196, 48, 24, "Cheats", 0)) screen = S_CHEATS;
    if (conf_int(&port, "unlock_all", 0)) text_r(F_BOLD, 15, PX + 384, y + 258, GREEN, "1 on");
    if (button(PX, y + 298, 400, 42, 22, "Quit", 0)) quit = 1;
    footer(note[0] ? note : info[0] ? info : "Game found, Modern Patch v1.6.1", note[0] ? RED : info[0] ? GREEN : WHITE);
    {
        Update u;
        if (update_offer(&u)) {
            float w = 250, x = LW - 56 - w, yy = 160;
            char t[80];
            int f;
            snprintf(t, sizeof t, "Version %s is out", u.version);
            if (item(x, yy, w, 76, &f)) { screen = S_UPDATE; update_back = S_HOME; news_y = 0; }
            rrect(x, yy, w, 76, 12, f ? 0x26222AE6 : 0x08080AC4); rring(x, yy, w, 76, 12, f ? 2.5f : 1.5f, AMBER);
            text(F_HEAD, 24, x + 20, yy + 10, WHITE, t); text(F_TEXT, 15, x + 20, yy + 44, AMBER, "See what is new");
        }
    }
    mute_button(); hints(0, 0);
}
static void scr_first(void) {
    float y = 250, h;
    title();
    h = text_wrap(F_TEXT, 17, PX, y, 440, note[0] ? RED : SOFT, note[0] ? note : dlg_state == 1 ? "A window for choosing the folder has been opened. If you do not see it, press the button below." :
        "First, show ThirdGear your game. You need your own copy of the PC game with Modern Patch v1.6.1 in it. You only do this once.");
    y += h + 16;
    if (button(PX, y, 400, 76, 34, dlg_state == 1 ? "Or choose it here" : "Choose game folder", 1)) pick_folder(S_FIRST);
    if (button(PX, y + 88, 400, 52, 24, "Get the Modern Patch", 0)) run_desktop("xdg-open", PATCH_URL);
    if (button(PX, y + 152, 400, 52, 24, "Quit", 0)) quit = 1;
    footer("", 0);
    mute_button(); hints(0, 0);
}
static void scr_setup(void) {
    SetupState s;
    char t[120];
    float x = PX, y = 300, w = 520;
    setup_poll(&s);
    title();
    text(F_HEAD, 34, x, y, WHITE, "Setting up your game");
    rrect(x, y + 56, w, 22, 11, 0xFFFFFF2E);
    if (s.progress > 0) rrect(x, y + 56, SDL_max(22, w * s.progress), 22, 11, AMBER);
    snprintf(t, sizeof t, "%d%%", (int)(s.progress * 100));
    text_r(F_BOLD, 18, x + w, y + 86, WHITE, t);
    if (s.seconds_left > 90) snprintf(t, sizeof t, "%s. About %d minutes left.", s.stage, (s.seconds_left + 30) / 60);
    else if (s.seconds_left > 50) snprintf(t, sizeof t, "%s. About a minute left.", s.stage);
    else if (s.seconds_left >= 0) snprintf(t, sizeof t, "%s. Almost there.", s.stage);
    else snprintf(t, sizeof t, "%s...", s.stage);
    text(F_TEXT, 18, x, y + 86, SOFT, t);
    text_wrap(F_TEXT, 16, x, y + 126, w, SOFT, "ThirdGear turns your own copy into a Linux game on this PC. Nothing leaves your PC, and this happens only once.");
    if (button(x, y + 206, 180, 46, 22, "Cancel", 0)) { setup_cancel(); screen = S_HOME; }
    footer("", 0);
    mute_button();
    if (s.done) { setup_cancel(); screen = S_HOME; snprintf(note, sizeof note, "%s", ""); }
    if (s.failed) { setup_cancel(); snprintf(note, sizeof note, "%s", s.error); screen = S_FAILED; }
}
static void scr_failed(void) {
    char t[1300];
    float y;
    title();
    text(F_HEAD, 34, PX, 280, WHITE, "That did not work");
    y = 328 + text_wrap(F_TEXT, 18, PX, 328, 520, SOFT, note);
    snprintf(t, sizeof t, "Details: %s/setup.log", logs);
    y += text_wrap(F_TEXT, 14, PX, y + 4, 520, SOFT, t) + 20;
    if (button(PX, y, 300, 60, 28, "Try again", 1)) { note[0] = 0; begin_setup(); }
    if (button(PX, y + 72, 300, 48, 22, "Back", 0)) { note[0] = 0; screen = S_HOME; }
    mute_button(); hints(0, 0);
}
static void scr_folder(void) {
    page_begin("Game folder");
    if (row("Change folder", "Choose", "The folder that has nfs3.exe, fedata and gamedata in it.", 0)) { pick_folder(S_FOLDER); if (screen != S_FOLDER) return; }
    if (row("Open folder", "Open", "Shows it in your file manager.", 0)) run_desktop("xdg-open", root);
    if (row("Set up again", setup_ready(kit, built) ? "Ready" : "Needed", "Builds the game for this PC again. Only needed if it does not start.", 0) && !root_state) { begin_setup(); return; }
    if (row("Modern Patch page", "Open", "The patch this port needs, v1.6.1, by VEG.", 0)) run_desktop("xdg-open", PATCH_URL);
    {
        float y = row_y + 14;
        text(F_BOLD, 16, PX + 18, y, root_state ? RED : GREEN, root_state ? "Not ready" : "Game found, Modern Patch v1.6.1");
        y += 26 + text_wrap(F_TEXT, 16, PX + 18, y + 26, PW - 40, SOFT, root) + 8;
        if (note[0]) text_wrap(F_TEXT, 16, PX + 18, y, PW - 40, RED, note);
    }
    page_end();
}
static void scr_cheats(void) {
    static const char *const what[][2] = {{"Cars", "El Ni\xC3\xB1o, Mercedes CLK-GTR, Jaguar XJR-15"}, {"Pursuit cars", "Diablo SV, El Ni\xC3\xB1o"}, {"Track", "Empire City"}};
    float y; int i;
    page_begin("Cheats");
    CHOICE(&port, "Unlock all cars and tracks", "unlock_all", "0", "Left or right switches it. It counts from the next start of the game.", ONOFF);
    y = row_y + 14;
    text(F_BOLD, 16, PX + 18, y, AMBER, "What this opens"); y += 28;
    for (i = 0; i < 3; i++) { text(F_BOLD, 16, PX + 18, y, WHITE, what[i][0]); text(F_TEXT, 16, PX + 140, y, SOFT, what[i][1]); y += 26; }
    y += 14;
    text(F_BOLD, 16, PX + 18, y, AMBER, "Your saves"); y += 28;
    text_wrap(F_TEXT, 16, PX + 18, y, PW - 40, SOFT, "They keep only what you really won. Turn this off and the rest locks again. Anything you win while it is on still counts.");
    page_end();
}
static int choice_made;
static void scr_where(void) {                      /* the very first start of an AppImage */
    float y = 256;
    title();
    text(F_HEAD, 30, PX, y, WHITE, "Where should your files go?");
    y += 40 + text_wrap(F_TEXT, 17, PX, y + 40, 470, SOFT, "Your saves, settings and the built game. You are asked only once.") + 14;
    if (button(PX, y, 470, 66, 28, "Next to ThirdGear", 1)) choice_made = 1;
    y += 72; y += text_wrap(F_TEXT, 15, PX + 4, y, 466, SOFT, "A folder called ThirdGear Data that you can see. Move the two together to take your game along.") + 12;
    if (button(PX, y, 470, 52, 24, "The usual Linux folder", 0)) choice_made = 2;
    y += 58; text_wrap(F_TEXT, 15, PX + 4, y, 466, SOFT, "Hidden in your home folder, at .local/share/ThirdGear.");
    text(F_TEXT, 15, PX, LH - 84, SOFT, "Unofficial. Not affiliated with EA.   v" VERSION);
    mute_button(); hints(0, 0);
}
static char app_path[1100];
static int restart;
static void scr_update(void) {
    Update u;
    char t[200];
    float y = 120, h, top, bh = LH - 120 - 236;
    update_poll(&u);
    text(F_TITLE, 60, PX, 40, WHITE, u.state == U_LOADING || u.state == U_READY ? "Updating" : "New version");
    snprintf(t, sizeof t, "ThirdGear %s is out. You have %s.", u.version, VERSION);
    rrect(PX - 16, y - 4, PW + 32, bh + 60, 14, 0x08080AC4);
    text(F_HEAD, 24, PX + 8, y + 6, AMBER, t);
    top = y + 44;
    { SDL_Rect c = {(int)((PX - 16) * S), (int)(top * S), (int)((PW + 32) * S), (int)((bh + 6) * S)}; SDL_SetRenderClipRect(ren, &c); }
    h = text_wrap(F_TEXT, 16, PX + 8, top - news_y, PW - 20, SOFT, u.news[0] ? u.news : "What is new is on ThirdGear's GitHub page.");
    SDL_SetRenderClipRect(ren, NULL);
    news_y -= wheel * 50;
    if (h <= bh) { if (nav & N_RIGHT && focus < 3) focus++; if (nav & N_LEFT && focus > 0) focus--; }       /* nothing to read on to: along the buttons */
    if (nav & N_RIGHT) news_y += 90;
    if (nav & N_LEFT) news_y -= 90;
    news_y = SDL_clamp(news_y, 0, SDL_max(0, h - bh + 6));
    if (h > bh) { float th = bh * bh / h; rrect(PX + PW + 4, top + (bh - th) * (news_y / (h - bh + 6)), 5, th, 2, 0xFFFFFF66); }
    y = top + bh + 30;
    if (u.state == U_LOADING || u.state == U_READY) {
        rrect(PX, y, 520, 22, 11, 0xFFFFFF2E);
        if (u.progress > 0) rrect(PX, y, SDL_max(22, 520 * u.progress), 22, 11, AMBER);
        if (u.state == U_READY) { snprintf(t, sizeof t, "Done. Starting the new version..."); restart = 1; }
        else if (u.mb_all > 0) snprintf(t, sizeof t, "Downloading, %.0f of %.0f MB", u.mb, u.mb_all);
        else snprintf(t, sizeof t, "Downloading...");
        text(F_TEXT, 17, PX, y + 30, SOFT, t);
        if (u.state == U_LOADING && button(PX + 540, y - 12, 120, 46, 22, "Cancel", 0)) update_stop();
    } else {
        if (button(PX, y, 220, 60, 28, "Update now", 1)) { if (app_path[0]) update_install(app_path); else run_desktop("xdg-open", "https://github.com/ottman006/ThirdGear/releases"); }
        if (button(PX + 236, y + 4, 150, 52, 22, "Later", 0)) { char b[30]; snprintf(b, sizeof b, "%lld", (long long)time(NULL) + 86400); conf_set(&mine, "update_later", b); nav |= N_BACK; }
        if (button(PX + 402, y + 4, 258, 52, 22, "Skip this version", 0)) { conf_set(&mine, "skip_version", u.version); nav |= N_BACK; }
        if (u.state == U_FAILED) text_wrap(F_BOLD, 15, PX, y + 70, PW, RED, u.error);
    }
    mute_button();
    { float w; if (u.state != U_FAILED) { keycap(PX, LH - 44, use_pad ? h > bh ? "D-pad up / down" : "D-pad" : h > bh ? "Up / Down" : "Arrows", &w); text(F_TEXT, 15, PX + w + 8, LH - 40, SOFT, "Choose");
        if (h > bh) { float x = PX + w + 90; keycap(x, LH - 44, use_pad ? "D-pad left / right" : "Left / Right", &w); text(F_TEXT, 15, x + w + 8, LH - 40, SOFT, "Read on"); } } }
}
/* a newer version that is to be offered: 1 */
static int update_offer(Update *u) {
    update_poll(u);
    return (u->state == U_FOUND || u->state == U_FAILED) && u->version[0] && strcmp(conf_get(&mine, "skip_version", "-"), u->version)
           && atoll(conf_get(&mine, "update_later", "0")) < (long long)time(NULL);
}
static void update_start(void) {
    if (managed) return;
    if (conf_int(&mine, "updates", 1) && (!getenv("TG_TEST") || getenv("TG_UPDATE_TEST"))) update_check(VERSION);
}
/* the first start after an update: the old version goes once this one has been on the screen for a while */
static void update_finish(void) {
    static Uint64 t0;
    static int done;
    char p[1200], b[60], o[1200];
    FILE *f;
    if (done) return;
    if (!t0) t0 = SDL_GetTicks();
    if (SDL_GetTicks() - t0 < 2500) return;
    done = 1;
    snprintf(p, sizeof p, "%s/updated.txt", settings);
    if (!(f = fopen(p, "r"))) return;
    if (!fgets(b, sizeof b, f)) b[0] = 0;
    fclose(f);
    b[strcspn(b, "\r\n")] = 0;
    unlink(p);
    if (!app_path[0]) return;
    snprintf(o, sizeof o, "%s.old", app_path);
    if (!strcmp(b, VERSION)) { unlink(o); snprintf(info, sizeof info, "Updated to version %s.", VERSION); }
}
static void do_restart(void) {
    char p[1200], *av[2] = {app_path, NULL};
    Update u;
    FILE *f;
    update_poll(&u);
    snprintf(p, sizeof p, "%s/updated.txt", settings);
    if ((f = fopen(p, "w"))) { fprintf(f, "%s\n", u.version); fclose(f); }
    music_on(0, 200); SDL_Delay(600);
    music_stop(); update_stop(); meet_stop();
    window_close_all();
    setenv("HOME", home, 1);                       /* not the portable folder of the old one: the new one sets its own */
    { static const char *const v[] = {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "APPIMAGE", "APPDIR", "ARGV0", "OWD"}; size_t i; for (i = 0; i < sizeof v / sizeof v[0]; i++) unsetenv(v[i]); }
    if (chdir(home)) { }
    execv(app_path, av);
    fprintf(stderr, "ThirdGear: the new version could not be started: %s\n", strerror(errno));
    exit(1);
}
static Uint64 skip_at;
static void scr_start(void) {                      /* "Skip this launcher" is on */
    char t[100];
    title();
    text(F_HEAD, 34, PX, 300, WHITE, "Starting...");
    snprintf(t, sizeof t, "Press any button or key for the launcher");
    text(F_TEXT, 18, PX, 350, SOFT, t);
    { Update u; if (update_offer(&u)) { screen = S_HOME; return; } }        /* a new version is shown, once a day at most */
    if (SDL_GetTicks() > skip_at) play = 2;
}

/* ======== starting the game ======== */
static void window_open(void) {
    char p[1200];
    int w = 0, h = 0, n;
    unsigned char *d;
    SDL_WindowFlags fl = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    win = SDL_CreateWindow("ThirdGear", 1280, 720, fl);
    if (!win) { fprintf(stderr, "ThirdGear: no window: %s\n", SDL_GetError()); exit(1); }
    SDL_SetWindowMinimumSize(win, 800, 500);
    ren = SDL_CreateRenderer(win, NULL);
    if (!ren) { fprintf(stderr, "ThirdGear: cannot draw: %s\n", SDL_GetError()); exit(1); }
    SDL_SetRenderVSync(ren, 1);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    snprintf(p, sizeof p, "%s/icon.png", assets);
    if ((d = stbi_load(p, &w, &h, &n, 4))) { SDL_Surface *s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, d, w * 4); SDL_SetWindowIcon(win, s); SDL_DestroySurface(s); stbi_image_free(d); }
    bg[0] = load_tex("photo-off.jpg"); bg[1] = load_tex("photo-red.jpg"); bg[2] = load_tex("photo-blue.jpg");
}
static void window_close(void) {
    int i;
    ui_reset();
    for (i = 0; i < 3; i++) if (bg[i]) { SDL_DestroyTexture(bg[i]); bg[i] = NULL; }
    SDL_DestroyRenderer(ren); SDL_DestroyWindow(win);
    ren = NULL; win = NULL;
}
static void window_close_all(void) { int i; for (i = 0; i < npads; i++) SDL_CloseGamepad(pads[i]); npads = 0; window_close(); SDL_Quit(); }
static void hints_sdl(void) {
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1"); SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1"); SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK, "1");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (getenv("TG_TEST")) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetAppMetadata("ThirdGear", VERSION, "thirdgear");
}
static void open_all(void) {
    hints_sdl();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) { fprintf(stderr, "ThirdGear: %s\n", SDL_GetError()); exit(1); }
    window_open();
    dlg_m = SDL_CreateMutex();
    music_start();
    pads_scan();
    res_list();
}
static void game_run(void) {
    char lib[1200], log[1200], over[1200], peers[1200], texs[1200];
    int st = 0, i;
    pid_t pid;
    Uint64 t0;
    int back = play == 1;
    play = 0;
    update_stop();
    setup_lib(lib, sizeof lib, built);
    snprintf(log, sizeof log, "%s/nfs3.log", logs); snprintf(over, sizeof over, "%s/Menus", built); tex_dir(texs, sizeof texs); snprintf(peers, sizeof peers, "%s/players.txt", settings);
    meet_peers(peers);
    meet_playing(1);
    /* everything is let go of first: the game wants the controllers, the sound and the screen for itself */
    for (i = 0; i < npads; i++) SDL_CloseGamepad(pads[i]);
    npads = 0;
    music_stop();
    window_close();
    SDL_Quit();
    t0 = (Uint64)time(NULL);
    if (!(pid = fork())) { execl(game_exe, game_exe, "--data", saves, "--settings", settings, "--log", log, "--overlay", over, "--textures", texs, "--peers", peers, "--gamelib", lib, root, (char *)NULL); _exit(127); }
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) ;
    meet_playing(0);
    if (!back && WIFEXITED(st) && !WEXITSTATUS(st)) { meet_stop(); exit(0); }
    open_all();
    conf_load(&port);                              /* the game's own menu changes some of them */
    note[0] = info[0] = 0;
    update_start();
    if (pid < 0 || WIFSIGNALED(st) || (WEXITSTATUS(st) && (Uint64)time(NULL) - t0 < 15))
        snprintf(note, sizeof note, "The game closed unexpectedly. Details are in nfs3.log in the Logs folder.");
    screen = S_HOME; focus_screen = -1; nav = 0;
    music_sync();
}

/* ======== tests: TG_TEST="w800 knext s/tmp/a.png ..." waits, presses keys, saves pictures ======== */
static char *test_p;
static Uint64 test_at;
static SDL_Joystick *test_js;
static void test_step(void) {
    while (test_p && *test_p && SDL_GetTicks() >= test_at) {
        char w[600], *e = strchr(test_p, ' ');
        size_t n = e ? (size_t)(e - test_p) : strlen(test_p);
        snprintf(w, sizeof w, "%.*s", (int)n, test_p);
        test_p += n; while (*test_p == ' ') test_p++;
        if (w[0] == 'w') test_at = SDL_GetTicks() + (Uint64)atoi(w + 1);
        else if (w[0] == 'k') { SDL_Event v; SDL_zero(v); v.type = SDL_EVENT_KEY_DOWN; v.key.key = SDL_GetKeyFromName(w + 1); v.key.down = true; SDL_PushEvent(&v); test_at = SDL_GetTicks() + 60; }
        else if (w[0] == 's') { SDL_Surface *s = SDL_RenderReadPixels(ren, NULL); SDL_SavePNG(s, w + 1); SDL_DestroySurface(s); }
        else if (w[0] == 'p') {                    /* a made-up controller */
            SDL_VirtualJoystickDesc d; SDL_INIT_INTERFACE(&d);
            d.type = SDL_JOYSTICK_TYPE_GAMEPAD; d.naxes = SDL_GAMEPAD_AXIS_COUNT; d.nbuttons = 21; d.name = "Test controller"; d.button_mask = (1u << 21) - 1; d.axis_mask = 63;
            test_js = SDL_OpenJoystick(SDL_AttachVirtualJoystick(&d));
        } else if (w[0] == 'b' || w[0] == 'r') SDL_SetJoystickVirtualButton(test_js, atoi(w + 1), w[0] == 'b');
        else if (w[0] == 'a') { int a = 0, v = 0; sscanf(w + 1, "%d:%d", &a, &v); SDL_SetJoystickVirtualAxis(test_js, a, (Sint16)v); }
        else if (w[0] == 't') { static char tx[200]; SDL_Event v; SDL_zero(v); snprintf(tx, sizeof tx, "%s", w + 1); v.type = SDL_EVENT_TEXT_INPUT; v.text.text = tx; SDL_PushEvent(&v); test_at = SDL_GetTicks() + 200; }
        else if (w[0] == 'q') quit = 1;
    }
}

/* ======== ======== */
/* Where everything is kept. Beside the AppImage in a folder that can be seen, "ThirdGear Data", or in the
 * usual place of Linux programs, ~/.local/share/ThirdGear. What exists already decides; else the player is
 * asked once. Versions up to 1.1 had it all in one NFS3 folder, hidden in portable use: it is copied over. */
static char beside[1100], usual[1100];
static int copy_file(const char *a, const char *b) {
    char buf[65536];
    size_t n;
    struct stat s;
    int ok = 1;
    FILE *f = fopen(a, "rb"), *o = f ? fopen(b, "wb") : NULL;
    if (!o) { if (f) fclose(f); return 0; }
    while ((n = fread(buf, 1, sizeof buf, f))) if (fwrite(buf, 1, n, o) != n) { ok = 0; break; }
    if (ferror(f)) ok = 0;
    fclose(f);
    if (fclose(o)) ok = 0;
    if (ok && !stat(a, &s)) { struct timespec t[2] = {s.st_atim, s.st_mtim}; utimensat(AT_FDCWD, b, t, 0); }
    return ok;
}
static int copy_tree(const char *a, const char *b) {
    char p[2400], q[2400];
    struct dirent *e;
    int ok = 1;
    DIR *d = opendir(a);
    if (!d) return 0;
    mkdir(b, 0755);
    while (ok && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(p, sizeof p, "%s/%s", a, e->d_name) >= (int)sizeof p || snprintf(q, sizeof q, "%s/%s", b, e->d_name) >= (int)sizeof q) { ok = 0; break; }
        ok = is_dir(p) ? copy_tree(p, q) : is_file(p) ? copy_file(p, q) : 1;
    }
    closedir(d);
    return ok;
}
static void parts_of(const char *b) {
    snprintf(base, sizeof base, "%s", b);
    snprintf(saves, sizeof saves, "%s/Saves", base); snprintf(settings, sizeof settings, "%s/Settings", base);
    snprintf(built, sizeof built, "%s/Built Game", base); snprintf(logs, sizeof logs, "%s/Logs", base);
}
static int old_data(const char *d) { char p[1400]; snprintf(p, sizeof p, "%s/port.txt", d); if (is_file(p)) return 1; snprintf(p, sizeof p, "%s/gamefolder.txt", d); return is_file(p); }
/* makes the folder, whole or not at all: the copy of an old one is complete before it takes its name */
static int make_data(const char *to, const char *old) {
    static const char *const set[] = {"port.txt", "launcher.txt", "gamefolder.txt", "online.txt"};
    char t[1300], p[2400], q[2400];
    struct dirent *e;
    DIR *d;
    int ok = 1;
    size_t i;
    snprintf(t, sizeof t, "%s", to); parent_of(t); mkdir(t, 0755);
    snprintf(t, sizeof t, "%s (copying)", to);
    for (i = 1; is_dir(t) && i < 50; i++) snprintf(t, sizeof t, "%s (copying %d)", to, (int)i + 1);      /* one left from a broken start stays as it is */
    if (mkdir(t, 0755)) return 0;
    parts_of(t);
    if (mkdir(saves, 0755) || mkdir(settings, 0755) || mkdir(built, 0755) || mkdir(logs, 0755)) return 0;
    if (old && (d = opendir(old))) {
        while (ok && (e = readdir(d))) {
            const char *n = e->d_name;
            if (!strcmp(n, ".") || !strcmp(n, "..") || !strcmp(n, "nfs3.log")) continue;
            snprintf(p, sizeof p, "%s/%s", old, n);
            if (!strcmp(n, "game") && is_dir(p)) {
                snprintf(p, sizeof p, "%s/game/gamelib.so", old); snprintf(q, sizeof q, "%s/gamelib.so", built);
                if (is_file(p) && copy_file(p, q)) { snprintf(p, sizeof p, "%s/game/setup.txt", old); snprintf(q, sizeof q, "%s/setup.txt", built); copy_file(p, q); }
                continue;                                  /* could it not be copied, it is only built again */
            }
            for (i = 0; i < 4 && strcmp(n, set[i]); i++) ;
            snprintf(q, sizeof q, "%s/%s", i < 4 ? settings : saves, n);
            ok = is_dir(p) ? copy_tree(p, q) : is_file(p) ? copy_file(p, q) : 1;
        }
        closedir(d);
    }
    if (!ok || rename(t, to)) return 0;
    parts_of(to);
    if (old) snprintf(info, sizeof info, "Your saves and settings were copied to %s. The old folder is not needed any more.", to == beside ? "the ThirdGear Data folder next to ThirdGear" : "ThirdGear's own folder");
    return 1;
}
/* 1: found or made; 0: the player is to choose; -1: nowhere to write */
static int find_data(void) {
    const char *e = getenv("TG_DATA"), *app = getenv("APPIMAGE"), *xdg;
    struct passwd *pw = getpwuid(getuid());
    char hid[1400], oldu[1200], dir[1100], p[1400];
    int can = 0, portable = 0;
    snprintf(home, sizeof home, "%s", pw && pw->pw_dir && pw->pw_dir[0] ? pw->pw_dir : getenv("HOME") ? getenv("HOME") : "/");
    if (!e && getenv("RECOMPLAUNCHER_DATA") && getenv("RECOMPLAUNCHER_DATA")[0] == '/') {
        parts_of(getenv("RECOMPLAUNCHER_DATA"));           /* it is there already; ours in it may not be */
        mkdir(getenv("RECOMPLAUNCHER_DATA"), 0755); mkdir(saves, 0755); mkdir(settings, 0755); mkdir(built, 0755); mkdir(logs, 0755); tex_dir(p, sizeof p); mkdir(p, 0755);
        return is_dir(saves) && is_dir(settings) && is_dir(built) && is_dir(logs) ? 1 : -1;
    }
    if (e) { if (is_dir(e)) { parts_of(e); return 1; } snprintf(beside, sizeof beside, "%s", e); return make_data(beside, NULL) ? 1 : -1; }
    xdg = app ? NULL : getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] == '/') { snprintf(usual, sizeof usual, "%s/ThirdGear", xdg); snprintf(oldu, sizeof oldu, "%s/NFS3", xdg); }
    else { snprintf(usual, sizeof usual, "%s/.local/share/ThirdGear", home); snprintf(oldu, sizeof oldu, "%s/.local/share/NFS3", home); }
    hid[0] = 0;
    if (app) {
        snprintf(dir, sizeof dir, "%s", app); parent_of(dir);
        snprintf(beside, sizeof beside, "%s/ThirdGear Data", dir);
        can = !access(dir, W_OK);
        snprintf(p, sizeof p, "%s.home", app);
        portable = is_dir(p);
        snprintf(hid, sizeof hid, "%s.home/.local/share/NFS3", app);
        if (is_dir(beside) && !access(beside, W_OK)) { parts_of(beside); goto found; }
        if (can && portable) return make_data(beside, old_data(hid) ? hid : NULL) ? 1 : -1;
    }
    if (is_dir(usual)) { parts_of(usual); goto found; }
    if (old_data(oldu) || !can) {
        snprintf(p, sizeof p, "%s", usual); parent_of(p);                       /* ~/.local/share may not be there yet */
        { char g[1400]; snprintf(g, sizeof g, "%s", p); parent_of(g); mkdir(g, 0755); mkdir(p, 0755); }
        return make_data(usual, old_data(oldu) ? oldu : NULL) ? 1 : -1;
    }
    return 0;
found:
    mkdir(saves, 0755); mkdir(settings, 0755); mkdir(built, 0755); mkdir(logs, 0755);
    return access(settings, W_OK) ? -1 : 1;
}

static void stick_nav(void) {                      /* stick and d-pad, repeating while held */
    static unsigned was;
    static Uint64 next;
    unsigned d = 0;
    int i;
    Uint64 t = SDL_GetTicks();
    for (i = 0; i < npads; i++) {
        int x = SDL_GetGamepadAxis(pads[i], SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(pads[i], SDL_GAMEPAD_AXIS_LEFTY);
        if (SDL_GetGamepadButton(pads[i], SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -18000) d |= N_UP;
        if (SDL_GetGamepadButton(pads[i], SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > 18000) d |= N_DOWN;
        if (SDL_GetGamepadButton(pads[i], SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -18000) d |= N_LEFT;
        if (SDL_GetGamepadButton(pads[i], SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > 18000) d |= N_RIGHT;
    }
    if (d && focused) {
        if (d != was) { nav |= d; next = t + 380; use_pad = 1; }
        else if (t >= next) { nav |= d; next = t + 110; }
    }
    was = d;
}

static void first_screen(void) {
    folder_load(); folder_given();
    music_sync();
    update_start();
    if (!getenv("TG_TEST") || getenv("TG_MEET_TEST")) meet_start(VERSION);
    meet_sync();
    if (root_state) { screen = S_FIRST; if (root[0]) snprintf(note, sizeof note, "%s", root_state == 2 ? "Your game folder is not where it was. Is its drive connected? Choose it again, or start ThirdGear again once it is there." : state_text(root_state)); }
    else if (!setup_ready(kit, built)) begin_setup();
    else if (conf_int(&mine, "skip", 0)) { screen = S_START; skip_at = SDL_GetTicks() + 1800; }
    else screen = S_HOME;
}

int main(int argc, char **argv) {
    int i, w, h, lastpx = 0;
    char *b;
    (void)argc;
    if ((b = realpath("/proc/self/exe", NULL))) { snprintf(self, sizeof self, "%s", b); snprintf(here, sizeof here, "%s", b); free(b); parent_of(here); }
    snprintf(assets, sizeof assets, "%s/../share/thirdgear", here); snprintf(kit, sizeof kit, "%s/../kit", here); snprintf(game_exe, sizeof game_exe, "%s/nfs3", here);
    if (getenv("TG_ASSETS")) snprintf(assets, sizeof assets, "%s", getenv("TG_ASSETS"));
    if (getenv("TG_KIT")) snprintf(kit, sizeof kit, "%s", getenv("TG_KIT"));
    if (getenv("TG_GAME")) snprintf(game_exe, sizeof game_exe, "%s", getenv("TG_GAME"));
    for (i = 1; i < argc; i++) if (!strcmp(argv[i], "--version")) { puts("ThirdGear " VERSION); return 0; }
    for (i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--game")) snprintf(game_given, sizeof game_given, "%s", argv[i + 1]);
    managed = getenv("RECOMPLAUNCHER") && getenv("RECOMPLAUNCHER")[0] == '1';
    if (getenv("APPIMAGE") && is_file(getenv("APPIMAGE"))) { char *r_ = realpath(getenv("APPIMAGE"), NULL); snprintf(app_path, sizeof app_path, "%s", r_ ? r_ : getenv("APPIMAGE")); free(r_); }
    i = find_data();
    if (i < 0) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ThirdGear", "ThirdGear cannot write its settings and saves. Is the drive full, or is this folder read-only?", NULL);
        return 1;
    }
    if (!ui_init(assets)) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ThirdGear", "This copy of ThirdGear is incomplete. Please download it again.", NULL); return 1; }
    test_p = getenv("TG_TEST");
    if (i) { conf_load(&mine); ensure_port(); }
    open_all();
    if (i) first_screen(); else screen = S_WHERE;

    while (!quit) {
        SDL_Event e;
        int any = 0;
        nav = 0; clicked = 0; mouse_moved = 0; wheel = 0;
        while (SDL_PollEvent(&e)) switch (e.type) {
            case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: quit = 1; break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED: focused = 1; break;
            case SDL_EVENT_WINDOW_FOCUS_LOST: focused = 0; break;
            case SDL_EVENT_MOUSE_MOTION: { float d = SDL_GetWindowPixelDensity(win); mx = e.motion.x * d / S; my = e.motion.y * d / S; if (e.motion.xrel != 0 || e.motion.yrel != 0) { mouse_moved = 1; use_pad = 0; } break; }
            case SDL_EVENT_MOUSE_BUTTON_DOWN: if (e.button.button == SDL_BUTTON_LEFT) { float d = SDL_GetWindowPixelDensity(win); mx = e.button.x * d / S; my = e.button.y * d / S; clicked = 1; mouse_moved = 1; use_pad = 0; any = 1; } break;
            case SDL_EVENT_MOUSE_WHEEL: wheel += e.wheel.y; break;
            case SDL_EVENT_KEY_DOWN:
                use_pad = 0; any = 1;
                if (screen == S_ENTRY) {           /* letters come as text */
                    if (e.key.key == SDLK_BACKSPACE) { entry_del(); entry_grid = 0; }
                    else if ((e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER) && !e.key.repeat) { if (entry_grid) nav |= N_OK; else entry_close(1); }      /* after the arrows: the key they chose; after typing: done */
                    else if (e.key.key == SDLK_ESCAPE) nav |= N_BACK;
                    else if (e.key.key == SDLK_UP) nav |= N_UP; else if (e.key.key == SDLK_DOWN) nav |= N_DOWN;
                    else if (e.key.key == SDLK_LEFT) nav |= N_LEFT; else if (e.key.key == SDLK_RIGHT) nav |= N_RIGHT;
                    if (nav & (N_UP | N_DOWN | N_LEFT | N_RIGHT)) entry_grid = 1;
                    break;
                }
                switch (e.key.key) {
                case SDLK_UP: nav |= N_UP; break; case SDLK_DOWN: case SDLK_TAB: nav |= N_DOWN; break;
                case SDLK_LEFT: nav |= N_LEFT; break; case SDLK_RIGHT: nav |= N_RIGHT; break;
                case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                    if (e.key.mod & SDL_KMOD_ALT) SDL_SetWindowFullscreen(win, !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN)); else if (!e.key.repeat) nav |= N_OK;
                    break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: nav |= N_BACK; if (screen == S_TEST) { nav = 0; screen = S_CTRL; } break;
                case SDLK_M: if (!e.key.repeat) toggle_mute(); break;
                case SDLK_F11: SDL_SetWindowFullscreen(win, !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN)); break;
                default: break;
                }
                break;
            case SDL_EVENT_TEXT_INPUT: if (screen == S_ENTRY && !(entry_grid && e.text.text[0] == ' ')) { entry_add(e.text.text); entry_grid = 0; } break;
            case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_REMOVED: pads_scan(); break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
                SDL_Gamepad *p = SDL_GetGamepadFromID(e.gbutton.which);
                int mineq = 0;
                for (i = 0; i < npads; i++) if (pads[i] == p) mineq = 1;
                if (!mineq || !focused) break;
                use_pad = 1; any = 1; glyph_type = SDL_GetGamepadType(p);
                snprintf(last_press, sizeof last_press, "%s", btn_name(p, e.gbutton.button));
                if (screen == S_TEST) break;
                if (e.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH || e.gbutton.button == SDL_GAMEPAD_BUTTON_START) nav |= N_OK;
                if (e.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) nav |= N_BACK;
                if (e.gbutton.button == SDL_GAMEPAD_BUTTON_NORTH) toggle_mute();
                break;
            }
            default: break;
        }
        if (screen != S_TEST) stick_nav();
        dlg_poll();
        if (screen == S_START && any) { screen = S_HOME; nav = 0; clicked = 0; }

        SDL_GetRenderOutputSize(ren, &w, &h);
        S = SDL_min((float)w / 1280, (float)h / 720); if (S < .4f) S = .4f;
        LW = (float)w / S; LH = (float)h / S;
        if (lastpx != (int)(S * 1000)) { lastpx = (int)(S * 1000); ui_reset(); }

        if (screen != focus_screen) { focus_screen = screen; count = 0; if (!focus_set) focus = screen == S_MEET ? (meet_was = meet_list(NULL, 0, NULL, NULL, NULL)) : 0; scroll = scroll_to = 0; sure = 0; nav &= ~(unsigned)N_OK; clicked = 0; }
        focus_set = 0;
        if (nav & N_UP) focus--;
        if (nav & N_DOWN) focus++;
        if (count) focus = (focus + count) % count;
        count = 0;
        if (screen == S_HOME) rt_sync();
        background();
        meet_looking(screen == S_MEET || screen == S_ENTRY);
        {
            int s = screen;
            switch (s) {
            case S_HOME: scr_home(); break; case S_FIRST: scr_first(); break; case S_BROWSE: scr_browse(); break; case S_SETUP: scr_setup(); break;
            case S_FAILED: scr_failed(); break; case S_GFX: scr_gfx(); break; case S_CTRL: scr_ctrl(); break; case S_TEST: scr_test(); break;
            case S_FOLDER: scr_folder(); break; case S_MUSIC: scr_music(); break; case S_START: scr_start(); break; case S_WHERE: scr_where(); break; case S_UPDATE: scr_update(); break; case S_MEET: scr_meet(); break; case S_ENTRY: scr_entry(); break; case S_CHEATS: scr_cheats(); break; case S_PACKS: scr_packs(); break; case S_HEAVY: scr_heavy(); break;
            }
            if (s == screen && nav & N_BACK) {
                if (s == S_ENTRY) entry_close(0);
                else if (s == S_GFX || s == S_CTRL || s == S_FOLDER || s == S_MEET || s == S_CHEATS) { screen = S_HOME; note[0] = 0; }
                else if (s == S_MUSIC || s == S_PACKS) { screen = S_GFX; note[0] = 0; }
                else if (s == S_UPDATE) { Update u; update_poll(&u); if (u.state != U_LOADING && u.state != U_READY) { screen = update_back; news_y = 0; } }
            }
        }
        SDL_SetRenderClipRect(ren, NULL);
        if (test_p) test_step();
        SDL_RenderPresent(ren);
        if (screen == S_HOME) update_finish();
        if (restart) do_restart();
        if (choice_made) {
            int k = choice_made;
            choice_made = 0;
            if (k == 2) { char p[1200]; snprintf(p, sizeof p, "%s", usual); parent_of(p); { char g[1200]; snprintf(g, sizeof g, "%s", p); parent_of(g); mkdir(g, 0755); mkdir(p, 0755); } }
            if (!make_data(k == 1 ? beside : usual, NULL)) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ThirdGear", "The folder could not be made. Is the drive full?", win); quit = 1; continue; }
            { int was = muted; conf_load(&mine); if (was) conf_seti(&mine, "mute", 1); }
            ensure_port();
            first_screen();
        }
        if (play) {                                /* the song fades out first */
            Uint64 t = SDL_GetTicks();
            music_on(0, 450);
            while (!music_silent() && SDL_GetTicks() - t < 900) { SDL_PumpEvents(); SDL_Delay(10); }
            SDL_Delay(60);
            game_run();
        }
        {   /* where drawing costs much processor time (no graphics card), draw less often: above all the set-up needs it */
            static clock_t was;
            clock_t now = clock();
            float ms = (float)(now - was) * 1000.0f / CLOCKS_PER_SEC;
            was = now;
            if (ms > 8) SDL_Delay((Uint32)SDL_min(screen == S_SETUP ? ms * 3 : ms, screen == S_SETUP ? 250.0f : 40.0f));
        }
        if (SDL_GetWindowFlags(win) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) SDL_Delay(100);
    }
    setup_cancel(); update_stop(); meet_stop();
    music_on(0, 150); { Uint64 t = SDL_GetTicks(); while (!music_silent() && SDL_GetTicks() - t < 300) SDL_Delay(10); }
    music_stop();
    window_close();
    SDL_Quit();
    return 0;
}
