#ifndef UPDATE_H
#define UPDATE_H
/* Newer versions: looks at the releases on GitHub, and swaps the AppImage for the new one when asked to. */
enum { U_IDLE, U_CHECKING, U_NONE, U_FOUND, U_LOADING, U_READY, U_FAILED };
typedef struct Update { int state; char version[24], news[6000], error[300]; float progress; double mb, mb_all; } Update;
void update_check(const char *have);                     /* in the background */
void update_install(const char *appimage);               /* of the version found; U_READY: it is in place */
void update_stop(void);
void update_poll(Update *u);
int  update_newer(const char *a, const char *b);         /* a is a later version than b */
#endif
