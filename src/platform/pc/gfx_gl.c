/* PC reference build graphics: SDL3 window + OpenGL 2.1 shaders.
 *
 * A GL context and a Windows message queue both belong to one host thread, while guest code moves
 * between host threads (runtime/sched.c). So a dedicated render thread owns the window, the context
 * and event handling, and the gfx_* calls queue commands for it. The game renders into an
 * offscreen target of the console's output size (1920x1080 by default, NFS3_RES=WxH to change),
 * which is scaled into the window, so the PC build shows what the console build renders.
 *
 * Anti-aliasing (USER/port.txt antialias = 2/4/8): the display-sized target is multisampled and
 * resolved into a plain one (rfbo) at present and before a read; the mode-sized menu target stays
 * plain. Textures the driver gave mipmaps (GFX_TEX_AUTOMIP) are filtered trilinearly and
 * anisotropically (anisotropy = 1..16) when the game asks for linear filtering.
 *
 * renderer = vulkan in port.txt: the queue's commands go to gfx_vk.c instead. Where Vulkan does not start,
 * OpenGL takes over and the log says why. */
#include <SDL3/SDL.h>
#if defined(_WIN32)
#include <windows.h>               /* EnumDisplaySettingsA: the screen's size in real pixels */
#endif
#include <epoxy/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "gfx.h"
#include "gfx_vk.h"
#include "shaders/menu_gl.h"
#include "texpack.h"
#include "plat.h"
#include "rt.h"

void input_sdl_init(void);
void input_sdl_event(const SDL_Event *e);
int input_look_button(const SDL_Event *e);
float thrash_fog_density(void);          /* thrash.c */
char g_textures[1024];                  /* main_pc.c: --textures, the folder with the texture packs */

int gfx_fullscreen = -1;                /* main_pc.c: --fullscreen 1, --windowed 0; -1: port.txt fullscreen */

enum { C_VIEWPORT, C_CLEAR, C_DRAW, C_PRESENT, C_TEXNEW, C_TEXUP, C_TEXFREE, C_READ, C_WRITE, C_TARGET, C_VIEW, C_MESH, C_SCENE };

typedef struct Cmd {
    struct Cmd *next;
    int op;
    int i[6];
    uint32_t u;
    float fog;
    GfxState st;
    void *data;
    SDL_Semaphore *done;
} Cmd;

#define MAX_TEX 8192

static struct {
    uint32_t W, H, bw, bh;               /* bw x bh: without supersampling */
    SDL_Thread *thread;
    SDL_Mutex *m;
    SDL_Condition *cv, *frame_cv;
    Cmd *head, *tail;
    int frames_queued;
    SDL_Semaphore *ready;
    int next_tex;
    uint8_t used[MAX_TEX];               /* game side: which ids are taken */
    struct { uint32_t w, h, levels; int ours; } game[MAX_TEX];         /* game side: as the game made it; ours: a pack's picture is there instead */
    /* render thread */
    SDL_Window *win;
    int vk;                              /* Vulkan draws (gfx_vk.c) */
    SDL_GLContext ctx;
    GLuint fbo, color, depth, prog, screen_tex;
    GLuint rfbo, rcolor;                 /* antialias: the resolved display target (fbo is multisampled) */
    int samples;
    float aniso;
    /* gfx_target: the surface drawn to (TW x TH: the display, or a mode-sized one in sfbo) and
     * where a mode-sized one is shown on the display (dx, dy, dw, dh, top-left origin) */
    uint32_t TW, TH;
    GLuint sfbo, scolor, sdepth;
    int small, dx, dy, dw, dh;
    /* sharp menus (as in gfx_vk.c): fbo has the small surface at full size, with the 3D parts drawn there again */
    int sharp, menu_fresh, menu_2d, menu_open, menu_depth;
    GLuint swas, menu_prog; GLint mu_size, mu_keep;
    GLint u_scale, u_textured, u_texop, u_fog, u_fogcol, u_spec, u_atest, u_aref, u_afunc, u_light;
    GLuint tex[MAX_TEX];
    uint8_t tex_linear[MAX_TEX], tex_addr[MAX_TEX], tex_mip[MAX_TEX], tex_levels[MAX_TEX], tex_auto[MAX_TEX];
    int sx0, sy0, sx1, sy1;
    int px, py, pw, ph;                 /* where the last present put the display in the window (drawable pixels) */
} G;

/* ---- queue ------------------------------------------------------------------------ */
static Cmd *cmd(int op) {
    Cmd *c = (Cmd *)calloc(1, sizeof *c);
    c->op = op;
    return c;
}

static void push(Cmd *c) {
    SDL_LockMutex(G.m);
    if (G.tail) G.tail->next = c; else G.head = c;
    G.tail = c;
    SDL_SignalCondition(G.cv);
    SDL_UnlockMutex(G.m);
}

static void push_wait(Cmd *c) {
    SDL_Semaphore *s = SDL_CreateSemaphore(0);
    c->done = s;
    push(c);
    SDL_WaitSemaphore(s);
    SDL_DestroySemaphore(s);
}

/* ---- GL --------------------------------------------------------------------------- */
static const char *VS =
    "#version 120\n"
    "attribute vec4 a_pos; attribute vec4 a_col; attribute vec4 a_spec; attribute vec2 a_uv;\n"
    "uniform vec2 u_scale;\n"
    "varying vec4 v_col; varying vec4 v_spec; varying vec2 v_uv; centroid varying vec4 v_col_in; centroid varying vec2 v_uv_in;\n"
    "void main() {\n"
    "  float w = a_pos.w > 0.0 ? 1.0 / a_pos.w : 1.0;\n"
    "  vec2 ndc = vec2(a_pos.x * u_scale.x - 1.0, 1.0 - a_pos.y * u_scale.y);\n"
    "  gl_Position = vec4(ndc * w, (a_pos.z * 2.0 - 1.0) * w, w);\n"
    "  v_col = a_col.zyxw; v_spec = a_spec.zyxw; v_uv = a_uv; v_col_in = v_col; v_uv_in = a_uv;\n"
    "}\n";

static const char *FS =
    "#version 120\n"
    "uniform sampler2D u_tex; uniform int u_textured, u_texop, u_fog, u_spec, u_atest, u_afunc;\n"
    "uniform vec3 u_fogcol; uniform float u_aref;\n"
    "varying vec4 v_col; varying vec4 v_spec; varying vec2 v_uv; centroid varying vec4 v_col_in; centroid varying vec2 v_uv_in;\n"
    "uniform int u_light;\n"      /* why: shaders/game.frag */
    "void main() {\n"
    "  vec4 c = u_light == 1 ? v_col_in : v_col;\n"
    "  if (u_textured == 1) {\n"
    "    vec4 t = texture2D(u_tex, u_light == 1 ? v_uv_in : v_uv);\n"
    "    if (u_texop == 0) c = t * c;\n"
    "    else if (u_texop == 1) c = t;\n"
    "    else if (u_texop == 2) c = vec4(t.rgb + c.rgb, t.a * c.a);\n"
    "    else if (u_texop == 3) c = vec4(t.rgb * c.rgb * 2.0, t.a * c.a);\n"
    "    else c = vec4(t.rgb * c.rgb * 4.0, t.a * c.a);\n"
    "  }\n"
    "  if (u_spec == 1) c.rgb += v_spec.rgb;\n"
    "  if (u_atest == 1) {\n"
    "    float a = floor(c.a * 255.0 + 0.5);\n"
    "    bool pass = u_afunc == 0 ? false : u_afunc == 1 ? a < u_aref : u_afunc == 2 ? a == u_aref :\n"
    "                u_afunc == 3 ? a <= u_aref : u_afunc == 4 ? a > u_aref : u_afunc == 5 ? a != u_aref :\n"
    "                u_afunc == 6 ? a >= u_aref : true;\n"
    "    if (!pass) discard;\n"
    "  }\n"
    "  if (u_fog == 1) c.rgb = mix(u_fogcol, c.rgb, v_spec.a);\n"
    "  gl_FragColor = clamp(c, 0.0, 1.0);\n"
    "}\n";

static GLuint shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    char log[2048];
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(s, sizeof log, NULL, log); rt_fatal(NULL, "GL shader: %s", log); }
    return s;
}

/* the display-sized targets at G.W x G.H with G.samples: 1 when the card made them */
static int targets_try(void) {
    GLint max_tex = 0, max_rb = 0;
    int ok, k;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &max_rb);
    if (max_rb < max_tex) max_tex = max_rb;
    if (G.W > (uint32_t)max_tex || G.H > (uint32_t)max_tex) return 0;
    for (k = 0; k < 16 && glGetError() != GL_NO_ERROR; k++) ;
    glGenTextures(1, &G.rcolor);
    glBindTexture(GL_TEXTURE_2D, G.rcolor);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)G.W, (GLsizei)G.H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenFramebuffers(1, &G.rfbo);
    glBindFramebuffer(GL_FRAMEBUFFER, G.rfbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, G.rcolor, 0);
    ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glGenRenderbuffers(1, &G.color);
    glBindRenderbuffer(GL_RENDERBUFFER, G.color);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, G.samples, GL_RGBA8, (GLsizei)G.W, (GLsizei)G.H);
    glGenRenderbuffers(1, &G.depth);
    glBindRenderbuffer(GL_RENDERBUFFER, G.depth);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, G.samples, GL_DEPTH_COMPONENT24, (GLsizei)G.W, (GLsizei)G.H);
    glGenFramebuffers(1, &G.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, G.fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, G.color);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, G.depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) ok = 0;
    if (glGetError() != GL_NO_ERROR) ok = 0;         /* out of memory, an unsupported size */
    if (ok) return 1;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &G.fbo); glDeleteFramebuffers(1, &G.rfbo);
    glDeleteRenderbuffers(1, &G.color); glDeleteRenderbuffers(1, &G.depth);
    glDeleteTextures(1, &G.rcolor);
    return 0;
}

/* A resolution or anti-aliasing the graphics card cannot do ended the game at the start with only a line
 * in the log (#30): now without anti-aliasing, then at a common size, and it says so. */
static void targets(void) {
    const uint32_t W = G.W, H = G.H;
    const int S = G.samples;
    const struct { uint32_t w, h; int s; } t[] = {{W, H, S}, {W, H, 0}, {G.bw, G.bh, S}, {G.bw, G.bh, 0}, {1920, 1080, S}, {1920, 1080, 0}, {1280, 720, 0}, {640, 480, 0}};
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        G.W = t[i].w; G.H = t[i].h; G.samples = t[i].s;
        if (targets_try()) break;
    }
    if (i == sizeof t / sizeof t[0]) rt_fatal(NULL, "The graphics card cannot make the picture the game draws into (GL framebuffer incomplete).");
    if (i) rt_log("gfx: %ux%u with %dx anti-aliasing is more than this graphics card can do: %ux%u with %dx",
                  W, H, S ? S : 1, G.W, G.H, G.samples ? G.samples : 1);
    rt_log("gfx: anti-aliasing %dx, anisotropic filtering %gx", G.samples ? G.samples : 1, (double)G.aniso);
}

static void gl_setup(void) {
    GLint ok = 0;
    G.prog = glCreateProgram();
    glAttachShader(G.prog, shader(GL_VERTEX_SHADER, VS));
    glAttachShader(G.prog, shader(GL_FRAGMENT_SHADER, FS));
    glBindAttribLocation(G.prog, 0, "a_pos");
    glBindAttribLocation(G.prog, 1, "a_col");
    glBindAttribLocation(G.prog, 2, "a_spec");
    glBindAttribLocation(G.prog, 3, "a_uv");
    glLinkProgram(G.prog);
    glGetProgramiv(G.prog, GL_LINK_STATUS, &ok);
    if (!ok) rt_fatal(NULL, "GL program link failed");
    glUseProgram(G.prog);
    G.u_scale = glGetUniformLocation(G.prog, "u_scale");
    G.u_textured = glGetUniformLocation(G.prog, "u_textured");
    G.u_texop = glGetUniformLocation(G.prog, "u_texop");
    G.u_fog = glGetUniformLocation(G.prog, "u_fog");
    G.u_fogcol = glGetUniformLocation(G.prog, "u_fogcol");
    G.u_spec = glGetUniformLocation(G.prog, "u_spec"); G.u_light = glGetUniformLocation(G.prog, "u_light");
    G.u_atest = glGetUniformLocation(G.prog, "u_atest");
    G.u_aref = glGetUniformLocation(G.prog, "u_aref");
    G.u_afunc = glGetUniformLocation(G.prog, "u_afunc");
    glUniform1i(glGetUniformLocation(G.prog, "u_tex"), 0);

    /* offscreen target at the console's output size; multisampled when anti-aliasing is on */
    {
        GLint max_samples = 0;
        int want = rt_cfg_int("antialias", 4);
        glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
        G.samples = want <= 1 ? 0 : want > max_samples ? max_samples : want;
        if (G.samples < 2) G.samples = 0;
        G.aniso = 1.0f;
        if (epoxy_gl_version() >= 46 || epoxy_has_gl_extension("GL_EXT_texture_filter_anisotropic") ||
            epoxy_has_gl_extension("GL_ARB_texture_filter_anisotropic")) {
            GLfloat max_aniso = 1.0f;
            glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &max_aniso);
            G.aniso = (float)rt_cfg_int("anisotropy", 16);
            if (G.aniso > max_aniso) G.aniso = max_aniso;
            if (G.aniso < 1.0f) G.aniso = 1.0f;
        }
    }
    targets();
    glUniform2f(G.u_scale, 2.0f / (float)G.W, 2.0f / (float)G.H);
    G.TW = G.W; G.TH = G.H;
    glViewport(0, 0, (GLsizei)G.W, (GLsizei)G.H);
    glEnable(GL_SCISSOR_TEST);
    G.sx0 = 0; G.sy0 = 0; G.sx1 = (int)G.W; G.sy1 = (int)G.H;
    glScissor(0, 0, (GLsizei)G.W, (GLsizei)G.H);
    glClearColor(0, 0, 0, 1);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glGenTextures(1, &G.screen_tex);
    glBindTexture(GL_TEXTURE_2D, G.screen_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)G.W, (GLsizei)G.H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
}

static void scissor(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)G.TW) x1 = (int)G.TW;
    if (y1 > (int)G.TH) y1 = (int)G.TH;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    glScissor(x0, (GLint)G.TH - y1, x1 - x0, y1 - y0);
}

static const GLenum CMP[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };

static void tex_params(int id, const GfxState *s) {
    GLenum wrap = s->address == GFX_ADDR_WRAP ? GL_REPEAT : s->address == GFX_ADDR_MIRROR ? GL_MIRRORED_REPEAT : GL_CLAMP_TO_EDGE;
    /* mipmaps the driver made: trilinear whenever the game filters linearly; point stays point */
    int mip = G.tex_auto[id] ? (s->linear ? 3 : 0) : G.tex_levels[id] > 1 ? s->mip : 0;
    if (G.tex_linear[id] == s->linear + 1 && G.tex_addr[id] == s->address + 1 && G.tex_mip[id] == mip + 1) return;
    G.tex_linear[id] = (uint8_t)(s->linear + 1);
    G.tex_addr[id] = (uint8_t)(s->address + 1);
    G.tex_mip[id] = (uint8_t)(mip + 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (GLint)wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (GLint)wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, s->linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    !mip ? (s->linear ? GL_LINEAR : GL_NEAREST)
                    : mip == 3 ? (s->linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR)
                    : (s->linear ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST));
}

static void draw(const Cmd *c) {
    const GfxState *s = &c->st;
    const GfxVertex *v = (const GfxVertex *)c->data;
    int textured = s->tex > 0 && s->tex < MAX_TEX && G.tex[s->tex];
    if (s->blend) {
        static const GLenum SRC[4] = {GL_SRC_ALPHA, GL_SRC_ALPHA, GL_ZERO, GL_DST_COLOR};
        static const GLenum DST[4] = {GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO};
        glEnable(GL_BLEND);
        glBlendFunc(SRC[s->blend_fn & 3], DST[s->blend_fn & 3]);
    } else glDisable(GL_BLEND);
    if (s->depth_test) { glEnable(GL_DEPTH_TEST); glDepthFunc(CMP[s->depth_func & 7]); glDepthMask(s->depth_write && !gfx_light_pass(s) ? GL_TRUE : GL_FALSE); }
    else glDisable(GL_DEPTH_TEST);
    if (gfx_light_pass(s)) { glEnable(GL_POLYGON_OFFSET_FILL); if (s->depth_write == LIGHT_PLACED) glPolygonOffset(0, -(float)LIGHT_PLACED_OFFSET); else glPolygonOffset(-(float)GFX_LIGHT_DEPTH_SLOPE, -(float)GFX_LIGHT_DEPTH_OFFSET); }   /* gfx.h */
    else glDisable(GL_POLYGON_OFFSET_FILL);
    glUniform1i(G.u_textured, textured);
    if (textured) { glBindTexture(GL_TEXTURE_2D, G.tex[s->tex]); tex_params(s->tex, s); }
    glUniform1i(G.u_texop, s->texop);
    glUniform1i(G.u_spec, s->specular);
    glUniform1i(G.u_light, gfx_light_pass(s));
    glUniform1i(G.u_atest, s->alpha_test);
    glUniform1i(G.u_afunc, s->alpha_func);
    glUniform1f(G.u_aref, (float)s->alpha_ref);
    glUniform1i(G.u_fog, s->fog);
    glUniform3f(G.u_fogcol, ((s->fog_color >> 16) & 255) / 255.0f, ((s->fog_color >> 8) & 255) / 255.0f, (s->fog_color & 255) / 255.0f);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GfxVertex), &v->x);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GfxVertex), &v->color);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GfxVertex), &v->spec);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(GfxVertex), &v->u);
    glDrawArrays(c->i[0] == GFX_TRIS ? GL_TRIANGLES : c->i[0] == GFX_LINES ? GL_LINES : GL_POINTS, 0, c->i[1]);
}

/* draws rows y0..y1 of a screen-sized texture at the same rows of the target */
static void band_quad(GLuint tex, uint32_t y0, uint32_t y1) {
    static GfxVertex q[6];
    Cmd c;
    /* the screen texture is display-sized; a mode-sized surface uses its top-left TW x TH */
    float W = (float)G.TW, H = (float)G.H, a = (float)y0, b = (float)y1, u1 = (float)G.TW / (float)G.W;
    int i;
    memset(q, 0, sizeof q);
    q[0].x = 0; q[0].y = a; q[0].u = 0; q[0].v = a / H;
    q[1].x = W; q[1].y = a; q[1].u = u1; q[1].v = a / H;
    q[2].x = W; q[2].y = b; q[2].u = u1; q[2].v = b / H;
    q[3] = q[0]; q[4] = q[2];
    q[5].x = 0; q[5].y = b; q[5].u = 0; q[5].v = b / H;
    for (i = 0; i < 6; i++) { q[i].rhw = 1; q[i].color = 0xFFFFFFFFu; q[i].spec = 0xFF000000u; }
    memset(&c, 0, sizeof c);
    c.i[0] = GFX_TRIS; c.i[1] = 6; c.data = q;
    c.st.texop = GFX_TEX_DECAL;
    glDisable(GL_SCISSOR_TEST);
    glBindTexture(GL_TEXTURE_2D, tex);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glUniform1i(G.u_textured, 1);
    glUniform1i(G.u_texop, GFX_TEX_DECAL);
    glUniform1i(G.u_spec, 0); glUniform1i(G.u_light, 0); glUniform1i(G.u_atest, 0); glUniform1i(G.u_fog, 0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GfxVertex), &q->x);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GfxVertex), &q->color);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GfxVertex), &q->spec);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(GfxVertex), &q->u);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glEnable(GL_SCISSOR_TEST);
}

/* NFS3_SHOT=n[,n...]: save those presented frames as shot_<n>.bmp (debug aid) */
static void save_bmp(uint32_t frame) {
    char name[64];
    uint32_t w = G.W, h = G.H, size = w * h * 4, y;
    uint8_t hdr[54] = {'B', 'M'};
    uint8_t *px = (uint8_t *)malloc(size);
    FILE *f;
    if (G.vk) {
        uint8_t *top = (uint8_t *)malloc(size);
        vk_read_picture((uint32_t *)top);
        for (y = 0; y < h; y++) memcpy(px + (h - 1 - y) * w * 4, top + y * w * 4, w * 4);
        free(top);
    } else
    glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_BGRA, GL_UNSIGNED_BYTE, px);   /* bottom row first, as BMP wants */
    snprintf(name, sizeof name, "shot_%u.bmp", frame);
    f = fopen(name, "wb");
    if (f) {
        uint32_t v[] = {54 + size, 0, 54, 40, w, h};
        memcpy(hdr + 2, &v[0], 4); memcpy(hdr + 10, &v[2], 4); memcpy(hdr + 14, &v[3], 4);
        memcpy(hdr + 18, &v[4], 4); memcpy(hdr + 22, &v[5], 4);
        hdr[26] = 1; hdr[28] = 32;
        fwrite(hdr, 1, 54, f);
        for (y = 0; y < h; y++) fwrite(px + y * w * 4, 1, w * 4, f);
        fclose(f);
        rt_log("gfx: saved %s", name);
    }
    free(px);
}
static uint32_t shot_frame;
static void maybe_shot_skip(void) { shot_frame++; }
static void maybe_shot(void) {
#define frame shot_frame
    const char *e = getenv("NFS3_SHOT");
    frame++;
    if (frame % 300 == 0) {
        extern uint64_t native_split_calls, native_split_points, native_whole_points, native_split_back, native_split_busy;   /* native.c */
        rt_log("gfx: %u frames presented", frame);
        if (native_split_calls)
            rt_log("native split: %u calls, %u points on two cores, %u on one; helper parts taken back %u, helper busy %u (last 300 frames)",
                   (unsigned)native_split_calls, (unsigned)native_split_points, (unsigned)native_whole_points,
                   (unsigned)native_split_back, (unsigned)native_split_busy);
        native_split_calls = native_split_points = native_whole_points = native_split_back = native_split_busy = 0;
    }
    static uint32_t t0, done;           /* entries ending in s are seconds after the first frame */
    uint32_t now = SDL_GetTicks(), i = 0;
    if (frame == 1) t0 = now;
    while (e && *e) {
        char *end;
        unsigned long v = strtoul(e, &end, 10);
        if (*end == 's') {
            if (i < 32 && !(done >> i & 1) && now - t0 >= v * 1000u) { done |= 1u << i; save_bmp(frame); break; }
            end++;
        } else if (v == frame) { save_bmp(frame); break; }
        i++;
        e = *end ? end + 1 : end;
    }
#undef frame
}

/* point drawing at the current surface: the display-sized one or the mode-sized one */
static void bind_target(void) {
    glBindFramebuffer(GL_FRAMEBUFFER, G.small ? G.sfbo : G.fbo);
    glViewport(0, 0, (GLsizei)G.TW, (GLsizei)G.TH);
    glUniform2f(G.u_scale, 2.0f / (float)G.TW, 2.0f / (float)G.TH);
    scissor(G.sx0, G.sy0, G.sx1, G.sy1);
}

static void set_target(const Cmd *c) {
    uint32_t w = (uint32_t)c->i[0], h = (uint32_t)c->i[1];
    G.small = w != 0; G.menu_fresh = 0; G.menu_2d = 1; G.menu_open = 0;
    if (G.small) {
        if (!G.sfbo || w != G.TW || h != G.TH) {
            if (G.sfbo) { glDeleteFramebuffers(1, &G.sfbo); glDeleteTextures(1, &G.scolor); glDeleteRenderbuffers(1, &G.sdepth); }
            glGenTextures(1, &G.scolor);
            glBindTexture(GL_TEXTURE_2D, G.scolor);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glGenRenderbuffers(1, &G.sdepth);
            glBindRenderbuffer(GL_RENDERBUFFER, G.sdepth);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, (GLsizei)w, (GLsizei)h);
            glGenFramebuffers(1, &G.sfbo);
            glBindFramebuffer(GL_FRAMEBUFFER, G.sfbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, G.scolor, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, G.sdepth);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) rt_fatal(NULL, "GL mode framebuffer incomplete");
            if (G.sharp) {
                if (!G.swas) glGenTextures(1, &G.swas);
                glBindTexture(GL_TEXTURE_2D, G.swas);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glBindTexture(GL_TEXTURE_2D, G.scolor);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
        }
        G.TW = w; G.TH = h;
        G.dx = c->i[2]; G.dy = c->i[3]; G.dw = c->i[4]; G.dh = c->i[5];
    } else { G.TW = G.W; G.TH = G.H; }
    G.sx0 = 0; G.sy0 = 0; G.sx1 = (int)G.TW; G.sy1 = (int)G.TH;
    bind_target();
}

/* the display target's samples averaged into rfbo (the plain image presents and reads use) */
static void resolve(void) {
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, G.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, G.rfbo);
    glBlitFramebuffer(0, 0, (GLint)G.W, (GLint)G.H, 0, 0, (GLint)G.W, (GLint)G.H, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glEnable(GL_SCISSOR_TEST);
}

/* ---- sharp menus: see gfx_vk.c's ---- */
static void menu_start(void) {
    const char *vs = "#version 120\nattribute vec4 a_pos;\nvarying vec2 v_uv;\nvoid main() { v_uv = a_pos.xy * 0.5 + 0.5; gl_Position = vec4(a_pos.xy, 0.0, 1.0); }\n";
    GLint ok = 0;
    G.menu_prog = glCreateProgram();
    glAttachShader(G.menu_prog, shader(GL_VERTEX_SHADER, vs)); glAttachShader(G.menu_prog, shader(GL_FRAGMENT_SHADER, glsl_menu_frag));
    glBindAttribLocation(G.menu_prog, 0, "a_pos");
    glLinkProgram(G.menu_prog);
    glGetProgramiv(G.menu_prog, GL_LINK_STATUS, &ok);
    if (!ok) { rt_log("gfx: sharp menus do not work on this graphics driver"); G.sharp = 0; return; }
    glUseProgram(G.menu_prog);
    glUniform1i(glGetUniformLocation(G.menu_prog, "u_now"), 0); glUniform1i(glGetUniformLocation(G.menu_prog, "u_was"), 1);
    G.mu_size = glGetUniformLocation(G.menu_prog, "u_size"); G.mu_keep = glGetUniformLocation(G.menu_prog, "u_keep");
    glUseProgram(G.prog);
}
static void menu_enlarge(int keep) {
    static const float tri[3][4] = {{-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1}};
    glBindFramebuffer(GL_FRAMEBUFFER, G.fbo);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE); glClearColor(0, 0, 0, 1);
    if (!keep || G.menu_depth) glClear((keep ? 0 : GL_COLOR_BUFFER_BIT) | GL_DEPTH_BUFFER_BIT);
    G.menu_depth = 0;
    glViewport(G.dx, (GLint)G.H - G.dy - G.dh, G.dw, G.dh);
    glUseProgram(G.menu_prog);
    glUniform2f(G.mu_size, (float)G.TW, (float)G.TH); glUniform1f(G.mu_keep, (float)keep);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, G.swas); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, G.scolor);
    glDisableVertexAttribArray(1); glDisableVertexAttribArray(2); glDisableVertexAttribArray(3);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof tri[0], tri);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEnableVertexAttribArray(1); glEnableVertexAttribArray(2); glEnableVertexAttribArray(3);
    glUseProgram(G.prog);
    glEnable(GL_SCISSOR_TEST);
    bind_target();
    G.menu_2d = 0;
}
static void menu_begin(void) {
    if (!G.menu_fresh) menu_enlarge(0);
    else if (G.menu_2d || G.menu_depth) menu_enlarge(1);
    G.menu_fresh = G.menu_open = 1;
}
static void menu_flat(void) {
    if (G.menu_open) {
        glBindTexture(GL_TEXTURE_2D, G.swas);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, (GLsizei)G.TW, (GLsizei)G.TH);
        G.menu_open = 0;
    }
    G.menu_2d = 1;
}
static void menu_done(void) {
    if (G.menu_2d) menu_enlarge(G.menu_fresh);
    G.menu_fresh = G.menu_open = 0; G.menu_2d = 0;
}
static void draw(const Cmd *c);
static void menu_draw(const Cmd *c) {
    static GfxVertex *b; static int room_for;
    const GfxVertex *v = (const GfxVertex *)c->data;
    const float kx = (float)G.dw / (float)G.TW, ky = (float)G.dh / (float)G.TH;
    const int n = c->i[1], solid = c->i[0] == GFX_TRIS && n > 0 && (c->st.depth_test || (G.menu_open && c->st.blend && c->st.blend_fn == GFX_BLEND_ADD));       /* or the flares of its lights */
    const uint32_t w = G.TW, h = G.TH;
    const int s0 = G.sx0, s1 = G.sy0, s2 = G.sx1, s3 = G.sy1;
    Cmd large = *c;
    int i;
    if (solid) menu_begin(); else menu_flat();
    draw(c);
    if (!solid) return;
    if (n > room_for) { room_for = n * 2; b = (GfxVertex *)realloc(b, (size_t)room_for * sizeof *b); if (!b) rt_fatal(NULL, "out of memory"); }
    for (i = 0; i < n; i++) { b[i] = v[i]; b[i].x = (float)G.dx + v[i].x * kx; b[i].y = (float)G.dy + v[i].y * ky; }
    large.data = (void *)b;
    G.small = 0; G.TW = G.W; G.TH = G.H;
    G.sx0 = G.dx + (int)SDL_floorf((float)s0 * kx); G.sy0 = G.dy + (int)SDL_floorf((float)s1 * ky); G.sx1 = G.dx + (int)SDL_ceilf((float)s2 * kx); G.sy1 = G.dy + (int)SDL_ceilf((float)s3 * ky);
    bind_target();
    draw(&large);
    G.small = 1; G.TW = w; G.TH = h; G.sx0 = s0; G.sy0 = s1; G.sx1 = s2; G.sy1 = s3;
    bind_target();
}

/* The frames-per-second counter (port.txt fps_counter = 1; F11 shows and hides it), with what draws: over the
 * finished picture with small cleared rectangles, so it changes no state the game's drawing uses. */
static int fps_on = -1;
static char told[48];                   /* a few words shown there for a moment */
static uint64_t told_until;
static void gl_fill(int x, int y, int w, int h, uint32_t argb) {
    glClearColor((argb >> 16 & 255) / 255.0f, (argb >> 8 & 255) / 255.0f, (argb & 255) / 255.0f, 1);
    glScissor(x, y, w, h); glClear(GL_COLOR_BUFFER_BIT);
}
static int fps_top;                     /* Vulkan counts rows from the top: the two edges of the picture, added */
static void vk_fill_up(int x, int y, int w, int h, uint32_t argb) { vk_fill(x, fps_top - y - h, w, h, argb); }
static void fps_draw(int px, int py, int pw, int ph) {
    void (*fill)(int x, int y, int w, int h, uint32_t argb) = G.vk ? vk_fill_up : gl_fill;
    /* 3 x 5 dots, top row first */
    static const uint16_t digit[] = {0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7292, 0x7BEF, 0x7BCF};
    static const uint16_t letter[] = {0x2BED, 0x6BAE, 0x3923, 0x6B6E, 0x79E7, 0x79E4, 0x396B, 0x5BED, 0x7497, 0x126A, 0x5BAD, 0x4927, 0x5FED,
                                      0x6B6D, 0x7B6F, 0x7BE4, 0x7B79, 0x7BF5, 0x79CF, 0x7492, 0x5B6F, 0x5B6A, 0x5BFD, 0x5AAD, 0x5A92, 0x72A7};
    static uint64_t from; static int frames, fps;
    uint64_t now = SDL_GetTicks();
    char t[96] = "";
    int n, k, i, s, x, y;
    if (fps_on < 0) fps_on = !x86_det && rt_cfg_int("fps_counter", 0) != 0;
    frames++;
    if (!from) from = now;
    if (now - from >= 500) { fps = (int)((frames * 1000ull + (now - from) / 2) / (now - from)); from = now; frames = 0; }
    if (fps_on) snprintf(t, sizeof t, "%d FPS %s", fps, G.vk ? "VULKAN" : "OPENGL");
    if (now < told_until) snprintf(t + strlen(t), sizeof t - strlen(t), "%s%s", fps_on ? "   " : "", told);
    if (!(n = (int)strlen(t))) return;
    s = ph / 240 > 1 ? ph / 240 : 1;
    x = px + (pw - n * 4 * s) / 2; y = py + 3 * s;             /* bottom middle: clear of the game's gauges, map and list */
    fps_top = 2 * py + ph;
    if (!G.vk) glEnable(GL_SCISSOR_TEST);
    fill(x - 2 * s, y - 2 * s, n * 4 * s + 3 * s, 9 * s, 0xFF000000u);
    for (k = 0; k < n; k++) {
        const int f = t[k] >= '0' && t[k] <= '9' ? digit[t[k] - '0'] : t[k] >= 'A' && t[k] <= 'Z' ? letter[t[k] - 'A'] : t[k] == ':' ? 0x0410 : 0;
        for (i = 0; i < 15; i++)
            if (f >> (14 - i) & 1) fill(x + (k * 4 + i % 3) * s, y + (4 - i / 3) * s, s, s, 0xFFFFC233u);
    }
    if (!G.vk) glDisable(GL_SCISSOR_TEST);
}

/* Glow and colours (port.txt glow = off, soft or strong; colors = original, vivid or sunset), in Vulkan only.
 * F10, or a controller's right stick pressed in, goes to the next colours while you drive, and that is kept. */
static int fx_glow = -1, fx_look, fx_shade, fx_wet, fx_rays, fx_blur;
static int fx_level(const char *key) { const char *v = rt_cfg_str(key, "off"); return !SDL_strcasecmp(v, "strong") ? 2 : !SDL_strcasecmp(v, "soft") || !SDL_strcasecmp(v, "on") ? 1 : 0; }
static const char *const look_key[] = {"original", "vivid", "sunset"}, *const look_name[] = {"ORIGINAL", "VIVID", "WARM SUNSET"};
static void effects(int race, float fog) {
    if (fx_glow < 0) {
        const char *g = rt_cfg_str("glow", "off"), *c = rt_cfg_str("colors", "original");
        int i;
        fx_glow = !SDL_strcasecmp(g, "soft") ? 1 : !SDL_strcasecmp(g, "strong") ? 2 : 0;
        for (i = 0; i < 3; i++) if (!SDL_strcasecmp(c, look_key[i])) fx_look = i;
        fx_shade = fx_level("contact_shading"); fx_wet = fx_level("wet_roads"); fx_rays = fx_level("sun_rays"); fx_blur = fx_level("speed_blur");
        if (fx_glow || fx_look || fx_shade || fx_wet || fx_rays || fx_blur)
            rt_log("gfx: glow %d, colors %s, contact shading %d, wet roads %d, sun rays %d, speed blur %d", fx_glow, look_key[fx_look], fx_shade, fx_wet, fx_rays, fx_blur);
    }
    {
        const VkFx f = {fx_glow, fx_look, fx_shade, fx_wet, fx_rays, fx_blur, race, fog};
        vk_effects(&f);
    }
}
static void next_look(void) {
    if (!rt_race_display) return;
    if (G.vk) {
        effects(1, 0);
        fx_look = (fx_look + 1) % 3;
        rt_cfg_save("colors", look_key[fx_look]);
        snprintf(told, sizeof told, "COLORS: %s", look_name[fx_look]);
    } else snprintf(told, sizeof told, "COLORS NEED VULKAN");
    told_until = SDL_GetTicks() + 2000;
}

static void present_vk(int vsync) {
    static const VkHooks hooks = {maybe_shot, fps_draw};
    int r[4] = {G.px, G.py, G.pw, G.ph};
    vk_present(vsync, r, &hooks);
    G.px = r[0]; G.py = r[1]; G.pw = r[2]; G.ph = r[3];
}

static void present(int vsync) {
    int ww, wh, dw, dh, dx, dy;
    GLuint out = G.fbo;                 /* the plain display-sized image */
    if (G.small && G.sharp) menu_done();
    if (G.small && !G.sharp) {          /* the mode-sized surface, scaled into the display one */
        out = G.rfbo;
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, out);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, G.sfbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, out);
        glBlitFramebuffer(0, 0, (GLint)G.TW, (GLint)G.TH, G.dx, (GLint)G.H - G.dy - G.dh, G.dx + G.dw, (GLint)G.H - G.dy,
                          GL_COLOR_BUFFER_BIT, GL_LINEAR);
    } else if (G.samples) { resolve(); out = G.rfbo; }
    glBindFramebuffer(GL_FRAMEBUFFER, out);
    maybe_shot();
    SDL_GetWindowSizeInPixels(G.win, &ww, &wh);
    /* letterbox into the window, keeping the output's aspect ratio */
    if ((int64_t)ww * G.H > (int64_t)wh * G.W) { dh = wh; dw = (int)((int64_t)wh * G.W / G.H); }
    else { dw = ww; dh = (int)((int64_t)ww * G.H / G.W); }
    dx = (ww - dw) / 2; dy = (wh - dh) / 2;
    G.px = dx; G.py = dy; G.pw = dw; G.ph = dh;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, out);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBlitFramebuffer(0, 0, (GLint)G.W, (GLint)G.H, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    fps_draw(dx, dy, dw, dh);
    {   /* NFS3_FAKE_HZ=n (debug aid): no swap; presents paced as a display of n Hz would (remote desktop shows 32) */
        static int hz = -1; static uint64_t next;
        if (hz < 0) { const char *e = getenv("NFS3_FAKE_HZ"); hz = e ? atoi(e) : 0; }
        if (hz > 0) {
            uint64_t now, per = 1000000u / (uint32_t)hz;
            glFinish();
            now = plat_ticks_us();
            if (next < now) next = now + per - (now - next) % per;
            while ((now = plat_ticks_us()) < next) { if (next - now > 2000u) SDL_Delay(1); }
            next += per;
        } else { SDL_GL_SetSwapInterval(vsync ? 1 : 0); SDL_GL_SwapWindow(G.win); }
    }
    glEnable(GL_SCISSOR_TEST);
    bind_target();
}

/* A window position (SDL window coordinates, as mouse events give them) as 0..1 across the picture the
 * game draws (its mode-sized surface where it has one); outside it the values go past 0..1. Render
 * thread (where the events come). 0 before the first frame. */
int gfx_window_to_game(float x, float y, float *u, float *v) {
    int ww, wh, dw, dh;
    float fx, fy;
    if (!G.win || G.pw <= 0 || G.ph <= 0) return 0;
    SDL_GetWindowSize(G.win, &ww, &wh);
    SDL_GetWindowSizeInPixels(G.win, &dw, &dh);
    if (ww <= 0 || wh <= 0) return 0;
    fx = (x * dw / ww - G.px) / G.pw;          /* 0..1 across the display image */
    fy = (y * dh / wh - G.py) / G.ph;
    if (G.small && G.dw > 0 && G.dh > 0) {             /* the mode-sized surface inside it */
        fx = (fx * G.W - G.dx) / G.dw;
        fy = (fy * G.H - G.dy) / G.dh;
    }
    *u = fx; *v = fy;
    return 1;
}

static void execute_vk(Cmd *c) {
    const int *i = c->i;
    switch (c->op) {
    case C_VIEWPORT: vk_viewport(i[0], i[1], i[2], i[3]); break;
    case C_CLEAR: vk_clear(i[0], i[1], i[2], i[3], c->u, i[4], i[5]); break;
    case C_DRAW: effects(c->u != 0, c->fog); vk_draw(&c->st, i[0], (const GfxVertex *)c->data, (uint32_t)i[1]); break;
    case C_TEXNEW: vk_tex_new(i[0], (uint32_t)i[1], (uint32_t)i[2], (uint32_t)i[3], (uint32_t)i[4], (uint32_t)i[5]); break;
    case C_TEXUP: vk_tex_upload(i[0], (uint32_t)i[1], (uint32_t)i[2], (uint32_t)i[3], (const uint32_t *)c->data); break;
    case C_TEXFREE: vk_tex_free(i[0]); break;
    case C_READ: vk_read((uint32_t *)c->data); c->data = NULL; break;
    case C_WRITE: vk_write_rows((const uint32_t *)c->data, (uint32_t)i[0], (uint32_t)i[1], (uint32_t)i[2]); break;
    case C_VIEW: vk_view((const VkView *)c->data); break;
    case C_MESH: vk_rt_mesh(i[0], (RtMesh *)c->data); break;
    case C_SCENE: vk_rt_scene((const RtScene *)c->data); break;
    case C_TARGET:
        G.small = i[0] != 0; G.dx = i[2]; G.dy = i[3]; G.dw = i[4]; G.dh = i[5];       /* for gfx_window_to_game */
        vk_target((uint32_t)i[0], (uint32_t)i[1], i[2], i[3], i[4], i[5]);
        break;
    }
}

/* NFS3_SKIP=n (debug aid): nothing is drawn before presented frame n, to be there sooner */
static int skip(Cmd *c) {
    static long n = -1, at;
    if (n < 0) { const char *e = getenv("NFS3_SKIP"); n = e ? atol(e) : 0; }
    if (at >= n) return 0;
    if (c->op == C_PRESENT) { at++; maybe_shot_skip(); SDL_LockMutex(G.m); G.frames_queued--; SDL_SignalCondition(G.frame_cv); SDL_UnlockMutex(G.m); return 1; }
    return c->op == C_DRAW || c->op == C_CLEAR || c->op == C_WRITE;
}

static void execute(Cmd *c) {
    if (skip(c)) return;
    if (G.vk && c->op != C_PRESENT) { execute_vk(c); return; }
    switch (c->op) {
    case C_VIEWPORT:
        G.sx0 = c->i[0]; G.sy0 = c->i[1]; G.sx1 = c->i[2]; G.sy1 = c->i[3];
        scissor(G.sx0, G.sy0, G.sx1, G.sy1);
        break;
    case C_CLEAR:
        if (G.small && G.sharp) { if (c->i[4]) menu_flat(); if (c->i[5]) G.menu_depth = 1; }
        scissor(c->i[0], c->i[1], c->i[2], c->i[3]);
        glClearColor(((c->u >> 16) & 255) / 255.0f, ((c->u >> 8) & 255) / 255.0f, (c->u & 255) / 255.0f, 1.0f);
        glDepthMask(GL_TRUE);
        glClear((c->i[4] ? GL_COLOR_BUFFER_BIT : 0) | (c->i[5] ? GL_DEPTH_BUFFER_BIT : 0));
        scissor(G.sx0, G.sy0, G.sx1, G.sy1);
        break;
    case C_DRAW: if (G.small && G.sharp) menu_draw(c); else draw(c); break;
    case C_PRESENT:
        if (G.vk) present_vk(c->i[0]); else present(c->i[0]);
        SDL_LockMutex(G.m);
        G.frames_queued--;
        SDL_SignalCondition(G.frame_cv);
        SDL_UnlockMutex(G.m);
        break;
    case C_TEXNEW:
        if (G.tex[c->i[0]]) glDeleteTextures(1, &G.tex[c->i[0]]);       /* another size for it */
        glGenTextures(1, &G.tex[c->i[0]]);
        glBindTexture(GL_TEXTURE_2D, G.tex[c->i[0]]);
        G.tex_levels[c->i[0]] = (uint8_t)(c->i[3] & 0xFF);
        G.tex_auto[c->i[0]] = (c->i[3] & GFX_TEX_AUTOMIP) != 0;
        G.tex_linear[c->i[0]] = G.tex_addr[c->i[0]] = G.tex_mip[c->i[0]] = 0;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (c->i[3] & 0xFF) - 1);
        if (G.tex_auto[c->i[0]] && G.aniso > 1.0f) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, G.aniso);
        break;
    case C_TEXUP:
        glBindTexture(GL_TEXTURE_2D, G.tex[c->i[0]]);
        glTexImage2D(GL_TEXTURE_2D, c->i[1], GL_RGBA8, c->i[2], c->i[3], 0, GL_BGRA, GL_UNSIGNED_BYTE, c->data);
        break;
    case C_TEXFREE: glDeleteTextures(1, &G.tex[c->i[0]]); G.tex[c->i[0]] = 0; break;
    case C_READ: {
        uint32_t *out = (uint32_t *)c->data, row;
        uint32_t *tmp = (uint32_t *)malloc((size_t)G.TW * G.TH * 4);
        if (!G.small && G.samples) { resolve(); glBindFramebuffer(GL_READ_FRAMEBUFFER, G.rfbo); }
        glReadPixels(0, 0, (GLsizei)G.TW, (GLsizei)G.TH, GL_BGRA, GL_UNSIGNED_BYTE, tmp);
        for (row = 0; row < G.TH; row++) memcpy(out + row * G.TW, tmp + (G.TH - 1 - row) * G.TW, G.TW * 4);
        free(tmp);
        bind_target();
        c->data = NULL;
        break;
    }
    case C_WRITE:
        if (G.small && G.sharp) menu_flat();
        glBindTexture(GL_TEXTURE_2D, G.screen_tex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, c->i[0], (GLsizei)c->i[2], c->i[1] - c->i[0], GL_BGRA, GL_UNSIGNED_BYTE, c->data);
        band_quad(G.screen_tex, (uint32_t)c->i[0], (uint32_t)c->i[1]);   /* top row first, like the vertices */
        break;
    case C_TARGET: set_target(c); break;
    }
}

static SDL_Window *window(SDL_WindowFlags kind) {
    SDL_Window *w = SDL_CreateWindow("ThirdGear", 1280, 720, kind | SDL_WINDOW_RESIZABLE);
    /* full screen at the screen's own mode, as Alt+Enter: no mode is set that could fail */
    if (w && !x86_det && (gfx_fullscreen >= 0 ? gfx_fullscreen : rt_cfg_int("fullscreen", 0)) &&
        !SDL_SetWindowFullscreen(w, true))
        rt_log("gfx: no full screen (%s): in a window", SDL_GetError());
    return w;
}

static int start_vk(void) {
    char why[200] = "";
    int want = rt_cfg_int("antialias", 4);
    G.samples = want <= 1 ? 0 : want;
    G.aniso = (float)rt_cfg_int("anisotropy", 16);
    G.win = window(SDL_WINDOW_VULKAN);
    vk_sharp_menus(G.sharp);
    vk_rt_want(SDL_strcasecmp(rt_cfg_str("ray_tracing", "off"), "on") == 0);
    if (!G.win) snprintf(why, sizeof why, "%s", SDL_GetError());
    else if (vk_start(G.win, &G.W, &G.H, G.bw, G.bh, &G.samples, &G.aniso, !SDL_strcasecmp(rt_cfg_str("lighting", "original"), "smooth"), why, sizeof why)) { G.TW = G.W; G.TH = G.H; return 1; }
    rt_log("gfx: no Vulkan (%s): OpenGL draws", why);
    if (G.win) SDL_DestroyWindow(G.win);
    G.win = NULL;
    return 0;
}

static void start_gl(void) {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    G.win = window(SDL_WINDOW_OPENGL);
    if (!G.win) rt_fatal(NULL, "SDL window: %s", SDL_GetError());
    G.ctx = SDL_GL_CreateContext(G.win);
    if (!G.ctx) rt_fatal(NULL, "OpenGL does not start (the graphics card's driver may be missing): %s", SDL_GetError());
    SDL_GL_MakeCurrent(G.win, G.ctx);
    /* without the card's driver Windows gives OpenGL 1.1: the first missing function would end the program */
    if (epoxy_gl_version() < 21 || (epoxy_gl_version() < 30 && !epoxy_has_gl_extension("GL_ARB_framebuffer_object")))
        rt_fatal(NULL, "This game needs OpenGL 2.1 with framebuffer objects; the graphics driver has OpenGL %d.%d. Install the graphics card's own driver.",
                 epoxy_gl_version() / 10, epoxy_gl_version() % 10);
    gl_setup();
    if (G.sharp) menu_start();
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2); glEnableVertexAttribArray(3);
    rt_log("gfx: OpenGL %s, %s; render target %ux%u", glGetString(GL_VERSION), glGetString(GL_RENDERER), G.W, G.H);
}

static int render_thread(void *arg) {
    const char *e = getenv("NFS3_RENDERER");            /* over port.txt's (tests) */
    (void)arg;
    G.sharp = !SDL_strcasecmp(rt_cfg_str("sharp_menus", "off"), "on");
    G.vk = !SDL_strcasecmp(e ? e : rt_cfg_str("renderer", "opengl"), "vulkan") && start_vk();
    if (!G.vk) start_gl();
    SDL_SignalSemaphore(G.ready);
    for (;;) {
        Cmd *c;
        SDL_Event e;
        while (SDL_PollEvent(&e))
            if (e.type == SDL_EVENT_QUIT) { rt_log("window closed"); exit(0); }
            else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT))
                SDL_SetWindowFullscreen(G.win, !(SDL_GetWindowFlags(G.win) & SDL_WINDOW_FULLSCREEN));   /* Alt+Enter: full screen */
            else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F11) fps_on = fps_on != 1;
            else if ((e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F10) || input_look_button(&e)) next_look();
            else input_sdl_event(&e);
        SDL_LockMutex(G.m);
        if (!G.head) SDL_WaitConditionTimeout(G.cv, G.m, 10);
        c = G.head;
        G.head = G.tail = NULL;
        SDL_UnlockMutex(G.m);
        while (c) {
            Cmd *n = c->next;
            execute(c);
            if (c->done) SDL_SignalSemaphore(c->done);
            else { free(c->data); free(c); }
            c = n;
        }
    }
    return 0;
}

/* ---- gfx.h ------------------------------------------------------------------------ */
void gfx_open(uint32_t *width, uint32_t *height) {
    /* the race resolution: NFS3_RES, else port.txt's resolution (WxH, or auto: the monitor's own size,
     * e.g. 3840x2160 on a 4K screen); 1920x1080 in deterministic mode, so captures stay comparable */
    const char *res = getenv("NFS3_RES");
    unsigned w = 1920, h = 1080;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) rt_fatal(NULL, "SDL: %s", SDL_GetError());
    if (!res && !x86_det) res = rt_cfg_str("resolution", "auto");
    if (res && sscanf(res, "%ux%u", &w, &h) == 2 && w >= 640 && h >= 480) ;
    else if (!x86_det) {
        struct { int w, h; } dm = {0, 0};
        const SDL_DisplayMode *desk = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        w = 1920; h = 1080;
#if defined(_WIN32)
        {   /* the screen's real pixels: SDL reports a scaled size under Windows display scaling */
            DEVMODEA d;
            memset(&d, 0, sizeof d); d.dmSize = sizeof d;
            if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &d) && d.dmPelsWidth >= 640 && d.dmPelsHeight >= 480) {
                dm.w = (int)d.dmPelsWidth; dm.h = (int)d.dmPelsHeight;
            } else if (desk) { dm.w = desk->w; dm.h = desk->h; }
        }
#else
        if (desk) {                      /* in real pixels, whatever the desktop's scaling */
            float k = desk->pixel_density > 0 ? desk->pixel_density : 1.0f;
            dm.w = (int)(desk->w * k + 0.5f); dm.h = (int)(desk->h * k + 0.5f);
        }
#endif
        if (dm.w >= 640 && dm.h >= 480) { w = (unsigned)dm.w; h = (unsigned)dm.h; }
    } else { w = 1920; h = 1080; }
    G.bw = w; G.bh = h;
    {   /* supersample = 1.5 or 2: the picture is drawn that much larger each way and made smaller to show it */
        float k = x86_det && !getenv("NFS3_CFG_supersample") ? 1.0f : (float)atof(rt_cfg_str("supersample", "1"));
        if (k > 1.0f) { k = SDL_min(k, 4.0f); w = (unsigned)((float)w * k + 0.5f) & ~1u; h = (unsigned)((float)h * k + 0.5f) & ~1u; rt_log("gfx: supersampling %gx: %ux%u for %ux%u", (double)k, w, h, G.bw, G.bh); }
    }
    G.W = w; G.H = h;
    input_sdl_init();
    G.m = SDL_CreateMutex();
    G.cv = SDL_CreateCondition();
    G.frame_cv = SDL_CreateCondition();
    G.ready = SDL_CreateSemaphore(0);
    G.next_tex = 1;
    texpack_start(g_textures, rt_cfg_str("texture_pack", ""), !x86_det && rt_cfg_int("texture_save", 0));
    G.thread = SDL_CreateThread(render_thread, "render", NULL);
    SDL_WaitSemaphore(G.ready);
    *width = G.W; *height = G.H;
}

void gfx_close(void) {}

static int g_large = 1;                  /* the viewport is a player's, not the mirror's */
void gfx_viewport(int x0, int y0, int x1, int y1) {
    Cmd *c = cmd(C_VIEWPORT);
    c->i[0] = x0; c->i[1] = y0; c->i[2] = x1; c->i[3] = y1;
    g_large = (x1 - x0) * 2 > (int)G.TW;
    push(c);
}

void gfx_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth) {
    Cmd *c = cmd(C_CLEAR);
    c->i[0] = x0; c->i[1] = y0; c->i[2] = x1; c->i[3] = y1; c->i[4] = clear_color; c->i[5] = clear_depth;
    c->u = color;
    push(c);
}

GfxVertex *gfx_vertex_space(uint32_t n) { (void)n; return NULL; }   /* gfx.h: draws are copied */
void gfx_vertex_touch(GfxVertex *v, uint32_t n) { (void)v; (void)n; }

/* What the effects need from the game, as it is when a frame's drawing starts. The viewers: 0x5e10b0 points to one
 * each, +0x14 the place, +0x2c its right, up and front. The players' cars: 0x5e1124 and 0x9ac on, +0xa0 how they
 * move. 0x6fd4cc: the weather. */
static int g_viewed;
static void mesh_send(int id, RtMesh *m) {
    Cmd *c = cmd(C_MESH);
    c->i[0] = id; c->data = malloc(sizeof *m); memcpy(c->data, m, sizeof *m);
    push(c);
}
static void view_send(void) {
    VkView *v = (VkView *)calloc(2, sizeof *v);
    Cmd *c = cmd(C_VIEW);
    int i, k;
    for (i = 0; i < 2; i++) {
        const uint32_t e = LD32(0x5e10b0u + 4u * (uint32_t)i), car = 0x5e1124u + 0x9acu * (uint32_t)i;
        float m = 0;
        if (e < 0x400000u || e > 0x0B000000u) { if (i) v[1] = v[0]; break; }
        for (k = 0; k < 3; k++) {
            const float w = LDF32(car + 0xa0u + 4u * (uint32_t)k);
            v[i].right[k] = LDF32(e + 0x2cu + 4u * (uint32_t)k); v[i].up[k] = LDF32(e + 0x38u + 4u * (uint32_t)k); v[i].front[k] = LDF32(e + 0x44u + 4u * (uint32_t)k);
            m += w * w;
        }
        v[i].right[3] = LDF32(e + 0x14u); v[i].up[3] = LDF32(e + 0x18u); v[i].front[3] = LDF32(e + 0x1cu);
        v[i].speed = m >= 0 && m < 40000.0f ? SDL_sqrtf(m) : 0;
        v[i].rain = LD32(0x6fd4ccu) != 0;
    }
    c->data = v;
    push(c);
    if (vk_rt_on()) {
        RtScene *s = (RtScene *)malloc(sizeof *s);
        rtscene_now(s, mesh_send);
        c = cmd(C_SCENE); c->data = s; push(c);
    }
}

static void draw_cmd(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    Cmd *c = cmd(C_DRAW);
    c->st = *s;
    c->u = rt_race_display != 0;
    c->fog = thrash_fog_density();
    if (c->u && G.vk && !g_viewed) { g_viewed = 1; view_send(); }
    c->i[0] = prim; c->i[1] = (int)n;
    c->data = malloc(n * sizeof *v);
    memcpy(c->data, v, n * sizeof *v);
    {   /* NFS3_PS3GEOM=1: the PS3 renderer's vertex fix-ups, to compare (debug aid) */
        static int on = -1;
        if (on < 0) on = getenv("NFS3_PS3GEOM") != NULL;
        if (on) {
            GfxVertex *q = (GfxVertex *)c->data;
            uint32_t i;
            float mx = 0.0f;
            for (i = 0; i < n; i++) if (q[i].rhw > mx) mx = q[i].rhw;
            if (mx > 0.0f) { int e; frexpf(mx, &e); float k = ldexpf(1.0f, -e); for (i = 0; i < n; i++) q[i].rhw *= k; }
            for (i = 0; i < n; i++) {
                if (!(q[i].rhw > 0.0f)) q[i].rhw = 1.0f;
                if (q[i].z < 0.0001f) q[i].z = 0.0001f;
                if (q[i].z > 0.9999f) q[i].z = 0.9999f;
            }
        }
    }
    push(c);
}

/* Lights are drawn a little nearer than what they fall on, and more so the steeper it recedes (gfx.h). At the edge of
 * a ridge, a bank or a roof that let light show that falls on what is hidden behind it: as a line of light. So a
 * headlight's light is put nearer here, by each corner's own distance, and never by more than NEARER metres for the
 * slope; and what faces away, which is the hidden side, is not put nearer. Which way round that is, most of the
 * lights say: it is the other one in the mirror and on mirrored tracks. */
#define NEARER 0.03f
#define NEARER_STEPS 64                  /* in all, and at least: the two depths differ by up to about 40 */
void gfx_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    static GfxVertex lit[3072];
    static float way[2];
    if (rt_race_display && n <= 3072 && is_beam(s, prim, v, n)) {
        const float steps = (float)(NEARER_STEPS - LIGHT_PLACED_OFFSET) / 16777216.0f;
        float *w = &way[g_large];
        GfxState t = *s;
        uint32_t i, k;
        memcpy(lit, v, n * sizeof *v);
        for (i = 0; i + 2 < n; i += 3) {
            GfxVertex *q = lit + i;
            const float x1 = q[1].x - q[0].x, y1 = q[1].y - q[0].y, z1 = q[1].z - q[0].z, x2 = q[2].x - q[0].x, y2 = q[2].y - q[0].y, z2 = q[2].z - q[0].z;
            const float a = x1 * y2 - x2 * y1;
            const int flat = q[0].rhw == q[1].rhw && q[0].rhw == q[2].rhw;       /* a lamp's own glow */
            float slope;
            if (!flat) *w = SDL_clamp(*w + (a > 0 ? 1.0f : -1.0f), -3000.0f, 3000.0f);
            if (!flat && a * *w < 0 && SDL_fabsf(*w) > 200.0f) continue;
            slope = SDL_fabsf(a) > 0.001f ? (float)GFX_LIGHT_DEPTH_SLOPE * SDL_max(SDL_fabsf(z1 * y2 - z2 * y1), SDL_fabsf(z2 * x1 - z1 * x2)) / SDL_fabsf(a) : 1.0f;
            for (k = 0; k < 3; k++) {
                const float far = 1.0f - q[k].z;         /* 0.8 / metres, so a metre is far * far / 0.8 */
                q[k].z = SDL_max(q[k].z - SDL_min(slope, NEARER * far * far / 0.8f) - steps, 0.0f);
            }
        }
        t.depth_write = LIGHT_PLACED;
        draw_cmd(&t, prim, lit, n);
        return;
    }
    draw_cmd(s, prim, v, n);
}

void gfx_present(int vsync) {
    Cmd *c = cmd(C_PRESENT);
    static uint32_t n;
    static uint64_t present_end_us;
    uint64_t p_start = plat_ticks_us();
    {   /* NFS3_PACELOG=file (debug aid): one line a present: time, vsync, and the race loop's counters */
        static FILE *pl; static int on = -1;
        if (on < 0) { const char *e = getenv("NFS3_PACELOG"); on = e && (pl = fopen(e, "w")) != NULL; }
        if (on && rt_race_display)
            fprintf(pl, "%llu,%d,%u,%u,%u,%u,%u,%u,%d,%d,%.3f,%.3f\n", (unsigned long long)p_start, vsync, LD32(0x7d36a0u), LD32(0x79c4acu),
                    LD32(0x5efdf8u), LD32(0x560104u), LD32(0x7d36acu), LD32(0x7d36b0u), (int)LD32(0x5e1130u), (int)LD32(0x5e1138u),
                    LDF32(0x5e11c4u), LDF32(0x5e11ccu)), fflush(pl);
    }
    if (present_end_us) rt_frame_stat(p_start - present_end_us, 0);
    rt_det_frame();
    if ((rt_prof_on() || rt_prof_timers_on() || rt_par_sound) && ++n % 100 == 0) sched_stats();     /* with --prof (or the parallel sound), as the consoles log it */
    c->i[0] = vsync;
    SDL_LockMutex(G.m);
    G.frames_queued++;
    SDL_UnlockMutex(G.m);
    push(c);
    {
        uint64_t w0 = plat_ticks_us(), w1;
        SDL_LockMutex(G.m);
        /* At most one frame in flight. The wait lets the other guest threads run, as Windows would: the
         * race's pause menu draws without a pause of its own, so holding the token here starved the game's
         * timer (0x48ed30), which then made up the lost ticks after the menu closed: the race ran too
         * fast for up to a second (#25). Not in det mode, where threads switch at call sites alone. */
        while (G.frames_queued > 1) {
            Cpu *c = x86_det ? NULL : rt_running_cpu();
            if (!c) { SDL_WaitCondition(G.frame_cv, G.m); continue; }
            SDL_WaitConditionTimeout(G.frame_cv, G.m, 1);
            SDL_UnlockMutex(G.m);
            rt_yield(c);
            SDL_LockMutex(G.m);
        }
        SDL_UnlockMutex(G.m);
        w1 = plat_ticks_us();
        rt_frame_record(w1 - p_start, w1 - w0, 0, 0, 0);    /* PC: no GPU or display timing; the wait is for the render thread */
    }
    present_end_us = plat_ticks_us();
    g_viewed = 0;
}

int gfx_tex_new(uint32_t w, uint32_t h, uint32_t levels) {
    Cmd *c = cmd(C_TEXNEW);
    int id = G.next_tex;
    while (G.used[id] || id == 0) { id = (id + 1) % MAX_TEX; if (id == G.next_tex) rt_fatal(NULL, "gfx: out of texture ids"); }
    G.next_tex = (id + 1) % MAX_TEX;
    G.used[id] = 1;
    c->i[0] = id; c->i[1] = c->i[4] = (int)w; c->i[2] = c->i[5] = (int)h; c->i[3] = (int)levels;
    G.game[id].w = w; G.game[id].h = h; G.game[id].levels = levels; G.game[id].ours = 0;
    push(c);
    return id;
}

static void tex_level(int id, uint32_t level, uint32_t w, uint32_t h, void *data) {
    Cmd *c = cmd(C_TEXUP);
    c->i[0] = id; c->i[1] = (int)level; c->i[2] = (int)w; c->i[3] = (int)h; c->data = data;
    push(c);
}
static void tex_renew(int id, uint32_t w, uint32_t h, uint32_t levels) {         /* the same texture in another size */
    Cmd *c = cmd(C_TEXNEW);
    c->i[0] = id; c->i[1] = (int)w; c->i[2] = (int)h; c->i[3] = (int)levels; c->i[4] = (int)G.game[id].w; c->i[5] = (int)G.game[id].h;
    push(c);
}

/* a texture pack's picture (texpack.c) in place of the game's texture, with smaller levels of its own */
static int tex_ours(int id, uint32_t w, uint32_t h, const uint32_t *argb) {
    uint32_t nw, nh, l, n = 1;
    uint32_t *p = texpack_find(argb, w, h, &nw, &nh);
    if (!p) {
        if (G.game[id].ours) { G.game[id].ours = 0; tex_renew(id, G.game[id].w, G.game[id].h, G.game[id].levels); }
        return 0;
    }
    while ((nw | nh) >> n) n++;
    tex_renew(id, nw, nh, n | GFX_TEX_AUTOMIP);
    for (l = 0; l < n; l++) {
        uint32_t *half = l + 1 < n ? texpack_half(p, nw, nh) : NULL;
        tex_level(id, l, nw, nh, p);
        p = half; nw = nw > 1 ? nw / 2 : 1; nh = nh > 1 ? nh / 2 : 1;
    }
    G.game[id].ours = 1;
    return 1;
}

void gfx_tex_upload(int id, uint32_t level, uint32_t w, uint32_t h, const uint32_t *argb) {
    Cmd *c;
    if (!level ? tex_ours(id, w, h, argb) : G.game[id].ours) return;
    c = cmd(C_TEXUP);
    c->i[0] = id; c->i[1] = (int)level; c->i[2] = (int)w; c->i[3] = (int)h;
    c->data = malloc((size_t)w * h * 4);
    memcpy(c->data, argb, (size_t)w * h * 4);
    push(c);
}

void gfx_tex_free(int id) {
    Cmd *c = cmd(C_TEXFREE);
    c->i[0] = id;
    G.used[id] = 0;
    push(c);
}

void gfx_read(uint32_t *argb) {
    Cmd *c = cmd(C_READ);
    c->data = argb;
    push_wait(c);
    free(c);
}

static uint32_t g_tw, g_th;             /* game side: the surface size (gfx_target); 0 = the display */

void gfx_target(uint32_t w, uint32_t h, float scx, float sc, float ox, float oy) {
    Cmd *c = cmd(C_TARGET);
    c->i[0] = (int)w; c->i[1] = (int)h;
    c->i[2] = (int)(ox + 0.5f); c->i[3] = (int)(oy + 0.5f);
    c->i[4] = (int)((float)w * scx + 0.5f); c->i[5] = (int)((float)h * sc + 0.5f);
    g_tw = w; g_th = h;
    push(c);
}

void gfx_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1) {
    Cmd *c;
    uint32_t tw = g_tw ? g_tw : G.W, th = g_tw ? g_th : G.H;
    if (y1 > th) y1 = th;
    if (y0 >= y1) return;
    c = cmd(C_WRITE);
    c->i[0] = (int)y0; c->i[1] = (int)y1; c->i[2] = (int)tw;
    c->data = malloc((size_t)tw * (y1 - y0) * 4);
    memcpy(c->data, argb, (size_t)tw * (y1 - y0) * 4);
    push(c);
}
void gfx_write(const uint32_t *argb) { gfx_write_rows(argb, 0, g_tw ? g_th : G.H); }
