/* ThirdGear launcher: updates.
 *
 * github.com/ottman006/ThirdGear/releases/latest points at the newest published release. Nothing is sent but
 * that request. A release holds ThirdGear.AppImage, its SHA-256 and the changelog (.github/workflows/build.yml).
 * The new AppImage is loaded beside the old one, checked, and takes its name; the old one stays as
 * <name>.old until the new one has started. */
#include <SDL3/SDL.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include "mbedtls/sha256.h"
#include "fetch.h"
#include "update.h"

#define HOME_PAGE "https://github.com/ottman006/ThirdGear"

static SDL_Mutex *m;
static SDL_Thread *thr;
static SDL_AtomicInt stop;
static Update st;
static char have[24], target[1100];

static const char *page(void) { const char *t = getenv("TG_UPDATE_TEST"); return t ? t : HOME_PAGE; }     /* tests: a stand-in */
static int allowed(const char *u) {
    static const char tail[] = ".githubusercontent.com";
    char host[256];
    size_t n;
    if (getenv("TG_UPDATE_TEST")) return 1;
    if (strncmp(u, "https://", 8) || sscanf(u + 8, "%255[^:/]", host) != 1 || strchr(host, '@')) return 0;
    n = strlen(host);
    return !strcasecmp(host, "github.com") || (n > sizeof tail - 1 && !strcasecmp(host + n - (sizeof tail - 1), tail));
}

static void set(int state, const char *err) {
    SDL_LockMutex(m);
    st.state = state;
    if (err) snprintf(st.error, sizeof st.error, "%s", err);
    SDL_UnlockMutex(m);
}
void update_poll(Update *u) {
    if (!m) { memset(u, 0, sizeof *u); return; }
    SDL_LockMutex(m); *u = st; SDL_UnlockMutex(m);
}

static int parts(const char *s, int *v) { v[0] = v[1] = v[2] = 0; return sscanf(s, "%d.%d.%d", &v[0], &v[1], &v[2]) >= 2; }
int update_newer(const char *a, const char *b) {
    int x[3], y[3], i;
    if (!parts(a, x)) return 0;
    if (!parts(b, y)) return 1;                          /* a test build: any release is offered */
    for (i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] > y[i];
    return 0;
}

static int going(void *u, long long got, long long all) {
    (void)u;
    SDL_LockMutex(m);
    st.mb = (double)got / 1e6; st.mb_all = all > 0 ? (double)all / 1e6 : 0;
    st.progress = all > 0 ? (float)((double)got / (double)all) : 0;
    SDL_UnlockMutex(m);
    return !SDL_GetAtomicInt(&stop);
}
static int keep_on(void *u, long long g, long long a) { (void)u; (void)g; (void)a; return !SDL_GetAtomicInt(&stop); }

/* the changelog's parts that are newer than this version */
static void news(const char *text, char *o, size_t size) {
    size_t n = 0;
    int on = 0;
    while (*text && n + 2 < size) {
        size_t l = strcspn(text, "\n"), k = l;
        char v[24];
        while (k && text[k - 1] == '\r') k--;
        if (!strncmp(text, "NFS3 Linux, version ", 20)) break;
        if (sscanf(text, "ThirdGear, version %23[0-9.]", v) == 1) {
            on = update_newer(v, have);
            if (!on) break;
            n += (size_t)snprintf(o + n, size - n, "%sVersion %s\n", n ? "\n" : "", v);
            if (n >= size) n = size - 1;
        } else if (on && !(k == 0 && n && (o[n - 1] == '\n' && (n < 2 || o[n - 2] == '\n')))) {
            if (n + k + 2 > size) break;
            memcpy(o + n, text, k); n += k; o[n++] = '\n';
        }
        text += l + (text[l] == '\n');
    }
    while (n && o[n - 1] == '\n') n--;
    o[n] = 0;
}

static int checker(void *a) {
    char url[600], v[24] = "", *t, *body;
    Fetch f;
    int r;
    (void)a;
    memset(&f, 0, sizeof f);
    snprintf(url, sizeof url, "%s/releases/latest", page());
    f.url = url; f.progress = keep_on;
    r = fetch(&f);
    if (r < 0) { set(U_FAILED, f.err); return 0; }
    if ((t = strstr(f.location, "/releases/tag/v"))) sscanf(t + 15, "%23[0-9.]", v);
    if (!v[0] || !update_newer(v, have)) { set(U_NONE, ""); return 0; }
    body = (char *)malloc(65536);
    memset(&f, 0, sizeof f);
    snprintf(url, sizeof url, "%s/releases/download/v%s/ThirdGear-changelog-v%s.txt", page(), v, v);
    f.url = url; f.buf = body; f.cap = 65536; f.progress = keep_on;
    r = body ? fetch_follow(&f, allowed) : -1;
    SDL_LockMutex(m);
    snprintf(st.version, sizeof st.version, "%s", v);
    st.news[0] = 0;
    if (r == 200) news(body, st.news, sizeof st.news);
    st.state = U_FOUND;
    SDL_UnlockMutex(m);
    free(body);
    return 0;
}

static int file_sha(const char *p, char *hex) {
    unsigned char b[65536], h[32];
    mbedtls_sha256_context c;
    FILE *f = fopen(p, "rb");
    size_t n;
    int i, ok;
    if (!f) return 0;
    mbedtls_sha256_init(&c); mbedtls_sha256_starts(&c, 0);
    while ((n = fread(b, 1, sizeof b, f))) mbedtls_sha256_update(&c, b, n);
    ok = !ferror(f);
    fclose(f);
    mbedtls_sha256_finish(&c, h); mbedtls_sha256_free(&c);
    for (i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
    return ok;
}

static const char *install(void) {
    static char err[300];
    char url[600], part[1200], old[1200], want[300] = "", got[65], v[24], head[11] = "";
    struct stat s;
    struct statvfs vf;
    Fetch f;
    int r;
    SDL_LockMutex(m); snprintf(v, sizeof v, "%s", st.version); SDL_UnlockMutex(m);
    if (stat(target, &s) || !S_ISREG(s.st_mode)) return "ThirdGear's own file was not found. Was it moved while it ran?";
    snprintf(part, sizeof part, "%s.part", target); snprintf(old, sizeof old, "%s.old", target);

    memset(&f, 0, sizeof f);
    snprintf(url, sizeof url, "%s/releases/download/v%s/ThirdGear.AppImage.sha256", page(), v);
    f.url = url; f.buf = want; f.cap = sizeof want; f.progress = keep_on;
    r = fetch_follow(&f, allowed);
    if (r != 200 || strspn(want, "0123456789abcdef") != 64) {
        if (r < 0) snprintf(err, sizeof err, "%s", f.err); else snprintf(err, sizeof err, "The release is not complete yet. Please try again later.");
        return err;
    }
    want[64] = 0;

    unlink(part);
    memset(&f, 0, sizeof f);
    if (!(f.to = fopen(part, "wb"))) return "ThirdGear cannot write in the folder that it is in. Move it to a folder of yours, or get the new version from the web page.";
    if (!statvfs(part, &vf) && (double)vf.f_bavail * (double)vf.f_frsize < 200e6) { fclose(f.to); unlink(part); return "There is not enough free space for the new version. It needs about 200 MB for a moment."; }
    snprintf(url, sizeof url, "%s/releases/download/v%s/ThirdGear.AppImage", page(), v);
    f.url = url; f.progress = going;
    r = fetch_follow(&f, allowed);
    if (fflush(f.to) || fsync(fileno(f.to))) r = r == 200 ? -2 : r;
    if (fclose(f.to) && r == 200) r = -2;
    if (r != 200) {
        unlink(part);
        if (SDL_GetAtomicInt(&stop)) return "";
        snprintf(err, sizeof err, "%s", r == -2 ? "The new version could not be saved. Is the drive full?" : r < 0 ? f.err : "The new version could not be downloaded. Please try again later.");
        return err;
    }
    if (!file_sha(part, got) || strcmp(got, want)) { unlink(part); return "The download was damaged, so it was thrown away. Please try again."; }
    { FILE *h = fopen(part, "rb"); if (h) { if (fread(head, 1, 10, h) != 10) head[0] = 0; fclose(h); } }
    if (memcmp(head, "\177ELF", 4) || memcmp(head + 8, "AI", 2)) { unlink(part); return "The download is not an AppImage, so it was thrown away."; }
    if (chmod(part, (s.st_mode & 0777) | 0700)) { unlink(part); return "The new version could not be made executable."; }

    unlink(old);
    if (rename(target, old)) { unlink(part); return "The old version could not be put aside. Nothing was changed."; }
    if (rename(part, target)) { int e = rename(old, target); unlink(part); return e ? "The new version could not be put in place. Your old one is beside it and ends in .old." : "The new version could not be put in place. Nothing was changed."; }
    return NULL;
}
static int installer(void *a) {
    const char *e = install();
    (void)a;
    if (!e) set(U_READY, ""); else if (!e[0]) set(U_FOUND, ""); else set(U_FAILED, e);
    return 0;
}

static void begin(SDL_ThreadFunction fn, int state) {
    if (!m) m = SDL_CreateMutex();
    update_stop();
    SDL_SetAtomicInt(&stop, 0);
    SDL_LockMutex(m); st.state = state; st.error[0] = 0; st.progress = 0; st.mb = st.mb_all = 0; SDL_UnlockMutex(m);
    if (!(thr = SDL_CreateThread(fn, "update", NULL))) set(U_FAILED, "The update could not be started.");
}
void update_check(const char *h) { Update u; update_poll(&u); if (u.state == U_CHECKING || u.state == U_LOADING) return; snprintf(have, sizeof have, "%s", h); begin(checker, U_CHECKING); }
void update_install(const char *app) { snprintf(target, sizeof target, "%s", app); begin(installer, U_LOADING); }
void update_stop(void) { if (thr) { SDL_SetAtomicInt(&stop, 1); SDL_WaitThread(thr, NULL); thr = NULL; } }
