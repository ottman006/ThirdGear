/* PC reference build entry point (Windows and Linux).
 * Usage: nfs3 [--fullscreen | --windowed] [--trace-api] [--prof] [--user DIR] <game directory>
 *   --fullscreen, --windowed   as fullscreen = 1 / 0 in port.txt, for this start (one or two dashes)
 *   --user DIR   keep the game's saves, settings and log in DIR (default: USER beside this program, or
 *                %APPDATA%\NFS3 when nothing can be written there)
 *   --choose-folder   (Linux) ask for the game folder again
 * Other options are ignored: a launcher's "-fullscreen" or the like is not the game folder (#30).
 * The game directory may be left out once one has worked: it is remembered in gamefolder.txt in USER.
 * Without one, the program's own folder or the one above it is used when it holds the game (#21).
 * The game directory holds the game with the Modern Patch v1.6.1 (nfs3.exe, fedata, gamedata).
 * Exit codes: 1 no usable game directory, 3 a fatal error in the game (see the log). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include "thrash_vjob.h"
#include "plat.h"
#include "rt.h"

#if defined(NFS3_GAMELIB)
int gamelib_open(const char *path);
extern const X86Module *gl_nfs3_module;
#define nfs3_module (*gl_nfs3_module)
#else
extern const X86Module nfs3_module;
#endif
void thrash_register(void);
void eacsnd_register(void);
extern int gfx_fullscreen;              /* gfx_gl.c */

/* NFS3_STALL_DUMP=s (debug aid): from a host thread, log the recent guest functions every s seconds,
 * which shows where the game sits when its own threads are stuck in a loop */
static int stall_dump(void *arg) {
    int s = atoi((const char *)arg);
    for (;;) { SDL_Delay((uint32_t)s * 1000u); rt_log("stall dump:"); rt_dump(NULL); rt_sched_dump(); }
    return 0;
}

/* the game folder: nfs3.exe (the Modern Patch's, read as data), fedata and gamedata */
static int game_dir_ok(const char *root) {
    static const char *const need[] = {"nfs3.exe", "fedata", "gamedata"};
    char p[1200];
    size_t i;
    for (i = 0; i < sizeof need / sizeof need[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", root, need[i]);
        rt_fix_case(p, strlen(root));          /* FEDATA as the CD has it: Linux tells the two apart */
        if (plat_is_dir(p) < 0) return 0;
    }
    return 1;
}

/* why the game stops, in a window: the release has no console, and a launcher shows only an exit code (#30) */
static char g_log_path[1100];
static void message(const char *text) {
    char buf[1400];
    snprintf(buf, sizeof buf, "%s\n\nThe log: %s", text, g_log_path);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Need for Speed III: Hot Pursuit", buf, NULL);
}

/* the game folder's nfs3.exe, whatever the case of its name */
static int exe_check(const char *root) {
    char exe[1200];
    snprintf(exe, sizeof exe, "%s/nfs3.exe", root);
    rt_fix_case(exe, strlen(root));
    return rt_guest_exe_check(exe);
}

/* 1 when files can be made in dir (made itself when missing) */
static int can_write(const char *dir) {
    char name[1100];
    FILE *f;
    plat_mkdir(dir);
    snprintf(name, sizeof name, "%s/write.tmp", dir);
    if (!(f = fopen(name, "wb"))) return 0;
    fclose(f);
    remove(name);
    return 1;
}

/* USER beside the program; where that cannot be written (the program in a protected folder), a folder of
 * the player's own. The game could not make its settings file there and ended at once (#30). */
static void user_folder(void) {
    char *base = SDL_GetBasePath(), *pref;
    snprintf(g_user_root, sizeof g_user_root, "%sUSER", base ? base : "./");
    SDL_free(base);
    /* not inside an AppImage: unpacked to a temporary folder it can be written, and would be lost */
    if (!getenv("APPIMAGE") && can_write(g_user_root)) return;
#if defined(__linux__)
    {   /* a portable AppImage: everything in <name>.AppImage.home beside it, whatever XDG_DATA_HOME says */
        const char *app = getenv("APPIMAGE");
        static const char *const sub[] = {"/.local", "/share", "/NFS3"};
        char home[1000];
        size_t k;
        if (app && snprintf(home, sizeof home, "%s.home", app) < (int)sizeof home - 24 && plat_is_dir(home) == 1) {
            for (k = 0; k < 3; k++) { strcat(home, sub[k]); plat_mkdir(home); }
            if (can_write(home)) { snprintf(g_user_root, sizeof g_user_root, "%s", home); return; }
        }
    }
#endif
    if ((pref = SDL_GetPrefPath(NULL, "NFS3")) != NULL) {
        size_t n = strlen(pref);
        while (n && (pref[n - 1] == '/' || pref[n - 1] == '\\')) pref[--n] = 0;
        if (can_write(pref)) snprintf(g_user_root, sizeof g_user_root, "%s", pref);
        SDL_free(pref);
    }
}

/* the last game folder that worked, so that the program can be started with a double-click (#11) */
static void folder_file(char *out, size_t size) {
    snprintf(out, size, "%s/gamefolder.txt", g_cfg_root[0] ? g_cfg_root : g_user_root);
}
static const char *folder_recall(void) {
    static char dir[1024];
    char name[1200];
    FILE *f;
    folder_file(name, sizeof name);
    if (!(f = fopen(name, "r"))) return NULL;
    if (!fgets(dir, sizeof dir, f)) dir[0] = 0;
    fclose(f);
    dir[strcspn(dir, "\r\n")] = 0;
    return dir[0] ? dir : NULL;
}
/* the whole path of a folder, for a start from somewhere else */
static int full_path(char *out, const char *in, size_t size) {
#if defined(_WIN32)
    return _fullpath(out, in, size) != NULL;
#else
    char *r = realpath(in, NULL);
    int ok = r && strlen(r) < size;
    if (ok) strcpy(out, r);
    free(r);
    return ok;
#endif
}
static void folder_remember(const char *root) {
    char name[1200], full[1024];
    const char *was = folder_recall();
    FILE *f;
    if (!full_path(full, root, sizeof full) || (was && !strcmp(was, full))) return;
    folder_file(name, sizeof name);
    if (!(f = fopen(name, "w"))) return;
    fprintf(f, "%s\n", full);
    fclose(f);
}

/* With no folder given or remembered: the folder this program is in, or the one above it, when it
 * holds the game with the Modern Patch's nfs3.exe (#21): the release's NFS3 folder unpacked into the
 * game folder starts with a double-click. */
static const char *folder_near(void) {
    static char dir[1100];
    static const char *const up[] = {"", ".."};
    char *base = SDL_GetBasePath();
    size_t i;
#if defined(__linux__)
    if (getenv("APPIMAGE")) { SDL_free(base); return NULL; }   /* an AppImage asks (folder_ask) */
#endif
    if (!base) return NULL;
    for (i = 0; i < 2; i++) {
        snprintf(dir, sizeof dir, "%s%s", base, up[i]);
        if (!i && dir[0] && (dir[strlen(dir) - 1] == '/' || dir[strlen(dir) - 1] == '\\')) dir[strlen(dir) - 1] = 0;
        if (game_dir_ok(dir) && exe_check(dir) == 0) { SDL_free(base); return dir; }
    }
    SDL_free(base);
    return NULL;
}

#if defined(__linux__)
/* ---- the first start: say what is needed, then ask for the game folder ------------------------------
 * with the desktop's own windows (kdialog on KDE, zenity on GNOME); SDL's message box where neither is. */

/* Runs a desktop program without a shell. out (may be NULL) gets its first output line.
 * Returns its exit status, 127 when it is not installed. */
static int desk_run(char *const argv[], char *out, size_t size) {
    int fd[2], st = 0;
    size_t n = 0;
    ssize_t k;
    pid_t pid;
    char buf[2048];
    if (pipe(fd)) return 127;
    if ((pid = fork()) < 0) { close(fd[0]); close(fd[1]); return 127; }
    if (!pid) {
        struct passwd *pw = getpwuid(getuid());
        int nul = open("/dev/null", O_WRONLY);
        dup2(fd[1], 1);
        if (nul >= 0) dup2(nul, 2);
        close(fd[0]); close(fd[1]);
        if (pw && pw->pw_dir && pw->pw_dir[0]) {       /* the player's own home, not a portable AppImage's */
            setenv("HOME", pw->pw_dir, 1);
            if (getenv("APPIMAGE")) unsetenv("XDG_CONFIG_HOME");
            if (chdir(pw->pw_dir)) { }
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fd[1]);
    while ((k = read(fd[0], buf + n, sizeof buf - 1 - n)) > 0) if ((n += (size_t)k) >= sizeof buf - 1) break;
    close(fd[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) ;
    buf[n] = 0;
    buf[strcspn(buf, "\r\n")] = 0;
    if (out) snprintf(out, size, "%s", buf);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

/* text with two buttons: 1 to choose a folder, 0 to quit */
static int desk_ask(const char *text) {
    char *k[] = {"kdialog", "--title", "Need for Speed III", "--yes-label", "Choose game folder", "--no-label", "Quit",
                 "--yesno", (char *)text, NULL};
    char *z[] = {"zenity", "--question", "--title=Need for Speed III", "--no-markup", "--width=480",
                 "--ok-label=Choose game folder", "--cancel-label=Quit", "--text", (char *)text, NULL};
    int r = desk_run(k, NULL, 0);
    if (r == 127) r = desk_run(z, NULL, 0);
    if (r == 127) {
        SDL_MessageBoxButtonData b[2] = {{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Quit"},
                                         {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Choose game folder"}};
        SDL_MessageBoxData d;
        int id = 0;
        SDL_zero(d);
        d.flags = SDL_MESSAGEBOX_INFORMATION; d.title = "Need for Speed III"; d.message = text;
        d.numbuttons = 2; d.buttons = b;
        return SDL_ShowMessageBox(&d, &id) == 0 && id == 1;
    }
    return r == 0;
}

/* 1 a folder was picked, 0 cancelled, -1 no program to pick one with */
static int desk_folder(char *dir, size_t size) {
    struct passwd *pw = getpwuid(getuid());
    char *home = pw && pw->pw_dir ? pw->pw_dir : "/";
    char *k[] = {"kdialog", "--title", "Choose your Need for Speed III folder", "--getexistingdirectory", home, NULL};
    char *z[] = {"zenity", "--file-selection", "--directory", "--title=Choose your Need for Speed III folder", NULL};
    int r = desk_run(k, dir, size);
    if (r == 127) r = desk_run(z, dir, size);
    if (r == 127) return -1;
    return r == 0 && dir[0];
}

static const char *folder_ask(void) {
    static char dir[1024];
    static const char intro[] = "Where is your Need for Speed III: Hot Pursuit folder?\n\n"
                       "You need your own copy of the PC game, and it must be patched to Modern Patch v1.6.1. "
                       "Older patch versions and the unpatched game do not work.\n\n"
                       "Get the patch: veg.by/en/projects/nfs3\n\n"
                       "Choose the folder that has nfs3.exe, fedata and gamedata in it. You only do this once.";
    const char *text = intro;
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) return NULL;
    for (;;) {
        int r;
        if (!desk_ask(text)) exit(0);
        r = desk_folder(dir, sizeof dir);
        if (r < 0) return NULL;                         /* the message about starting from a terminal */
        if (!r) { text = intro; continue; }             /* cancelled: back to the question */
        if (!game_dir_ok(dir))
            text = "That folder is not the game folder.\n\n"
                   "It must have nfs3.exe, fedata and gamedata directly inside it. If you only see them one folder "
                   "deeper, choose that folder.";
        else if (exe_check(dir) != 0)
            text = "That is the game, but it is not patched to Modern Patch v1.6.1.\n\n"
                   "Get nfs3_modern_patch.7z from veg.by/en/projects/nfs3, unpack it into your game folder, let it "
                   "replace the files there, then choose the folder again.";
        else return dir;
    }
}
#endif

int main(int argc, char **argv) {
    const char *root = NULL, *ignored = NULL;
    int i, own_user = 0;
#if defined(__linux__)
    int given, choose = 0, data = 0, cfg_only = 0;
#if defined(NFS3_GAMELIB)
    const char *lib = NULL;
#endif
#endif
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trace-api")) g_log_api = 1;
        else if (!strcmp(argv[i], "--prof")) rt_prof_start();
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) snprintf(g_user_root, sizeof g_user_root, "%s", argv[++i]), own_user = 1;
        else if (!strcmp(argv[i], "--fullscreen") || !strcmp(argv[i], "-fullscreen")) gfx_fullscreen = 1;
        else if (!strcmp(argv[i], "--windowed") || !strcmp(argv[i], "-windowed")) gfx_fullscreen = 0;
#if defined(__linux__)
        else if (!strcmp(argv[i], "--choose-folder")) choose = 1;
        else if (!strcmp(argv[i], "--write-config")) cfg_only = 1;       /* the launcher: make port.txt when there is none */
        else if (!strcmp(argv[i], "--data") && i + 1 < argc) snprintf(g_user_root, sizeof g_user_root, "%s", argv[++i]), data = 1;   /* from the launcher */
#if defined(NFS3_GAMELIB)
        else if (!strcmp(argv[i], "--textures") && i + 1 < argc) { extern char g_textures[1024]; snprintf(g_textures, sizeof g_textures, "%s", argv[++i]); }
        else if (!strcmp(argv[i], "--overlay") && i + 1 < argc) { extern char g_overlay[1024]; snprintf(g_overlay, sizeof g_overlay, "%s", argv[++i]); }
        else if (!strcmp(argv[i], "--peers") && i + 1 < argc) { void ipx_peers(const char *file); ipx_peers(argv[++i]); }
#endif
        else if (!strcmp(argv[i], "--settings") && i + 1 < argc) snprintf(g_cfg_root, sizeof g_cfg_root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) snprintf(g_log_path, sizeof g_log_path, "%s", argv[++i]);
#if defined(NFS3_GAMELIB)
        else if (!strcmp(argv[i], "--gamelib") && i + 1 < argc) lib = argv[++i];
#endif
#endif
        else if (argv[i][0] == '-' && plat_is_dir(argv[i]) != 1) ignored = argv[i];
        else if (argv[i][0]) root = argv[i];
    }
#if defined(__linux__)
    given = root != NULL;
    if (data) ; else
#endif
    if (!own_user) user_folder();
#if defined(__linux__)
    if (cfg_only) { rt_cfg_str("resolution", NULL); return 0; }
#endif
    if (!root) root = folder_recall();
    if (!root || !game_dir_ok(root)) { const char *n = folder_near(); if (n) root = n; }
#if defined(__linux__)
    if (!given && (choose || !root || !game_dir_ok(root) || exe_check(root) != 0)) root = folder_ask();
#endif
    if (getenv("NFS3_TIME")) rt_prof_timers(getenv("NFS3_TIME"));
    {                                                  /* natives decline (native.c) */
        extern int native_off; extern uint32_t native_off_list[16];
        const char *e = getenv("NFS3_NATIVE_OFF");
        if (getenv("NFS3_BENCH_FRAMES")) rt_bench_frames = (uint32_t)atoi(getenv("NFS3_BENCH_FRAMES"));   /* core.c: records after N race frames */
        if (getenv("NFS3_FIXCLOCK")) { rt_fixclock = 1; if (atoi(getenv("NFS3_FIXCLOCK")) >= 10) rt_fixclock_fps = atoi(getenv("NFS3_FIXCLOCK")); }   /* frame-locked game clock (core.c); a number: its frame rate */
        { extern int thrash_worker_on; if (getenv("NFS3_WORKER")) thrash_worker_on = atoi(getenv("NFS3_WORKER")) != 0; }   /* driver worker (thrash.c) */
        if (getenv("NFS3_PAR_SOUND")) rt_par_sound = atoi(getenv("NFS3_PAR_SOUND")) != 0;   /* sound mixer beside the game thread (sched.c) */
        if (getenv("NFS3_VJOB") && atoi(getenv("NFS3_VJOB"))) thrash_vjob = &thrash_vjob_cpu;   /* vertex jobs, run at once (testing the PS3's SPU path) */
        int i = 0;
        if (e && !strcmp(e, "1")) native_off = 1;
        else while (e && *e && i < 16) { char *end; native_off_list[i++] = (uint32_t)strtoul(e, &end, 16); e = *end ? end + 1 : end; }
    }
    { void native_natlog_start(void); native_natlog_start(); }    /* NFS3_NATLOG (native.c) */
    { extern int autopilot_carlog_on; extern uint32_t autopilot_hitch_ms; const char *e = getenv("NFS3_CARLOG"); if (e) { autopilot_carlog_on = 1; if (atoi(e) >= 100) autopilot_hitch_ms = (uint32_t)atoi(e); } }   /* autopilot.h, debug aid; a number: the long frame */
    if (getenv("NFS3_DET")) rt_det_start();        /* deterministic mode (core.c) */   /* exact timers (hex addresses) */
    if (root && game_dir_ok(root)) {                 /* the right nfs3.exe: another one crashes at once */
        if (exe_check(root) > 0) {
            const char *msg = "The nfs3.exe in this folder is not the one of the Modern Patch v1.6.1: this port runs "
                              "only that one. It is probably the original game's or another patch's.\n\n"
                              "Apply the Modern Patch v1.6.1 to this folder (or pick a folder that has it) and start "
                              "again. See README.txt.";
            fprintf(stderr, "%s\n", msg);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ThirdGear", msg, NULL);
            return 1;
        }
    }
    if (!root || !game_dir_ok(root)) {
        const char *msg = !root
#if defined(_WIN32)
            ? "Start this program once with your game folder as its argument:\n\n  nfs3.exe \"C:\\Games\\Need for Speed III\"\n\n"
              "or drag the folder onto nfs3.exe. It is remembered: after that a double-click is enough.\n\n"
#else
            ? "Start this program once with your game folder as its argument:\n\n  ./nfs3 \"/home/you/Games/Need for Speed III\"\n\n"
              "or put it inside that folder. It is remembered: after that a double-click is enough.\n\n"
#endif
              "The folder holds Need for Speed III: Hot Pursuit with the Modern Patch v1.6.1 "
              "(nfs3.exe, fedata, gamedata). See README.txt."
            : "The game folder does not hold Need for Speed III: Hot Pursuit with the Modern Patch v1.6.1 "
              "(nfs3.exe, fedata and gamedata were not all found). See README.txt.";
        fprintf(stderr, "%s\n", msg);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ThirdGear", msg, NULL);
        return 1;
    }
    plat_mkdir(g_user_root);
    if (!own_user) {                                   /* the log in USER, and messages in a window */
        if (!g_log_path[0]) snprintf(g_log_path, sizeof g_log_path, "%s/nfs3.log", g_user_root);
        if (!rt_log_open(g_log_path)) {
            char msg[1300];
            snprintf(msg, sizeof msg, "The game cannot write its settings and saves to\n%s\n\n"
                     "Move this program to a folder where files can be written.", g_user_root);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ThirdGear", msg, NULL);
            return 1;
        }
        rt_message_hook = message;
        rt_log("user folder: %s", g_user_root);
    }
    if (ignored) rt_log("option \"%s\" is not known: ignored", ignored);
    folder_remember(root);
    /* the window takes the exe's icon (resource 1, CMakeLists.txt) when the build has one */
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
#if defined(TG_VERSION)
    SDL_SetAppMetadata("ThirdGear", TG_VERSION, "thirdgear");
#endif
#if defined(NFS3_GAMELIB)
    if (!lib || !gamelib_open(lib)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "ThirdGear", "The game has not been set up on this computer yet, or the setup is damaged. Start ThirdGear and choose Game folder, Set up again.", NULL);
        return 3;
    }
#endif
    {   /* test aid: the PS3's Screen Size option, 16:9 or 4:3 */
        extern int thrash_screen_shapes;
        thrash_screen_shapes = getenv("NFS3_TEST_SHAPES") != NULL;
    }
    if (getenv("NFS3_STALL_DUMP")) SDL_CreateThread(stall_dump, "stall", (void *)getenv("NFS3_STALL_DUMP"));
    thrash_register();
    eacsnd_register();
#if defined(NFS3_GAMELIB)
    { void menu_patch(void); snprintf(g_host_root, sizeof g_host_root, "%s", root); menu_patch(); }
#endif
    rt_start(&nfs3_module, root);
    return 0;
}
