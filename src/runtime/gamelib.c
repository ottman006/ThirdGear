/* ThirdGear (Linux): loads gamelib.so, the game translated and compiled on the player's computer (gamelib.h). */
#if defined(NFS3_GAMELIB)
#include <dlfcn.h>
#include <stdio.h>
#include "rt.h"
#include "x86_module.h"

#define GL_LIST(X) X(004bbde0) X(004bbe40) X(004c11b0) X(004c12e0) X(004c20e0) X(004e0210) X(004e03b0) X(0041b300_lifted) \
    X(00433840_lifted) X(00434380_lifted) X(0049da30_lifted) X(0049db70_lifted) X(0049dbf0_lifted) X(004bf4c0_lifted) \
    X(004c12e0_lifted) X(004c79a0_lifted) X(004e0210_lifted) X(004e03b0_lifted) X(005033e5_lifted) X(0051f7ad_lifted)
#define D1(a) extern void (*gl_nfs3_##a)(Cpu *);
GL_LIST(D1)
const unsigned (*gl_nfs3_native_rneed)[][2], *gl_nfs3_native_rneed_n, (*gl_nfs3_native_retlive)[][2], *gl_nfs3_native_retlive_n;
const X86Module *gl_nfs3_module;

int gamelib_open(const char *path) {
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    const char *miss = NULL;
    if (!h) { rt_log("gamelib: %s", dlerror()); return 0; }
#define L1(a) if (!(*(void **)&gl_nfs3_##a = dlsym(h, "nfs3_" #a))) miss = #a;
    GL_LIST(L1)
    L1(native_rneed) L1(native_rneed_n) L1(native_retlive) L1(native_retlive_n) L1(module)
    if (miss) { rt_log("gamelib: %s is missing in %s", miss, path); return 0; }
    rt_log("gamelib: %s", path);
    return 1;
}
#endif
