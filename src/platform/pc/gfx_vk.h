/* The Vulkan side of the PC renderer (gfx_vk.c). gfx_gl.c has the window, the queue and the render thread;
 * all of these are called on that thread, in the queue's order, with the meaning gfx.h gives them. */
#ifndef GFX_VK_H
#define GFX_VK_H
#include <SDL3/SDL.h>
#include "gfx.h"

/* 0: Vulkan cannot be used here, why is in err (nothing is left behind; the window can go). width, height and
 * samples are what was asked for and come back as what the card can do; less_w x less_h is tried when it is too much. soft: with
 * smooth fog and headlights. */
int vk_start(SDL_Window *win, uint32_t *width, uint32_t *height, uint32_t less_w, uint32_t less_h, int *samples, float *aniso, int soft, char *err, size_t errlen);

void vk_target(uint32_t w, uint32_t h, int dx, int dy, int dw, int dh);
void vk_viewport(int x0, int y0, int x1, int y1);
void vk_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth);
void vk_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n);
#include "rtscene.h"
/* What is wanted over the plain picture. glow, shade, wet, rays, blur: 0 off, 1 soft, 2 strong; look: 0 original, 1 vivid,
 * 2 warm sunset; fog: how dense it is, when it goes by distance alone, else 0 (used when vk_start was told soft);
 * race: what comes is a race, not menus */
typedef struct VkFx { int glow, look, shade, wet, rays, blur, race; float fog; } VkFx;
void vk_effects(const VkFx *f);
/* Each player's view of the frame that starts: directions in the world, in [3] of each where the viewer is (right: x,
 * up: y, front: z); metres per second; whether it rains. */
typedef struct VkView { float right[4], up[4], front[4], speed; int rain; } VkView;
void vk_view(const VkView v[2]);
/* ray tracing (gfx_rt.h): wanted, before vk_start; whether the card does it; what there is, from rtscene.h */
/* sharp menus: before vk_start */
void vk_sharp_menus(int on);
void vk_rt_want(int on);
int vk_rt_on(void);
void vk_rt_mesh(int id, RtMesh *m);
void vk_rt_scene(const RtScene *s);
/* game_w x game_h: its size in the game; a texture pack's is larger */
void vk_tex_new(int id, uint32_t w, uint32_t h, uint32_t levels, uint32_t game_w, uint32_t game_h);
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
/* A headlight's light on a surface: added to it, and its corners' rhw are the lamp's, not the viewer's. */
static inline int is_beam(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    uint32_t i, off = 0;
    if (prim != GFX_TRIS || !gfx_light_pass(s) || s->tex <= 0) return 0;
    for (i = 0; i < n; i++) off += SDL_fabsf(1.0f - 0.8f * v[i].rhw - v[i].z) > 0.004f;
    return off * 2 > n;
}

/* depth_write of a light pass, which never writes depth: gfx_draw has put its corners nearer, and it is drawn only
 * these steps nearer still, and not more for a slope. */
#define LIGHT_PLACED 2
#define LIGHT_PLACED_OFFSET 24

#endif
