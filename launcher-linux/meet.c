/* ThirdGear launcher: finds other ThirdGears.
 *
 * Every three seconds a small message goes out on each network of this PC (UDP 21799), to the PCs that
 * Tailscale knows, and to the saved friends: the name the player chose, the version, and whether the game is
 * running. Nothing else about the PC or the player. Whoever hears it answers. The races themselves are the
 * game's own (src/runtime/win_sock.c). It goes on while the game runs. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "meet.h"

#define PORT 21799
#define MAXF 64
#define MAXT 32
#define MAXS 8
enum { ASK = 1, ANSWER, BYE };

typedef struct { char magic[4]; uint8_t proto, kind, playing, zero; uint8_t id[8]; char version[12], name[32]; } Msg;      /* 60 bytes */
typedef struct { uint8_t id[8]; Found f; long long seen; } Seen;

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t th;
static int running, quit_, fd = -1;
static uint8_t me[8];
static char my_name[32], my_version[12];
static int visible = 1, playing, want_ts, ts_state, now_, looking;
static Seen seen[MAXF];
static int nseen;
static uint32_t ts[MAXT], fr[MAXS];
static int nts, nfr;
static char fr_name[MAXS][100];
static long long t_begin;

static long long ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

static int nets(uint32_t *ip, uint32_t *mask, int max) {
    struct ifaddrs *a = NULL, *i;
    int n = 0;
    if (getenv("NFS_LOOPBACK")) { ip[0] = 0x7F000001; mask[0] = 0xFF000000; return 1; }      /* tests */
    if (getifaddrs(&a)) return 0;
    for (i = a; i && n < max; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_netmask || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        ip[n] = ntohl(((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr.s_addr);
        mask[n++] = i->ifa_flags & IFF_BROADCAST ? ntohl(((struct sockaddr_in *)(void *)i->ifa_netmask)->sin_addr.s_addr) : 0xFFFFFFFFu;
    }
    freeifaddrs(a);
    return n;
}
static int is_near(uint32_t ip, const uint32_t *n, const uint32_t *m, int k) { int i; for (i = 0; i < k; i++) if (m[i] < 0xFFFFFFFEu && !((ip ^ n[i]) & m[i])) return 1; return 0; }
static int is_mine(uint32_t ip, const uint32_t *n, int k) { int i; for (i = 0; i < k; i++) if (ip == n[i]) return 1; return 0; }

static void say(uint32_t ip, int kind) {
    struct sockaddr_in a;
    Msg m;
    memset(&m, 0, sizeof m);
    memcpy(m.magic, "TGHI", 4); m.proto = 1; m.kind = (uint8_t)kind;
    memcpy(m.id, me, 8);
    pthread_mutex_lock(&mx);
    m.playing = (uint8_t)playing;
    if (visible) { memcpy(m.version, my_version, sizeof m.version); memcpy(m.name, my_name, sizeof m.name); }       /* no name: asks, but is not listed */
    pthread_mutex_unlock(&mx);
    memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(PORT); a.sin_addr.s_addr = htonl(ip);
    (void)!sendto(fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&a, sizeof a);
}
static void call(int kind) {
    uint32_t n[16], m[16], t[MAXT + MAXS];
    int k = nets(n, m, 16), i, j, nt = 0;
    for (i = 0; i < k; i++) {
        uint32_t to = n[i] | ~m[i];
        if (m[i] >= 0xFFFFFFFEu) continue;
        for (j = 0; j < i && (n[j] | ~m[j]) != to; j++) ;
        if (j == i) say(to, kind);
    }
    pthread_mutex_lock(&mx);
    for (i = 0; i < nts && want_ts; i++) t[nt++] = ts[i];
    for (i = 0; i < nfr; i++) { for (j = 0; j < nt && t[j] != fr[i]; j++) ; if (j == nt && fr[i]) t[nt++] = fr[i]; }
    pthread_mutex_unlock(&mx);
    for (i = 0; i < nt; i++) if (!is_mine(t[i], n, k) && !is_near(t[i], n, m, k)) say(t[i], kind);
}

/* Through the firewalls: an answer to what this PC said itself is let in, an unasked call is not. While the
 * Multiplayer screen is open a word goes to each address of this PC's networks, and the other PC does the same. */
static void knock(void) {
    static uint32_t at;
    static long long pause;
    uint32_t n[16], m[16];
    int k, p;
    if (!looking || ms() < pause) return;
    k = nets(n, m, 16);
    for (p = 0; p < 20; p++, at++) {
        uint32_t net = at >> 8, ip;
        if (net >= (uint32_t)k || net >= 4) { at = 0; pause = ms() + 3000; return; }
        if (m[net] >= 0xFFFFFFFEu || getenv("NFS_LOOPBACK")) { at |= 255; continue; }
        ip = (n[net] & 0xFFFFFF00u) | (at & 255);
        if (((ip ^ n[net]) & m[net]) || ip == n[net] || ip == (n[net] & m[net]) || ip == (n[net] | ~m[net])) continue;
        say(ip, ASK);
    }
}
/* those already found are kept: their firewalls forget after half a minute */
static void keep(void) {
    uint32_t t[MAXF];
    int i, n = 0;
    struct in_addr a;
    pthread_mutex_lock(&mx);
    for (i = 0; i < nseen; i++) if (inet_aton(seen[i].f.ip, &a)) t[n++] = ntohl(a.s_addr);
    pthread_mutex_unlock(&mx);
    for (i = 0; i < n; i++) say(t[i], ASK);
}

static void hear(void) {
    Msg m;
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    ssize_t r;
    while ((r = recvfrom(fd, &m, sizeof m, MSG_DONTWAIT, (struct sockaddr *)&a, &l)) >= 0) {
        uint32_t ip = ntohl(a.sin_addr.s_addr), n[16], k[16];
        int i, j, c;
        l = sizeof a;
        if (r != (ssize_t)sizeof m || memcmp(m.magic, "TGHI", 4) || m.proto != 1 || !memcmp(m.id, me, 8) || m.kind < ASK || m.kind > BYE) continue;
        m.name[sizeof m.name - 1] = m.version[sizeof m.version - 1] = 0;
        for (i = j = 0; m.name[i]; i++) if ((unsigned char)m.name[i] >= ' ' && m.name[i] != 127) m.name[j++] = m.name[i];
        m.name[j] = 0;
        for (i = 0; m.version[i]; i++) if (!strchr("0123456789.abcdefghijklmnopqrstuvwxyz-", m.version[i])) m.version[i] = '?';
        c = nets(n, k, 16);
        pthread_mutex_lock(&mx);
        for (i = 0; i < nseen && memcmp(seen[i].id, m.id, 8); i++) ;
        if (m.kind == BYE || !m.name[0]) { if (i < nseen) seen[i] = seen[--nseen]; }
        else if (i < MAXF) {
            int far = !is_near(ip, n, k, c);
            if (i == nseen) { nseen++; memset(&seen[i], 0, sizeof seen[i]); memcpy(seen[i].id, m.id, 8); seen[i].f.far = 2; }
            if (far <= seen[i].f.far || ms() - seen[i].seen > 7000) {      /* heard both ways: the near one counts */
                struct in_addr x; x.s_addr = htonl(ip);
                snprintf(seen[i].f.ip, sizeof seen[i].f.ip, "%s", inet_ntoa(x));
                seen[i].f.far = far;
                seen[i].seen = ms();
            }
            snprintf(seen[i].f.name, sizeof seen[i].f.name, "%s", m.name); snprintf(seen[i].f.version, sizeof seen[i].f.version, "%s", m.version);
            seen[i].f.playing = m.playing != 0;
        }
        pthread_mutex_unlock(&mx);
        if (m.kind == ASK) say(ip, ANSWER);
    }
}

/* the PCs of the player's Tailscale network: Linux and Windows ones, not phones and not exit servers */
static void look_tailscale(void) {
    FILE *f = popen("timeout 5 tailscale status --json 2>/dev/null", "r");
    char *b = (char *)malloc(1 << 20), *p, *q;
    size_t n = f && b ? fread(b, 1, (1 << 20) - 1, f) : 0;
    uint32_t t[MAXT];
    int k = 0, ok;
    if (f) pclose(f);
    if (!b) return;
    b[n] = 0;
    ok = strstr(b, "\"BackendState\"") && (strstr(b, "\"Running\""));
    for (p = strstr(b, "\"Peer\""); ok && p && k < MAXT && (p = strstr(p, "\"HostName\"")); p++) {
        char *e = strstr(p + 1, "\"HostName\""), *os = strstr(p, "\"OS\""), *ip = strstr(p, "\"TailscaleIPs\""), *u = strstr(p, "\"User\"");
        unsigned A, B, C, D;
        if (!e) e = u && u > ip ? u : b + n;
        if (!os || os > e || !ip || ip > e) continue;
        os = strchr(os + 4, '"');
        if (!os || (strncmp(os, "\"linux\"", 7) && strncmp(os, "\"windows\"", 9))) continue;
        if ((q = strchr(ip, '[')) && (q = strchr(q, '"')) && sscanf(q + 1, "%u.%u.%u.%u", &A, &B, &C, &D) == 4 && A == 100 && (B & 0xC0) == 64 && B < 256 && C < 256 && D < 256)
            t[k++] = A << 24 | B << 16 | C << 8 | D;
    }
    free(b);
    pthread_mutex_lock(&mx);
    ts_state = ok ? TS_ON : TS_NONE; nts = k; memcpy(ts, t, sizeof t);
    pthread_mutex_unlock(&mx);
}
static void look_friends(void) {
    char a[MAXS][100];
    uint32_t r[MAXS];
    int n, i;
    pthread_mutex_lock(&mx); n = nfr; memcpy(a, fr_name, sizeof a); pthread_mutex_unlock(&mx);
    for (i = 0; i < n; i++) {
        struct addrinfo h, *x = NULL;
        memset(&h, 0, sizeof h); h.ai_family = AF_INET; h.ai_socktype = SOCK_DGRAM;
        r[i] = !getaddrinfo(a[i], NULL, &h, &x) && x ? ntohl(((struct sockaddr_in *)(void *)x->ai_addr)->sin_addr.s_addr) : 0;
        if (x) freeaddrinfo(x);
    }
    pthread_mutex_lock(&mx);
    if (n == nfr && !memcmp(a, fr_name, sizeof a)) memcpy(fr, r, sizeof(uint32_t) * (size_t)n);
    pthread_mutex_unlock(&mx);
}

static void *side(void *u) {                             /* the slow look-ups, so that the answers never wait for them */
    long long t = 0;
    (void)u;
    while (!quit_) {
        if (now_ || ms() - t > 30000) {
            int w;
            now_ = 0; t = ms();
            look_friends();
            pthread_mutex_lock(&mx); w = want_ts; if (!w) { ts_state = TS_OFF; nts = 0; } pthread_mutex_unlock(&mx);
            if (w) look_tailscale();
        }
        usleep(100000);
    }
    return NULL;
}
static void *loop(void *u) {
    long long t = 0;
    pthread_t s;
    int have = !pthread_create(&s, NULL, side, NULL);
    (void)u;
    while (!quit_) {
        struct pollfd p = {fd, POLLIN, 0};
        int i;
        if (ms() - t > 3000) { t = ms(); call(ASK); keep(); }
        knock();
        if (poll(&p, 1, 200) > 0) hear();
        pthread_mutex_lock(&mx);
        for (i = 0; i < nseen; ) if (ms() - seen[i].seen > 11000) seen[i] = seen[--nseen]; else i++;
        pthread_mutex_unlock(&mx);
    }
    call(BYE);
    if (have) pthread_join(s, NULL);
    return NULL;
}

void meet_start(const char *version) {
    struct sockaddr_in a;
    int one = 1;
    if (running) return;
    snprintf(my_version, sizeof my_version, "%s", version);
    if (getrandom(me, 8, 0) != 8) { long long t = ms() ^ getpid(); memcpy(me, &t, 8); }
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(PORT);
    if (bind(fd, (struct sockaddr *)&a, sizeof a)) { close(fd); fd = -1; return; }
    quit_ = 0; now_ = 1; t_begin = ms();
    running = !pthread_create(&th, NULL, loop, NULL);
}
void meet_set(const char *name, int vis, int tail, const char *const *friends, int n) {
    int i;
    pthread_mutex_lock(&mx);
    memset(my_name, 0, sizeof my_name); snprintf(my_name, sizeof my_name, "%s", name);
    for (i = (int)strlen(my_name); i && (my_name[i - 1] & 0xC0) == 0x80 && strlen(name) >= sizeof my_name; ) my_name[--i] = 0;      /* no half letter at the end */
    visible = vis; want_ts = tail;
    memset(fr_name, 0, sizeof fr_name); memset(fr, 0, sizeof fr);
    for (nfr = 0; nfr < n && nfr < MAXS; nfr++) snprintf(fr_name[nfr], sizeof fr_name[0], "%s", friends[nfr]);
    now_ = 1;
    pthread_mutex_unlock(&mx);
}
void meet_looking(int on) { looking = on; }
void meet_playing(int on) { pthread_mutex_lock(&mx); playing = on; pthread_mutex_unlock(&mx); }
void meet_stop(void) { if (!running) return; quit_ = 1; pthread_join(th, NULL); close(fd); fd = -1; running = 0; }

static int order(const void *a, const void *b) { const Found *x = (const Found *)a, *y = (const Found *)b; return x->far != y->far ? x->far - y->far : strcasecmp(x->name, y->name); }
int meet_list(Found *f, int max, int *tstate, int *tpcs, int *sec) {
    int i;
    pthread_mutex_lock(&mx);
    for (i = 0; f && i < nseen && i < max; i++) f[i] = seen[i].f;
    if (!f) i = nseen;
    if (tstate) *tstate = ts_state;
    if (tpcs) *tpcs = nts;
    if (sec) *sec = running ? (int)((ms() - t_begin) / 1000) : -1;
    pthread_mutex_unlock(&mx);
    if (f) qsort(f, (size_t)i, sizeof *f, order);
    return i;
}
int meet_friend(const char *address, Found *f) {
    int i, j, r = 0;
    pthread_mutex_lock(&mx);
    for (i = 0; i < nfr; i++) if (!strcmp(fr_name[i], address)) for (j = 0; j < nseen; j++) {
        struct in_addr x; x.s_addr = htonl(fr[i]);
        if (fr[i] && !strcmp(seen[j].f.ip, inet_ntoa(x))) { *f = seen[j].f; r = 1; }
    }
    pthread_mutex_unlock(&mx);
    return r;
}
void meet_peers(const char *file) {
    uint32_t t[MAXT + MAXS + MAXF];
    int i, j, n = 0;
    FILE *f;
    pthread_mutex_lock(&mx);
    for (i = 0; i < nseen && n < 24; i++) {              /* those on the screen first: the game speaks to them at once */
        struct in_addr a;
        uint32_t ip;
        if (!inet_aton(seen[i].f.ip, &a)) continue;
        ip = ntohl(a.s_addr);
        for (j = 0; j < n && t[j] != ip; j++) ;
        if (j == n) t[n++] = ip;
    }
    for (i = 0; i < nfr; i++) { for (j = 0; j < n && t[j] != fr[i]; j++) ; if (j == n && fr[i]) t[n++] = fr[i]; }
    for (i = 0; i < nts && want_ts; i++) { for (j = 0; j < n && t[j] != ts[i]; j++) ; if (j == n) t[n++] = ts[i]; }
    pthread_mutex_unlock(&mx);
    if (!(f = fopen(file, "w"))) return;
    for (i = 0; i < n; i++) fprintf(f, "%u.%u.%u.%u\n", t[i] >> 24, t[i] >> 16 & 255, t[i] >> 8 & 255, t[i] & 255);
    fclose(f);
}
