/* ThirdGear: the Connect Players menu. Serial, modem and RaceNet (EA's service, long gone) are taken out, and
 * "Network (IPX)" and "(TCP)" get names that say what they do here. The changed copies are made from the
 * player's own files at each start, in a folder of ThirdGear's (--overlay); the game folder stays as it is. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plat.h"
#include "rt.h"

char g_overlay[1024];

static const struct { const char *ext, *s[5]; } words[] = {     /* text numbers 1234 to 1237, and 1464 */
    {"eng", {"Finds players on your network, and your friends, by itself.", "LAN and friends", "Connect to another PC by typing its address.", "By address", "LAN AND FRIENDS"}},
    {"fre", {"Trouve seul les joueurs de votre réseau et vos amis.", "Réseau et amis", "Connexion à un autre PC en tapant son adresse.", "Par adresse", "RESEAU ET AMIS"}},
    {"ger", {"Findet Spieler im Netzwerk und Freunde von selbst.", "LAN und Freunde", "Mit einem anderen PC über seine Adresse verbinden.", "Per Adresse", "LAN UND FREUNDE"}},
    {"ita", {"Trova da solo i giocatori in rete e i tuoi amici.", "LAN e amici", "Connessione a un altro PC digitando il suo indirizzo.", "Per indirizzo", "LAN E AMICI"}},
    {"spa", {"Encuentra solo a los jugadores de tu red y a tus amigos.", "LAN y amigos", "Conectar con otro PC escribiendo su dirección.", "Por dirección", "LAN Y AMIGOS"}},
    {"swe", {"Hittar spelare i nätverket och vänner av sig själv.", "LAN och vänner", "Anslut till en annan dator med dess adress.", "Via adress", "LAN OCH VÄNNER"}},
};
static const int which[5] = {1234, 1235, 1236, 1237, 1464};
#define TEXTS 1955

static uint8_t *slurp(const char *rel, long *n) {
    char p[1300];
    FILE *f;
    uint8_t *b = NULL;
    snprintf(p, sizeof p, "%s/%s", g_host_root, rel);
    rt_fix_case(p, strlen(g_host_root));
    if (!(f = fopen(p, "rb"))) return NULL;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    if (*n > 0 && *n < 1 << 20 && (b = (uint8_t *)calloc(1, (size_t)*n + 1)) && fread(b, 1, (size_t)*n, f) != (size_t)*n) { free(b); b = NULL; }
    fclose(f);
    return b;
}
static int put(const char *name, const void *b, size_t n) {
    char p[1200];
    FILE *f;
    int ok;
    snprintf(p, sizeof p, "%s/%s", g_overlay, name);
    if (!(f = fopen(p, "wb"))) return 0;
    ok = fwrite(b, 1, n, f) == n;
    if (fclose(f)) ok = 0;
    if (!ok) remove(p);
    return ok;
}
static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int text_file(const char *ext, const char *const *s) {
    char rel[60], name[20];
    long n = 0;
    uint8_t *d, *o;
    size_t at = TEXTS * 4;
    int i, k, ok = 0;
    snprintf(rel, sizeof rel, "fedata/text/text.%s", ext); snprintf(name, sizeof name, "text.%s", ext);
    if (!(d = slurp(rel, &n))) return 0;
    o = (uint8_t *)malloc((size_t)n + 1024);
    if (o && n > TEXTS * 4 && u32(d) == TEXTS * 4) {
        for (i = 0; i < TEXTS; i++) {
            uint32_t a = u32(d + 4 * i);
            if (a >= (uint32_t)n) break;
            o[4 * i] = (uint8_t)at; o[4 * i + 1] = (uint8_t)(at >> 8); o[4 * i + 2] = (uint8_t)(at >> 16); o[4 * i + 3] = (uint8_t)(at >> 24);
            for (k = 0; k < 5 && which[k] != i; k++) ;
            if (k == 5) { size_t l = strlen((char *)d + a) + 1; if (at + l > (size_t)n + 512) break; memcpy(o + at, d + a, l); at += l; }
            else {                                       /* the file is Latin-1 */
                const uint8_t *u = (const uint8_t *)s[k];
                for (; *u; u++) o[at++] = u[0] == 0xC3 && u[1] ? (uint8_t)(*++u + 0x40) : *u;
                o[at++] = 0;
            }
        }
        ok = i == TEXTS && put(name, o, at);
    }
    free(o); free(d);
    return ok;
}

static int menu_file(void) {
    long n = 0;
    char *d = (char *)slurp("fedata/menus/connect.mnu", &n), *o, *p, *tcp = NULL, *ipx = NULL;
    size_t at = 0, ntcp = 0, nipx = 0;
    int ok;
    if (!d) return 0;
    for (p = strstr(d, "[button]"); p; ) {
        char *e = strchr(p + 1, '['), *c;
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if ((c = strstr(p, "codelink=tcp")) && c < p + l) { tcp = p; ntcp = l; }
        if ((c = strstr(p, "codelink=ipx")) && c < p + l) { ipx = p; nipx = l; }
        p = e ? strstr(e, "[button]") : NULL;
    }
    o = (char *)malloc((size_t)n + 64);
    if (!tcp || !ipx || !o) { free(d); free(o); return 0; }
    for (p = d; *p; ) {
        char *e = *p == '[' ? strchr(p + 1, '[') : strchr(p, '['), *c;
        size_t l = e ? (size_t)(e - p) : strlen(p);
        static const char *const gone[] = {"codelink=modem", "codelink=serial", "codelink=racenet"};
        int i, skip = 0;
        for (i = 0; i < 3; i++) if ((c = strstr(p, gone[i])) && c < p + l) skip = 1;
        if (!skip) {
            const char *from = p == tcp ? ipx : p == ipx ? tcp : p;      /* the one that finds by itself comes first */
            size_t m = p == tcp ? nipx : p == ipx ? ntcp : l;
            char *y;
            memcpy(o + at, from, m); o[at + m] = 0;
            if ((p == tcp || p == ipx) && (y = strstr(o + at, "ypos="))) y[5] = p == tcp ? '2' : '3';
            at += m;
        }
        p += l;
    }
    ok = put("connect.mnu", o, at);
    free(d); free(o);
    return ok;
}

void menu_patch(void) {
    size_t i;
    int n = 0;
    if (!g_overlay[0]) return;
    plat_mkdir(g_overlay);
    for (i = 0; i < sizeof words / sizeof words[0]; i++) n += text_file(words[i].ext, words[i].s);
    if (!menu_file()) { char p[1200]; snprintf(p, sizeof p, "%s/connect.mnu", g_overlay); remove(p); }
    rt_log("menu: %d languages and Connect Players made in %s", n, g_overlay);
}

/* the changed copy of a game file (\fedata\..., any capitals), if there is one */
int menu_overlay(const char *rel, char *out, size_t size) {
    static const char a[] = "\\fedata\\text\\text.", b[] = "\\fedata\\menus\\connect.mnu";
    char low[64];
    size_t i, n = strlen(rel);
    FILE *f;
    if (!g_overlay[0] || n >= sizeof low) return 0;
    for (i = 0; i <= n; i++) low[i] = (char)(rel[i] >= 'A' && rel[i] <= 'Z' ? rel[i] + 32 : rel[i] == '/' ? '\\' : rel[i]);
    if (strncmp(low, a, sizeof a - 1) && strcmp(low, b)) return 0;
    snprintf(out, size, "%s/%s", g_overlay, strrchr(low, '\\') + 1);
    if (!(f = fopen(out, "rb"))) return 0;
    fclose(f);
    return 1;
}
