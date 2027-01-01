/* ThirdGear launcher: sets the game up on this computer.
 *
 * ThirdGear itself holds nothing of the game. Here the translator (kit/translate, the port's lifter) turns
 * the player's own nfs3.exe into C, the small compiler in the kit turns that into <data>/game/gamelib.so,
 * and everything in between is deleted. It happens once, and again when a new ThirdGear needs it. */
#include <SDL3/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include "setup.h"

#define MAXF 256
#define MAXJ 64

static SDL_Mutex *m;
static SDL_Thread *thr;
static SetupState st;
static SDL_AtomicInt stop;
static char kit[1024], data[1024], exe[1200], work[1100], logf_[1100];

static void say(const char *stage, float p, int left) {
    SDL_LockMutex(m);
    if (stage) snprintf(st.stage, sizeof st.stage, "%s", stage);
    if (p > st.progress) st.progress = p;
    st.seconds_left = left;
    SDL_UnlockMutex(m);
}

static int read_line(const char *p, char *o, size_t n) {
    FILE *f = fopen(p, "r");
    o[0] = 0;
    if (!f) return 0;
    if (!fgets(o, (int)n, f)) o[0] = 0;
    fclose(f);
    o[strcspn(o, "\r\n")] = 0;
    return o[0] != 0;
}

void setup_lib(char *o, size_t n, const char *d) { snprintf(o, n, "%s/game/gamelib.so", d); }

int setup_ready(const char *k, const char *d) {
    char p[1200], a[200], b[200];
    struct stat s;
    snprintf(p, sizeof p, "%s/id.txt", k); if (!read_line(p, a, sizeof a)) return 0;
    snprintf(p, sizeof p, "%s/game/setup.txt", d); if (!read_line(p, b, sizeof b)) return 0;
    setup_lib(p, sizeof p, d);
    return !strcmp(a, b) && !stat(p, &s) && s.st_size > 1000000;
}

static void wipe(const char *dir) {              /* a folder of ours, one level of folders deep at most */
    char p[2200];
    struct dirent *e;
    struct stat s;
    DIR *d = opendir(dir);
    if (!d) return;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (!lstat(p, &s) && S_ISDIR(s.st_mode)) wipe(p); else unlink(p);
    }
    closedir(d);
    rmdir(dir);
}

static pid_t spawn(char *const argv[]) {
    pid_t pid = fork(), parent = getppid();
    (void)parent;
    if (pid) return pid;
    {
        int fd = open(logf_, O_WRONLY | O_CREAT | O_APPEND, 0644), nul = open("/dev/null", O_RDONLY);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); }
        if (nul >= 0) dup2(nul, 0);
        setpriority(PRIO_PROCESS, 0, 4);         /* the window and its music stay smooth */
        prctl(PR_SET_PDEATHSIG, SIGKILL);         /* no compiler is left behind if the launcher goes */
        if (chdir(work)) _exit(126);
        execv(argv[0], argv);
        _exit(127);
    }
}

typedef struct { char name[64]; long size; } File;
static int by_size(const void *a, const void *b) { long x = ((const File *)a)->size, y = ((const File *)b)->size; return x < y ? 1 : x > y ? -1 : strcmp(((const File *)a)->name, ((const File *)b)->name); }

static int list_c(const char *dir, File *f) {
    char p[1400];
    struct dirent *e;
    struct stat s;
    int n = 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    while (n < MAXF && (e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 3 || l >= sizeof f[0].name || strcmp(e->d_name + l - 2, ".c")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (stat(p, &s)) continue;
        snprintf(f[n].name, sizeof f[n].name, "%s", e->d_name); f[n++].size = (long)s.st_size;
    }
    closedir(d);
    return n;
}

static int jobs(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN), kb = 0;
    char l[200];
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && fgets(l, sizeof l, f)) if (sscanf(l, "MemAvailable: %ld kB", &kb) == 1) break;
    if (f) fclose(f);
    if (kb && kb / 500000 < n) n = kb / 500000;   /* the compiler takes up to half a gigabyte each time */
    return (int)(n < 1 ? 1 : n > MAXJ ? MAXJ : n);
}

static const char *build(void) {
    static File f[MAXF];
    char p[1300], gen[1200], prog[1200], flags[2000], id[200];
    char *av[64 + MAXF];
    static char objs[MAXF][80];
    int ac, n, i, nj = jobs(), run = 0, next = 0, status;
    struct { pid_t pid; long size; } job[MAXJ];
    long total = 0, done = 0;
    float wl, t_lift = 65.0f, t_cc = 250.0f / (float)nj;
    Uint64 t0;
    pid_t pid;
    struct statvfs vf;

    snprintf(p, sizeof p, "%s/game", data); mkdir(p, 0755);
    wipe(work);
    if (mkdir(work, 0755)) return "ThirdGear cannot write in its own data folder. Is the drive full or read-only?";
    if (!statvfs(work, &vf) && (double)vf.f_bavail * (double)vf.f_frsize < 250e6)
        return "There is not enough free space. Setting up needs about 250 MB for a few minutes, and keeps about 10 MB.";
    unlink(logf_);
    snprintf(p, sizeof p, "%s/id.txt", kit);
    if (!read_line(p, id, sizeof id)) return "This copy of ThirdGear is incomplete. Please download it again.";

    /* 1: translate */
    wl = t_lift / (t_lift + t_cc);
    say("Reading your game", 0.005f, -1);
    snprintf(gen, sizeof gen, "%s/gen", work);
    snprintf(prog, sizeof prog, "%s/translate/translate", kit);
    av[0] = prog; av[1] = exe; av[2] = gen; av[3] = NULL;
    t0 = SDL_GetTicks();
    if ((pid = spawn(av)) < 0) return "The translator could not be started.";
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        float t = (float)(SDL_GetTicks() - t0) / 1000.0f, q;
        if (r == pid || (r < 0 && errno != EINTR)) break;
        if (SDL_GetAtomicInt(&stop)) { kill(pid, SIGKILL); waitpid(pid, &status, 0); return ""; }
        n = list_c(gen, f);
        q = n ? 0.5f + 0.5f * (float)n / 94.0f : 0.5f * (1 - expf(-t / 20.0f));
        say(n ? "Translating it for Linux" : NULL, wl * SDL_min(q, 1.0f), -1);
        SDL_Delay(100);
    }
    n = list_c(gen, f);
    if (!WIFEXITED(status) || WEXITSTATUS(status) || n < 50) return "Your nfs3.exe could not be translated.";

    /* 2: compile, the biggest files first */
    snprintf(p, sizeof p, "%s/flags.txt", kit);
    { FILE *h = fopen(p, "r"); size_t k = h ? fread(flags, 1, sizeof flags - 1, h) : 0; flags[k] = 0; if (h) fclose(h); }
    if (!flags[0]) return "This copy of ThirdGear is incomplete. Please download it again.";
    qsort(f, (size_t)n, sizeof f[0], by_size);
    for (i = 0; i < n; i++) total += f[i].size;
    say("Building the game for this PC", wl, -1);
    t0 = SDL_GetTicks();
    while (next < n || run) {
        while (next < n && run < nj) {
            static char zig[1100], a1[1100], a2[1100], a3[1100], fl[2000];
            char src[160], obj[160], *q;
            snprintf(zig, sizeof zig, "%s/zig", kit);
            snprintf(a1, sizeof a1, "%s/inc", kit); snprintf(a2, sizeof a2, "%s/x86/x86_trace.h", kit); snprintf(a3, sizeof a3, "%s/x86", kit);
            snprintf(fl, sizeof fl, "%s", flags);
            snprintf(src, sizeof src, "gen/%s", f[next].name);
            snprintf(obj, sizeof obj, "%.*s.o", (int)strlen(f[next].name) - 2, f[next].name);
            ac = 0; av[ac++] = zig; av[ac++] = "clang";
            for (q = strtok(fl, " \r\n\t"); q && ac < 48; q = strtok(NULL, " \r\n\t")) av[ac++] = q;
            av[ac++] = "-isystem"; av[ac++] = a1; av[ac++] = "-include"; av[ac++] = a2; av[ac++] = "-I"; av[ac++] = a3; av[ac++] = "-I"; av[ac++] = "gen";
            av[ac++] = src; av[ac++] = "-o"; av[ac++] = obj; av[ac] = NULL;
            if ((pid = spawn(av)) < 0) break;
            job[run].pid = pid; job[run++].size = f[next++].size;
        }
        if (!run) return "The compiler could not be started.";
        pid = 0;
        for (i = 0; i < run; i++) {
            pid_t r = waitpid(job[i].pid, &status, WNOHANG);
            if (!r || (r < 0 && errno == EINTR)) continue;
            pid = job[i].pid; done += job[i].size; job[i] = job[--run];
            if (r > 0 && WIFEXITED(status) && !WEXITSTATUS(status)) break;
            for (i = 0; i < run; i++) { kill(job[i].pid, SIGKILL); waitpid(job[i].pid, NULL, 0); }
            return "Building the game stopped with an error. If this PC is short of memory, close other programs and try again.";
        }
        if (SDL_GetAtomicInt(&stop)) {
            for (i = 0; i < run; i++) { kill(job[i].pid, SIGKILL); waitpid(job[i].pid, NULL, 0); }
            return "";
        }
        {
            float q = (float)done / (float)total, t = (float)(SDL_GetTicks() - t0) / 1000.0f;
            say(NULL, wl + (0.985f - wl) * q, q > 0.08f ? (int)(t * (1 - q) / q) + 2 : -1);
        }
        if (!pid) SDL_Delay(30);
    }

    /* 3: link, and put it in place */
    say("Finishing", 0.985f, 1);
    {
        static char zig[1100];
        snprintf(zig, sizeof zig, "%s/zig", kit);
        ac = 0; av[ac++] = zig; av[ac++] = "ld.lld"; av[ac++] = "-shared"; av[ac++] = "-s"; av[ac++] = "-z"; av[ac++] = "lazy"; av[ac++] = "--hash-style=gnu"; av[ac++] = "-o"; av[ac++] = "gamelib.so";
        for (i = 0; i < n; i++) { snprintf(objs[i], sizeof objs[i], "%.*s.o", (int)strlen(f[i].name) - 2, f[i].name); av[ac++] = objs[i]; }
        av[ac] = NULL;
        if ((pid = spawn(av)) < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status)) return "The last step of building the game failed.";
    }
    {
        char from[1200], to[1200];
        FILE *h;
        snprintf(from, sizeof from, "%s/gamelib.so", work); setup_lib(to, sizeof to, data);
        if (rename(from, to)) return "The finished game could not be saved.";
        snprintf(p, sizeof p, "%s/game/setup.txt", data);
        if (!(h = fopen(p, "w"))) return "The finished game could not be saved.";
        fprintf(h, "%s\n", id);
        if (fclose(h)) return "The finished game could not be saved.";
    }
    return NULL;
}

static int worker(void *a) {
    const char *e;
    (void)a;
    e = build();
    wipe(work);
    SDL_LockMutex(m);
    st.running = 0;
    if (!e) st.done = 1, st.progress = 1;
    else {
        st.failed = 1;
        snprintf(st.error, sizeof st.error, "%s", e);
    }
    SDL_UnlockMutex(m);
    return 0;
}

void setup_begin(const char *k, const char *d, const char *x) {
    if (!m) m = SDL_CreateMutex();
    setup_cancel();
    memset(&st, 0, sizeof st);
    st.running = 1; st.seconds_left = -1;
    snprintf(kit, sizeof kit, "%s", k); snprintf(data, sizeof data, "%s", d); snprintf(exe, sizeof exe, "%s", x);
    snprintf(work, sizeof work, "%s/game/work", d);
    snprintf(logf_, sizeof logf_, "%s/game/setup.log", d);
    SDL_SetAtomicInt(&stop, 0);
    thr = SDL_CreateThread(worker, "setup", NULL);
}

void setup_poll(SetupState *o) {
    if (!m) { memset(o, 0, sizeof *o); return; }
    SDL_LockMutex(m); *o = st; SDL_UnlockMutex(m);
}

void setup_cancel(void) {
    if (!thr) return;
    SDL_SetAtomicInt(&stop, 1);
    SDL_WaitThread(thr, NULL);
    thr = NULL;
}
