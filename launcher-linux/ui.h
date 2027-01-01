#ifndef UI_H
#define UI_H
#include <SDL3/SDL.h>
/* drawing in "units": the window is 720 units high (or 1280 wide, where that is smaller) */
enum { F_TITLE, F_HEAD, F_TEXT, F_BOLD, F_COUNT };
extern SDL_Renderer *ren;
extern float S, LW, LH;
int   ui_init(const char *assets);
void  ui_reset(void);                                   /* glyphs again, for another size */
float text_w(int font, float size, const char *s);
float text(int font, float size, float x, float y, Uint32 rgba, const char *s);           /* y: top of the line */
float text_r(int font, float size, float x, float y, Uint32 rgba, const char *s);         /* x: right edge */
float text_c(int font, float size, float x, float y, Uint32 rgba, const char *s);         /* x: middle */
float text_wrap(int font, float size, float x, float y, float w, Uint32 rgba, const char *s);  /* returns the height */
float text_cut(int font, float size, float x, float y, float w, Uint32 rgba, const char *s);   /* ends in ... where too long */
void  rrect(float x, float y, float w, float h, float r, Uint32 rgba);
void  rring(float x, float y, float w, float h, float r, float t, Uint32 rgba);
void  disc(float cx, float cy, float r, Uint32 rgba);
void  tri(float x0, float y0, float x1, float y1, float x2, float y2, Uint32 rgba);
void  line(float x0, float y0, float x1, float y1, float t, Uint32 rgba);
void  shade(float x0, float x1, float a0, float a1);    /* black, from a0 to a1 */
#endif
