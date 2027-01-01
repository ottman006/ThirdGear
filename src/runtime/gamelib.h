/* ThirdGear (Linux): the translated game is not part of this program. It is made on the player's own
 * computer from the player's own nfs3.exe (tools/lifter, then the bundled compiler) as gamelib.so, and
 * loaded here. Its functions that the runtime calls are reached through the pointers below; the other way
 * round, the library uses what this program exports. NFS3_GAMELIB is set for every source that needs it. */
#ifndef GAMELIB_H
#define GAMELIB_H
#if defined(NFS3_GAMELIB)
/* the sources declare these as functions, "void nfs3_x(Cpu *c);": with the macro that declares the pointer */
#define nfs3_004bbde0 (*gl_nfs3_004bbde0)
#define nfs3_004bbe40 (*gl_nfs3_004bbe40)
#define nfs3_004c11b0 (*gl_nfs3_004c11b0)
#define nfs3_004c12e0 (*gl_nfs3_004c12e0)
#define nfs3_004c20e0 (*gl_nfs3_004c20e0)
#define nfs3_004e0210 (*gl_nfs3_004e0210)
#define nfs3_004e03b0 (*gl_nfs3_004e03b0)
#define nfs3_0041b300_lifted (*gl_nfs3_0041b300_lifted)
#define nfs3_00433840_lifted (*gl_nfs3_00433840_lifted)
#define nfs3_00434380_lifted (*gl_nfs3_00434380_lifted)
#define nfs3_0049da30_lifted (*gl_nfs3_0049da30_lifted)
#define nfs3_0049db70_lifted (*gl_nfs3_0049db70_lifted)
#define nfs3_0049dbf0_lifted (*gl_nfs3_0049dbf0_lifted)
#define nfs3_004bf4c0_lifted (*gl_nfs3_004bf4c0_lifted)
#define nfs3_004c12e0_lifted (*gl_nfs3_004c12e0_lifted)
#define nfs3_004c79a0_lifted (*gl_nfs3_004c79a0_lifted)
#define nfs3_004e0210_lifted (*gl_nfs3_004e0210_lifted)
#define nfs3_004e03b0_lifted (*gl_nfs3_004e03b0_lifted)
#define nfs3_005033e5_lifted (*gl_nfs3_005033e5_lifted)
#define nfs3_0051f7ad_lifted (*gl_nfs3_0051f7ad_lifted)
#define nfs3_native_retlive (*gl_nfs3_native_retlive)
#define nfs3_native_rneed (*gl_nfs3_native_rneed)
#define nfs3_native_retlive_n (*gl_nfs3_native_retlive_n)
#define nfs3_native_rneed_n (*gl_nfs3_native_rneed_n)
#endif
#endif
