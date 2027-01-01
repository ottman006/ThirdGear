/* The Vulkan side of the PC renderer (gfx_vk.c). gfx_gl.c has the window, the queue and the render thread;
 * all of these are called on that thread, in the queue's order, with the meaning gfx.h gives them. */
#ifndef GFX_VK_H
#define GFX_VK_H
#include <SDL3/SDL.h>
#include "gfx.h"

/* 0: Vulkan cannot be used here, why is in err (nothing is left behind; the window can go). width, height and
 * samples are what was asked for and come back as what the card can do; less_w x less_h is tried when it is too much. */
int vk_start(SDL_Window *win, uint32_t *width, uint32_t *height, uint32_t less_w, uint32_t less_h, int *samples, float *aniso, char *err, size_t errlen);

void vk_target(uint32_t w, uint32_t h, int dx, int dy, int dw, int dh);
void vk_viewport(int x0, int y0, int x1, int y1);
void vk_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth);
void vk_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n);
/* glow: 0 off, 1 soft, 2 strong; look: 0 original, 1 vivid, 2 warm sunset; race: what comes is a race, not menus */
void vk_effects(int glow, int look, int race);
void vk_tex_new(int id, uint32_t w, uint32_t h, uint32_t levels);
void vk_tex_upload(int id, uint32_t level, uint32_t w, uint32_t h, const uint32_t *argb);
void vk_tex_free(int id);
void vk_read(uint32_t *argb);            /* the surface drawn to, top row first */
void vk_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1, uint32_t width);

/* r: where the picture was put in the window. overlay, when given, may fill rectangles over the picture;
 * picture is called when the finished picture (width x height) can be read with vk_read_picture. */
typedef struct VkHooks {
    void (*picture)(void);
    void (*overlay)(int px, int py, int pw, int ph);
} VkHooks;
void vk_present(int vsync, int r[4], const VkHooks *h);
void vk_read_picture(uint32_t *argb);    /* inside picture(): top row first */
void vk_fill(int x, int y, int w, int h, uint32_t argb);      /* inside overlay(): window pixels, from the top left */
#endif
