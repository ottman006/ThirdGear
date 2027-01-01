/* ThirdGear: "Unlock everything" in the launcher (unlock_all in port.txt).
 *
 *   0x6fd2a8, bits 0-4   the cars won: El Nino, CLK-GTR, XJR-15, pursuit Diablo SV, pursuit El Nino
 *   0x6fd2ac             Empire City won
 *
 * What was really won stays apart. config.dat is a copy of the memory from 0x6fbb40: as it is read the prizes
 * are added, as it is written the real ones take their place. During a race and until the menus are back (when
 * the game gives the prizes, 0x44e1a0) the memory holds the real ones, so a prize is won, announced and saved
 * as ever. */
#include <stdio.h>
#include <string.h>
#include "plat.h"
#include "rt.h"
#include "x86.h"

#define CARS 0x6fd2a8u
#define EMPIRE 0x6fd2acu
#define CONF 0x6fbb40u
#define CONF_SIZE 0x20f0u
#define ALL 0x1fu

static int g_ready, g_unlock;
static int g_open = 1;                   /* the memory holds everything, not only what was won */
static uint8_t g_cars;                   /* really won */
static uint32_t g_empire;

static void init(void) {
    if (g_ready) return;
    g_ready = 1;
    g_unlock = rt_cfg_int("unlock_all", 0) != 0;
    if (g_unlock) rt_log("unlock: everything unlocked");
}

static int named(const char *path, const char *file) {
    size_t n = strlen(path), k = strlen(file);
    return n > k && (path[n - k - 1] == '/' || path[n - k - 1] == '\\') && !strcmp(path + n - k, file);
}

int unlock_is_config(const char *path) { init(); return g_unlock && named(path, "config.dat"); }

void unlock_config_read(uint8_t *b, size_t n) {
    if (n != CONF_SIZE) return;
    g_cars = b[CARS - CONF] & ALL;
    g_empire = b[EMPIRE - CONF] != 0;
    b[CARS - CONF] |= ALL;
    b[EMPIRE - CONF] = 1;
    g_open = 1;
    rt_log("unlock: won so far: cars %02x, Empire City %s", g_cars, g_empire ? "yes" : "no");
}
/* b is a copy of what goes to the file */
void unlock_config_write(uint8_t *b, size_t n) {
    if (n != CONF_SIZE) return;
    if (!g_open) { g_cars = b[CARS - CONF] & ALL; g_empire = b[EMPIRE - CONF] != 0; return; }
    b[CARS - CONF] = (uint8_t)((b[CARS - CONF] & ~ALL) | g_cars);
    b[EMPIRE - CONF] = (uint8_t)g_empire;
}

/* at each presented frame */
void unlock_frame(void) {
    static int race_frames, menu_frames;
    if (!g_ready || !x86_mem || !g_unlock) return;
    if (rt_race_display) { race_frames++; menu_frames = 0; } else { menu_frames++; race_frames = 0; }
    if (g_open && race_frames == 30) {       /* the race is loaded: the real ones back */
        ST8(CARS, (uint8_t)((LD8(CARS) & ~ALL) | g_cars));
        ST32(EMPIRE, g_empire);
        g_open = 0;
    } else if (!g_open && menu_frames == 20) {
        uint8_t won = LD8(CARS) & ALL;
        if (won != g_cars || (LD32(EMPIRE) != 0) != (g_empire != 0)) rt_log("unlock: now won: cars %02x, Empire City %s", won, LD32(EMPIRE) ? "yes" : "no");
        g_cars = won; g_empire = LD32(EMPIRE) != 0;
        g_open = 1;
    }
    if (g_open && menu_frames && ((LD8(CARS) & ALL) != ALL || !LD32(EMPIRE))) {
        ST8(CARS, LD8(CARS) | ALL);
        ST32(EMPIRE, 1);
        ST16(0x556392u, 1); ST16(0x55637eu, 0x6e);       /* the track in the list, as 0x442b60 puts it there */
    }
}
