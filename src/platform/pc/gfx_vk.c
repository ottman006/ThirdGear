/* PC graphics in Vulkan 1.0 (gfx_vk.h), drawing what gfx_gl.c's OpenGL draws.
 *
 * A frame is recorded into two command buffers that are submitted together: the first has the textures that came
 * in before anything of this frame used them, the second the drawing. So a frame is normally one render pass,
 * however many textures arrive during it. A texture that changes after it was drawn with ends the pass, and is
 * copied in its place in the order.
 *
 * Two frames are under way at most. Each has its own memory for corners and texels (chunks), and a list of what
 * was given up during it; both are taken back once the GPU is done with the frame.
 *
 * Everything of the draw state that is few-valued is part of the pipeline (shaders/game.frag), made when first
 * needed; the numbers go in push constants.
 *
 * Effects (vk_effects) are for the road scene alone. In a race the game draws the scene with a depth test and the
 * gauges after it without one, so the first draw without one is where the scene is finished: scene_done() then
 * puts the glow and the colours on it. The mirror is another small scene, drawn in its own part of the screen after
 * that, and a split screen has two large ones. What glows is what the game draws as a light: flat sprites facing the
 * viewer, added to the picture (is_lamp). They leave how strong they are in the picture's alpha, which is otherwise
 * not used, and whatever is drawn in front of them takes it away again.
 *
 * Contact shading (shade) is worked out from the depth buffer in scene_done. Smooth light (soft) is chosen at the
 * start, because main then holds numbers finer and larger than 8 bits: fog is worked out at each pixel, and a
 * headlight's light multiplies the surface it falls on, which keeps the road's texture in it, where the game adds
 * grey. Such light is known by its corners: they have the lamp's rhw, which does not go with their depth (is_beam).
 *
 * Wet ground (wet.frag), sun rays (rays.frag) and speed blur (look.frag) are done in scene_done too. They need to
 * know what the game knows: where the viewer is and looks, how fast the car is, and whether it rains (vk_view).
 *
 * For tests: NFS3_VK_CPU=1 allows a processor-drawn Vulkan, NFS3_VK_D32=1 takes the depth format AMD cards have. */
#define VK_NO_PROTOTYPES
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan_core.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "gfx_vk.h"
#include "plat.h"
#include "rt.h"
#include "shaders/game_spv.h"

#define MAX_TEX 8192
#define FRAMES 2
#define COLOR_FMT VK_FORMAT_B8G8R8A8_UNORM

#define INSTANCE_FNS(X) X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceFeatures) \
    X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceMemoryProperties) X(GetPhysicalDeviceFormatProperties) \
    X(EnumerateDeviceExtensionProperties) X(CreateDevice) X(GetDeviceProcAddr) X(DestroySurfaceKHR) X(GetPhysicalDeviceSurfaceSupportKHR) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) X(GetPhysicalDeviceSurfacePresentModesKHR)
#define DEVICE_FNS(X) X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(DeviceWaitIdle) X(AllocateMemory) X(FreeMemory) X(MapMemory) \
    X(InvalidateMappedMemoryRanges) X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) X(DestroyImageView) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(CreateSampler) X(CreateRenderPass) \
    X(CreateFramebuffer) X(DestroyFramebuffer) X(CreateShaderModule) X(DestroyShaderModule) X(CreateDescriptorSetLayout) X(CreatePipelineLayout) \
    X(CreateDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(FreeDescriptorSets) X(UpdateDescriptorSets) X(CreateGraphicsPipelines) \
    X(CreateCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CreateFence) \
    X(WaitForFences) X(ResetFences) X(CreateSemaphore) X(DestroySemaphore) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) \
    X(CmdBlitImage) X(CmdResolveImage) X(CmdClearColorImage) X(CmdClearAttachments) X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindPipeline) \
    X(CmdBindDescriptorSets) X(CmdBindVertexBuffers) X(CmdPushConstants) X(CmdSetViewport) X(CmdSetScissor) X(CmdDraw) \
    X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) X(QueuePresentKHR)
#define X(n) static PFN_vk##n vk##n;
INSTANCE_FNS(X)
DEVICE_FNS(X)
#undef X

/* ---- memory for images: blocks cut up first fit, with the free pieces in order ---- */
typedef struct Span { VkDeviceSize at, size; struct Span *next; } Span;
typedef struct Block { VkDeviceMemory mem; VkDeviceSize size; uint32_t type; int own; Span *free; struct Block *next; } Block;
typedef struct Mem { Block *b; VkDeviceSize at, size; } Mem;
#define BLOCK (32u << 20)

typedef struct Image { VkImage img; VkImageView view; Mem mem; uint32_t w, h, levels; } Image;

typedef struct TexSet { uint32_t key; VkDescriptorSet set; VkDescriptorPool pool; } TexSet;
typedef struct Tex {
    Image im;
    uint32_t gw, gh;                     /* the size that the game gave it: a texture pack's is larger */
    int live, made, automip;
    uint64_t used;                       /* the last recording (V.serial) that drew with it */
    TexSet *sets; int nsets, asets;
} Tex;

typedef struct Chunk { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceSize size, used; } Chunk;

/* given up: destroyed once the GPU has finished the frame it was last used in */
typedef struct Junk { Image im; VkFramebuffer fb[8]; TexSet *sets; int nsets; } Junk;

typedef struct Frame {
    VkCommandPool pool;
    VkCommandBuffer up, cb;
    VkFence fence;
    VkSemaphore got;                     /* the window's image is there */
    int sent;
    Chunk *chunk; int nchunk, achunk;
    Junk *junk; int njunk, ajunk;
} Frame;

typedef struct Target { Image color, depth; VkFramebuffer fb; uint32_t w, h; int ms, main; } Target;     /* main: the kind of pass */

typedef struct Push { float sx, sy, zoff, aref, fog[4]; } Push;
#define GLOWS 6
#define GAIN 0.40f
typedef struct Glow { Image im; VkFramebuffer fb; VkDescriptorSet set; uint32_t w, h; } Glow;
typedef struct Pipe { uint32_t key; VkPipeline p; } Pipe;

static struct {
    SDL_Window *win;
    VkInstance inst;
    VkSurfaceKHR surf;
    VkPhysicalDevice pd;
    VkDevice dev;
    VkQueue queue;
    uint32_t family;
    VkPhysicalDeviceProperties prop;
    VkPhysicalDeviceMemoryProperties memp;
    VkFormat depth_fmt;
    VkSampleCountFlagBits samples;
    float aniso;
    uint32_t W, H;
    Block *blocks;
    /* fixed */
    VkRenderPass pass[2][4];             /* [main][bit 0: colour cleared at the start, bit 1: depth] */
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkShaderModule vs, fs;
    VkSampler sampler[2 * 3 * 3 * 2];
    VkDescriptorPool dpool[256]; int ndpool;
    Pipe *pipes; int npipes, apipes;
    /* surfaces */
    Target main, small;
    Image picture;                       /* W x H, one sample: resolved, or the mode-sized surface scaled */
    Image plain;                         /* soft: the same in 8 bits, to be read */
    Tex screen;                          /* what the processor writes to the surface goes through this */
    Tex white;
    int is_small, dx, dy, dw, dh;
    /* sharp menus: main has the small surface at full size, with the 3D parts drawn there again */
    int large, sharp, menu_fresh, menu_2d, menu_open, menu_depth;     /* wanted; main has this frame; small changed since main had it; since small_was had it; its depth was cleared */
    Image small_was; VkDescriptorSet menu_set[2]; VkDescriptorPool menu_pool; int nmenu; VkPipeline menu_pipe; VkShaderModule menu_fs;
    Tex tex[MAX_TEX];
    /* recording */
    Frame fr[FRAMES], *f;
    int nf;
    uint64_t serial;
    int in_pass, pend;                   /* pend: surface clears that the next pass starts with (bits as pass[]) */
    float pend_color[4];
    int sx0, sy0, sx1, sy1;
    VkPipeline cur_pipe; VkDescriptorSet cur_set; VkBuffer cur_buf; Push cur_push; int push_ok;
    Image *out;                          /* in vk_present: the finished picture */
    VkBuffer rb; VkDeviceMemory rbm; uint8_t *rbp; VkDeviceSize rbs; int rb_coherent;      /* reading back */
    /* effects */
    int glow, look, race, shade, soft;   /* what is wanted (vk_effects) */
    VkFormat fmt;                        /* main's and picture's */
    float fog;                           /* how dense it is where a draw has it worked out here, else 0 */
    double ground[3]; uint32_t ground_n; int light_now;
    double light_sum[3]; uint32_t light_n; float light[3];     /* how bright the scene's corners are, in each colour: this frame's so far, and lately */
    int tested, lamps;                   /* in the scene being drawn: draws with a depth test, and of lights */
    int scene[4], done_at[8][4], ndone;  /* where it is drawn; those finished in this frame */
    VkRenderPass glow_pass[2];           /* [1]: added to what is there */
    VkPipelineLayout post_pl;
    VkShaderModule post_vs, glow_fs, look_fs, shade_fs, smooth_fs;
    VkShaderModule wet_fs, smear_fs, rays_fs;
    VkPipeline glow_pipe[9], wet_pipe, look_pipe[3][2][2];     /* glow_pipe: 3, 4 the shading and its smoothing, 5, 6 wet ground and its, 7, 8 sun rays, 8 added */
    Glow wt[2];
    int wet, rays, blur;                 /* wanted */
    VkView view[2]; int nview;           /* of this frame; nview: large scenes finished in it */
    float sun[2]; int sun_seen;          /* where it is drawn, in the surface's pixels */
    int can_shade;
    VkDescriptorSet picture_set, depth_set;
    Glow sh[2];
    Glow g[GLOWS];
    /* window */
    VkSwapchainKHR sc;
    VkFormat sc_fmt;
    VkExtent2D sc_ext;
    VkImage sci[16]; VkSemaphore done[16];
    uint32_t nsci;
    int sc_vsync, sc_stale;
    int fx, fy, fw, fh; uint32_t *fpx; int fdirty;             /* the overlay's pixels */
} V;

static const char *vk_err(VkResult r) {
    switch (r) {
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "out of memory";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "out of graphics memory";
    case VK_ERROR_DEVICE_LOST: return "the graphics card stopped answering";
    case VK_ERROR_INITIALIZATION_FAILED: return "the driver did not start";
    case VK_ERROR_SURFACE_LOST_KHR: return "the window was lost";
    default: { static char b[32]; snprintf(b, sizeof b, "error %d", (int)r); return b; }
    }
}
static int g_trying = 1;                 /* in vk_start: a failure means OpenGL, not the end */
static VkResult g_fail;
static int good(VkResult r, const char *what) {
    if (r >= 0) return 1;
    if (!g_trying) rt_fatal(NULL, "Vulkan: %s (%s). If this happens again, choose OpenGL in the launcher under Graphics and sound.", vk_err(r), what);
    if (g_fail >= 0) { g_fail = r; rt_log("gfx: Vulkan: %s (%s)", vk_err(r), what); }
    return 0;
}

static int mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    uint32_t i;
    for (i = 0; i < V.memp.memoryTypeCount; i++)
        if (bits >> i & 1 && (V.memp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static int mem_get(const VkMemoryRequirements *q, Mem *out) {
    int type = mem_type(q->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), own = q->size > BLOCK / 4;
    Block *b;
    Span **p, *s;
    if (type < 0) type = mem_type(q->memoryTypeBits, 0);
    if (type < 0) return 0;
    for (b = own ? NULL : V.blocks; b; b = b->next) {
        if (b->own || b->type != (uint32_t)type) continue;
        for (p = &b->free; (s = *p); p = &s->next) {
            VkDeviceSize at = (s->at + q->alignment - 1) / q->alignment * q->alignment, skip = at - s->at;
            if (s->size < skip + q->size) continue;
            out->b = b; out->at = at; out->size = q->size;
            {   /* what is left on both sides stays free */
                VkDeviceSize rest = s->size - skip - q->size;
                if (rest) {
                    if (skip) { Span *n = (Span *)malloc(sizeof *n); n->at = at + q->size; n->size = rest; n->next = s->next; s->next = n; s->size = skip; }
                    else { s->at = at + q->size; s->size = rest; }
                } else if (skip) s->size = skip;
                else { *p = s->next; free(s); }
            }
            return 1;
        }
    }
    {
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, own ? q->size : BLOCK, (uint32_t)type};
        b = (Block *)calloc(1, sizeof *b);
        if (!good(vkAllocateMemory(V.dev, &ai, NULL, &b->mem), "memory")) { free(b); return 0; }
        b->size = ai.allocationSize; b->type = (uint32_t)type; b->own = own;
        b->next = V.blocks; V.blocks = b;
        out->b = b; out->at = 0; out->size = q->size;
        if (!own) { b->free = (Span *)malloc(sizeof *b->free); b->free->at = q->size; b->free->size = b->size - q->size; b->free->next = NULL; }
    }
    return 1;
}

static void mem_put(Mem *m) {
    Block *b = m->b;
    Span **p, *s, *n;
    if (!b) return;
    if (b->own) {
        Block **q = &V.blocks;
        while (*q != b) q = &(*q)->next;
        *q = b->next;
        vkFreeMemory(V.dev, b->mem, NULL); free(b);
    } else {
        for (p = &b->free; *p && (*p)->at < m->at; p = &(*p)->next) ;
        n = (Span *)malloc(sizeof *n); n->at = m->at; n->size = m->size; n->next = *p; *p = n;
        if (n->next && n->at + n->size == n->next->at) { s = n->next; n->size += s->size; n->next = s->next; free(s); }
        if (p != &b->free) {
            Span *prev = (Span *)((char *)p - offsetof(Span, next));
            if (prev->at + prev->size == n->at) { prev->size += n->size; prev->next = n->next; free(n); }
        }
    }
    m->b = NULL;
}

static void image_kill(Image *im) {
    if (im->view) vkDestroyImageView(V.dev, im->view, NULL);
    if (im->img) vkDestroyImage(V.dev, im->img, NULL);
    mem_put(&im->mem);
    memset(im, 0, sizeof *im);
}

static int image_make(Image *im, uint32_t w, uint32_t h, uint32_t levels, VkFormat fmt, VkSampleCountFlagBits s, VkImageUsageFlags use, VkImageAspectFlags aspect) {
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VkMemoryRequirements q;
    memset(im, 0, sizeof *im);
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt;
    ci.extent.width = w; ci.extent.height = h; ci.extent.depth = 1;
    ci.mipLevels = levels; ci.arrayLayers = 1; ci.samples = s; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = use;
    if (!good(vkCreateImage(V.dev, &ci, NULL, &im->img), "image")) { im->img = VK_NULL_HANDLE; return 0; }
    vkGetImageMemoryRequirements(V.dev, im->img, &q);
    if (!mem_get(&q, &im->mem) || !good(vkBindImageMemory(V.dev, im->img, im->mem.b->mem, im->mem.at), "image memory")) { image_kill(im); return 0; }
    im->w = w; im->h = h; im->levels = levels;
    if (use & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
        vi.image = im->img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt;
        vi.subresourceRange.aspectMask = aspect; vi.subresourceRange.levelCount = levels; vi.subresourceRange.layerCount = 1;
        if (!good(vkCreateImageView(V.dev, &vi, NULL, &im->view), "image view")) { im->view = VK_NULL_HANDLE; image_kill(im); return 0; }
    }
    return 1;
}

/* ---- barriers ---------------------------------------------------------------------- */
/* what an image in this layout is used for, here */
static void use_of(VkImageLayout l, VkPipelineStageFlags *st, VkAccessFlags *ac) {
    switch (l) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: *st = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; *ac = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: *st = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        *ac = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: *st = VK_PIPELINE_STAGE_TRANSFER_BIT; *ac = VK_ACCESS_TRANSFER_READ_BIT; break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: *st = VK_PIPELINE_STAGE_TRANSFER_BIT; *ac = VK_ACCESS_TRANSFER_WRITE_BIT; break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: *st = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; *ac = VK_ACCESS_SHADER_READ_BIT; break;
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: *st = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT; *ac = 0; break;
    default: *st = VK_PIPELINE_STAGE_TRANSFER_BIT; *ac = 0; break;      /* undefined; for the window's image: where its semaphore is waited for */
    }
}
static void turn(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, uint32_t level, uint32_t levels, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    VkPipelineStageFlags s0, s1;
    use_of(from, &s0, &b.srcAccessMask); use_of(to, &s1, &b.dstAccessMask);
    b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = img;
    b.subresourceRange.aspectMask = aspect; b.subresourceRange.baseMipLevel = level; b.subresourceRange.levelCount = levels; b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cb, s0, s1, 0, 0, NULL, 0, NULL, 1, &b);
}
#define COLOR VK_IMAGE_ASPECT_COLOR_BIT
#define L_ATT VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
#define L_SRC VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
#define L_DST VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
#define L_TEX VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
#define L_NEW VK_IMAGE_LAYOUT_UNDEFINED

/* ---- frames ------------------------------------------------------------------------ */
static int buffer_make(VkDeviceSize size, VkBufferUsageFlags use, VkMemoryPropertyFlags best, VkMemoryPropertyFlags least, VkBuffer *buf, VkDeviceMemory *mem, uint8_t **ptr, int *coherent) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkMemoryRequirements q;
    int t;
    bi.size = size; bi.usage = use;
    if (!good(vkCreateBuffer(V.dev, &bi, NULL, buf), "buffer")) return 0;
    vkGetBufferMemoryRequirements(V.dev, *buf, &q);
    if ((t = mem_type(q.memoryTypeBits, best)) < 0) t = mem_type(q.memoryTypeBits, least);
    ai.allocationSize = q.size; ai.memoryTypeIndex = (uint32_t)t;
    if (t < 0 || !good(vkAllocateMemory(V.dev, &ai, NULL, mem), "buffer memory")) { vkDestroyBuffer(V.dev, *buf, NULL); return 0; }
    if (coherent) *coherent = (V.memp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    return good(vkBindBufferMemory(V.dev, *buf, *mem, 0), "buffer memory") && good(vkMapMemory(V.dev, *mem, 0, VK_WHOLE_SIZE, 0, (void **)ptr), "buffer memory");
}

/* room in this frame's memory that the GPU reads from; valid until the frame is done */
static uint8_t *room(VkDeviceSize n, VkBuffer *buf, VkDeviceSize *at) {
    Frame *f = V.f;
    Chunk *c = f->nchunk ? &f->chunk[f->nchunk - 1] : NULL;
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkDeviceSize a = c ? (c->used + 31) & ~(VkDeviceSize)31 : 0;
    if (!c || a + n > c->size) {
        /* a used one that came back: the first of those kept that is large enough */
        int i;
        for (i = f->nchunk; i < f->achunk && f->chunk[i].size < n; i++) ;
        if (i >= f->achunk) {
            VkDeviceSize size = 4u << 20;
            while (size < n) size *= 2;
            f->chunk = (Chunk *)realloc(f->chunk, (size_t)(f->achunk + 1) * sizeof *f->chunk);
            i = f->achunk;
            memset(&f->chunk[i], 0, sizeof *c);
            if (!buffer_make(size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, hv, hv, &f->chunk[i].buf, &f->chunk[i].mem, &f->chunk[i].ptr, NULL))
                rt_fatal(NULL, "Vulkan: there is no memory left for the picture.");
            f->chunk[i].size = size;
            f->achunk++;
        }
        if (i != f->nchunk) { Chunk t = f->chunk[i]; f->chunk[i] = f->chunk[f->nchunk]; f->chunk[f->nchunk] = t; }
        c = &f->chunk[f->nchunk++];
        c->used = a = 0;
    }
    c->used = a + n;
    *buf = c->buf; *at = a;
    return c->ptr + a;
}

static Junk *junk(void) {
    Frame *f = V.f;
    if (f->njunk == f->ajunk) { f->ajunk = f->ajunk ? f->ajunk * 2 : 64; f->junk = (Junk *)realloc(f->junk, (size_t)f->ajunk * sizeof *f->junk); }
    memset(&f->junk[f->njunk], 0, sizeof *f->junk);
    return &f->junk[f->njunk++];
}

static void frame_reuse(Frame *f) {
    int i, k;
    for (i = 0; i < f->njunk; i++) {
        Junk *j = &f->junk[i];
        for (k = 0; k < 8; k++) if (j->fb[k]) vkDestroyFramebuffer(V.dev, j->fb[k], NULL);
        for (k = 0; k < j->nsets; k++) vkFreeDescriptorSets(V.dev, j->sets[k].pool, 1, &j->sets[k].set);
        free(j->sets);
        image_kill(&j->im);
    }
    f->njunk = 0; f->nchunk = 0;
}

static void frame_begin(void) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    Frame *f = V.f = &V.fr[V.nf];
    if (f->sent) {
        good(vkWaitForFences(V.dev, 1, &f->fence, VK_TRUE, UINT64_MAX), "waiting for the picture");
        vkResetFences(V.dev, 1, &f->fence);
        f->sent = 0;
    }
    frame_reuse(f);
    good(vkResetCommandPool(V.dev, f->pool, 0), "commands");
    good(vkBeginCommandBuffer(f->up, &bi), "commands");
    good(vkBeginCommandBuffer(f->cb, &bi), "commands");
    V.serial++;
    V.cur_pipe = VK_NULL_HANDLE; V.cur_set = VK_NULL_HANDLE; V.cur_buf = VK_NULL_HANDLE; V.push_ok = 0;
}

static void frame_send(VkSemaphore wait, VkSemaphore signal) {
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkCommandBuffer cb[2];
    good(vkEndCommandBuffer(V.f->up), "commands"); good(vkEndCommandBuffer(V.f->cb), "commands");
    cb[0] = V.f->up; cb[1] = V.f->cb;
    si.commandBufferCount = 2; si.pCommandBuffers = cb;
    if (wait) { si.waitSemaphoreCount = 1; si.pWaitSemaphores = &wait; si.pWaitDstStageMask = &st; }
    if (signal) { si.signalSemaphoreCount = 1; si.pSignalSemaphores = &signal; }
    good(vkQueueSubmit(V.queue, 1, &si, V.f->fence), "drawing");
    V.f->sent = 1;
}

/* ---- passes ------------------------------------------------------------------------ */
static Target *target(void) { return V.is_small ? &V.small : &V.main; }

static void set_scissor(void) {
    const Target *t = target();
    VkRect2D r;
    int x0 = SDL_clamp(V.sx0, 0, (int)t->w), y0 = SDL_clamp(V.sy0, 0, (int)t->h), x1 = SDL_clamp(V.sx1, x0, (int)t->w), y1 = SDL_clamp(V.sy1, y0, (int)t->h);
    r.offset.x = x0; r.offset.y = y0; r.extent.width = (uint32_t)(x1 - x0); r.extent.height = (uint32_t)(y1 - y0);
    vkCmdSetScissor(V.f->cb, 0, 1, &r);
}

static void pass_begin(void) {
    const Target *t = target();
    VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    VkClearValue cv[2];
    VkViewport vp;
    if (V.in_pass) return;
    memset(cv, 0, sizeof cv);
    memcpy(cv[0].color.float32, V.pend_color, sizeof V.pend_color);
    cv[1].depthStencil.depth = 1.0f;
    bi.renderPass = V.pass[t->main][V.pend & 3]; bi.framebuffer = t->fb;
    bi.renderArea.extent.width = t->w; bi.renderArea.extent.height = t->h;
    bi.clearValueCount = 2; bi.pClearValues = cv;
    vkCmdBeginRenderPass(V.f->cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    V.in_pass = 1; V.pend = 0;
    vp.x = vp.y = 0; vp.width = (float)t->w; vp.height = (float)t->h; vp.minDepth = 0; vp.maxDepth = 1;
    vkCmdSetViewport(V.f->cb, 0, 1, &vp);
    set_scissor();
}
/* out of the pass, with every clear done */
static void pass_end(void) {
    if (V.pend) pass_begin();
    if (V.in_pass) vkCmdEndRenderPass(V.f->cb);
    V.in_pass = 0;
}

static int passes_make(void) {
    int ms, c;
    for (ms = 0; ms < 2; ms++)
        for (c = 0; c < 4; c++) {
            VkAttachmentDescription a[2];
            VkAttachmentReference rc = {0, L_ATT}, rd = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            VkSubpassDescription sp;
            VkSubpassDependency d;
            VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            memset(a, 0, sizeof a); memset(&sp, 0, sizeof sp); memset(&d, 0, sizeof d);
            a[0].format = ms ? V.fmt : COLOR_FMT; a[1].format = V.depth_fmt;
            a[0].samples = a[1].samples = ms ? V.samples : VK_SAMPLE_COUNT_1_BIT;
            a[0].loadOp = c & 1 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            a[1].loadOp = c & 2 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            a[0].storeOp = a[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            a[0].stencilLoadOp = a[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            a[0].stencilStoreOp = a[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            a[0].initialLayout = a[0].finalLayout = L_ATT;
            a[1].initialLayout = a[1].finalLayout = rd.layout;
            sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &rc; sp.pDepthStencilAttachment = &rd;
            d.srcSubpass = VK_SUBPASS_EXTERNAL;            /* after the drawing of the pass before it */
            d.srcStageMask = d.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            d.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            d.dstAccessMask = d.srcAccessMask | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            ci.attachmentCount = 2; ci.pAttachments = a; ci.subpassCount = 1; ci.pSubpasses = &sp; ci.dependencyCount = 1; ci.pDependencies = &d;
            if (!good(vkCreateRenderPass(V.dev, &ci, NULL, &V.pass[ms][c]), "render pass")) return 0;
        }
    return 1;
}

static VkImageAspectFlags depth_aspect(void) {
    return VK_IMAGE_ASPECT_DEPTH_BIT | (V.depth_fmt == VK_FORMAT_D24_UNORM_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

static int target_make(Target *t, uint32_t w, uint32_t h, int main) {
    const VkSampleCountFlagBits s = main ? V.samples : VK_SAMPLE_COUNT_1_BIT;
    VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    VkImageView v[2];
    memset(t, 0, sizeof *t);
    if (!image_make(&t->color, w, h, 1, main ? V.fmt : COLOR_FMT, s, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | (main ? 0 : VK_IMAGE_USAGE_SAMPLED_BIT), COLOR)) return 0;
    if (!image_make(&t->depth, w, h, 1, V.depth_fmt, s, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (main && V.can_shade ? VK_IMAGE_USAGE_SAMPLED_BIT : 0), VK_IMAGE_ASPECT_DEPTH_BIT)) { image_kill(&t->color); return 0; }
    v[0] = t->color.view; v[1] = t->depth.view;
    fi.renderPass = V.pass[main][0]; fi.attachmentCount = 2; fi.pAttachments = v; fi.width = w; fi.height = h; fi.layers = 1;
    if (!good(vkCreateFramebuffer(V.dev, &fi, NULL, &t->fb), "framebuffer")) { image_kill(&t->color); image_kill(&t->depth); return 0; }
    t->w = w; t->h = h; t->main = main; t->ms = s != VK_SAMPLE_COUNT_1_BIT;
    return 1;
}
static void target_first(Target *t) {            /* its images ready for drawing; the next pass clears them */
    turn(V.f->cb, t->color.img, COLOR, 0, 1, L_NEW, L_ATT);
    turn(V.f->cb, t->depth.img, depth_aspect(), 0, 1, L_NEW, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    V.pend = 3; V.pend_color[0] = V.pend_color[1] = V.pend_color[2] = 0; V.pend_color[3] = 1;
}

/* ---- textures ---------------------------------------------------------------------- */
static VkSampler sampler(int linear, int address, int mip, int aniso) {      /* mip: 0 none, 1 nearest, 2 between two */
    VkSampler *s = &V.sampler[((linear * 3 + address) * 3 + mip) * 2 + aniso];
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    if (*s) return *s;
    ci.magFilter = ci.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = ci.addressModeV = ci.addressModeW = address == GFX_ADDR_WRAP ? VK_SAMPLER_ADDRESS_MODE_REPEAT
        : address == GFX_ADDR_MIRROR ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.maxLod = mip ? VK_LOD_CLAMP_NONE : 0.0f;
    ci.anisotropyEnable = aniso ? VK_TRUE : VK_FALSE; ci.maxAnisotropy = aniso ? V.aniso : 1.0f;
    good(vkCreateSampler(V.dev, &ci, NULL, s), "sampler");
    return *s;
}

static VkDescriptorSet tex_set(Tex *t, const GfxState *st) {
    /* mipmaps the driver made: trilinear whenever the game filters linearly; point stays point (as gfx_gl.c) */
    int linear = st->linear != 0, address = st->address > 2 ? 0 : st->address;
    int m = t->automip ? (linear ? 3 : 0) : t->im.levels > 1 ? st->mip : 0, mip = !m ? 0 : m == 3 ? 2 : 1;
    int an = t->automip && linear && V.aniso > 1.0f, i;
    uint32_t key = (uint32_t)(linear | address << 1 | mip << 3 | an << 5);
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorImageInfo ii;
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    TexSet *s;
    for (i = 0; i < t->nsets; i++) if (t->sets[i].key == key) return t->sets[i].set;
    if (t->nsets == t->asets) { t->asets = t->asets ? t->asets * 2 : 2; t->sets = (TexSet *)realloc(t->sets, (size_t)t->asets * sizeof *t->sets); }
    s = &t->sets[t->nsets++];
    s->key = key;
    ai.descriptorSetCount = 1; ai.pSetLayouts = &V.dsl;
    for (i = V.ndpool - 1; i >= -1; i--) {
        if (i < 0) {                     /* all full: another one */
            VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            if (V.ndpool == 256) rt_fatal(NULL, "gfx: out of texture settings");
            pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; pi.maxSets = 1024; pi.poolSizeCount = 1; pi.pPoolSizes = &ps;
            good(vkCreateDescriptorPool(V.dev, &pi, NULL, &V.dpool[V.ndpool]), "descriptors");
            i = V.ndpool++;
        }
        ai.descriptorPool = V.dpool[i];
        if (vkAllocateDescriptorSets(V.dev, &ai, &s->set) == VK_SUCCESS) { s->pool = V.dpool[i]; break; }
    }
    ii.sampler = sampler(linear, address, mip, an); ii.imageView = t->im.view; ii.imageLayout = L_TEX;
    w.dstSet = s->set; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    return s->set;
}

static void tex_drop(Tex *t) {
    Junk *j;
    if (!t->made && !t->nsets) return;
    j = junk();
    j->im = t->im; j->sets = t->sets; j->nsets = t->nsets;
    memset(&t->im, 0, sizeof t->im);
    t->sets = NULL; t->nsets = t->asets = 0; t->made = 0;
}

static void tex_make(Tex *t, uint32_t w, uint32_t h, uint32_t levels) {
    uint32_t most = 1;
    while ((w | h) >> most) most++;
    if (levels > most) levels = most;
    if (!image_make(&t->im, w, h, levels ? levels : 1, COLOR_FMT, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, COLOR))
        rt_fatal(NULL, "Vulkan: there is no memory left for the game's textures.");
    t->made = 1; t->used = 0;
    turn(V.f->up, t->im.img, COLOR, 0, t->im.levels, L_NEW, L_TEX);
}

/* a part of a level: before the frame's drawing when nothing of it used the texture yet, else in its place */
static void tex_put(Tex *t, uint32_t level, uint32_t y, uint32_t w, uint32_t h, const uint32_t *px) {
    VkBufferImageCopy r;
    VkBuffer buf;
    VkCommandBuffer cb = V.f->up;
    memset(&r, 0, sizeof r);
    memcpy(room((VkDeviceSize)w * h * 4, &buf, &r.bufferOffset), px, (size_t)w * h * 4);
    if (t->used == V.serial) { pass_end(); cb = V.f->cb; }
    r.imageSubresource.aspectMask = COLOR; r.imageSubresource.mipLevel = level; r.imageSubresource.layerCount = 1;
    r.imageOffset.y = (int32_t)y; r.imageExtent.width = w; r.imageExtent.height = h; r.imageExtent.depth = 1;
    turn(cb, t->im.img, COLOR, level, 1, L_TEX, L_DST);
    vkCmdCopyBufferToImage(cb, buf, t->im.img, L_DST, 1, &r);
    turn(cb, t->im.img, COLOR, level, 1, L_DST, L_TEX);
}

void vk_tex_new(int id, uint32_t w, uint32_t h, uint32_t levels, uint32_t game_w, uint32_t game_h) {
    Tex *t = &V.tex[id];
    tex_drop(t);
    t->gw = game_w; t->gh = game_h;
    t->live = 1; t->automip = (levels & GFX_TEX_AUTOMIP) != 0;
    tex_make(t, w, h, levels & 0xFF);
}
void vk_tex_upload(int id, uint32_t level, uint32_t w, uint32_t h, const uint32_t *argb) {
    Tex *t = &V.tex[id];
    if (!t->live || !w || !h) return;
    if (!level && (t->im.w != w || t->im.h != h)) { uint32_t n = t->im.levels; tex_drop(t); tex_make(t, w, h, n); }     /* another size, as OpenGL takes it */
    if (level >= t->im.levels || SDL_max(t->im.w >> level, 1) != w || SDL_max(t->im.h >> level, 1) != h) return;
    tex_put(t, level, 0, w, h, argb);
}
void vk_tex_free(int id) { tex_drop(&V.tex[id]); V.tex[id].live = 0; }

/* ---- drawing ------------------------------------------------------------------------ */
static VkPipeline pipe_get(const GfxState *s, int prim, int textured, int lamp, int fog, int beam) {     /* lamp: 0 alpha as it comes, 1 nothing glows here, 2 a light; fog, beam: as game.frag */
    const int ms = target()->main, light = gfx_light_pass(s) && prim == GFX_TRIS, slope = light && s->depth_write != LIGHT_PLACED, write = s->depth_test && s->depth_write && !gfx_light_pass(s);
    const int texop = textured ? (s->texop > 4 ? 4 : s->texop) : 0, func = s->depth_test ? s->depth_func & 7 : 7, afunc = s->alpha_test ? (s->alpha_func > 7 ? 7 : s->alpha_func) : 7;
    const uint32_t key = (uint32_t)(ms | prim << 1 | (s->blend ? 1 + (s->blend_fn & 3) : 0) << 3 | (s->depth_test != 0) << 6 | func << 7 | write << 10 | slope << 11 |
                                    textured << 12 | texop << 13 | (s->specular == 1) << 16 | (s->alpha_test == 1) << 17 | afunc << 18 | fog << 21 | lamp << 23 | beam << 25 | light << 27);
    static const VkBlendFactor SRC[4] = {VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_DST_COLOR};
    static const VkBlendFactor DST[4] = {VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_ZERO};
    const int32_t spec[8] = {textured, texop, s->specular == 1, s->alpha_test == 1, afunc, fog, beam, light};
    VkSpecializationMapEntry me[8];
    VkSpecializationInfo sp = {8, me, sizeof spec, spec};
    VkPipelineShaderStageCreateInfo st[2];
    VkVertexInputBindingDescription vb = {0, sizeof(GfxVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription va[4] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GfxVertex, x)}, {1, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(GfxVertex, color)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(GfxVertex, spec)}, {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GfxVertex, u)}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo mi = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ba;
    VkPipelineColorBlendStateCreateInfo bs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo di = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    int lo = 0, hi = V.npipes, i;
    while (lo < hi) { int m = (lo + hi) / 2; if (V.pipes[m].key < key) lo = m + 1; else hi = m; }
    if (lo < V.npipes && V.pipes[lo].key == key) return V.pipes[lo].p;
    if (V.npipes == V.apipes) { V.apipes = V.apipes ? V.apipes * 2 : 64; V.pipes = (Pipe *)realloc(V.pipes, (size_t)V.apipes * sizeof *V.pipes); }
    memmove(V.pipes + lo + 1, V.pipes + lo, (size_t)(V.npipes - lo) * sizeof *V.pipes);
    V.npipes++; V.pipes[lo].key = key; V.pipes[lo].p = VK_NULL_HANDLE;

    for (i = 0; i < 8; i++) { me[i].constantID = (uint32_t)i; me[i].offset = (uint32_t)i * 4; me[i].size = 4; }
    memset(st, 0, sizeof st); memset(&ba, 0, sizeof ba);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = V.vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = V.fs; st[1].pName = "main"; st[1].pSpecializationInfo = &sp;
    vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &vb; vi.vertexAttributeDescriptionCount = 4; vi.pVertexAttributeDescriptions = va;
    ia.topology = prim == GFX_TRIS ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : prim == GFX_LINES ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    vp.viewportCount = vp.scissorCount = 1;
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    /* gfx.h's depth offset: the slope part here; the fixed part, which a floating-point depth buffer would take as
     * something else, in the vertex shader */
    rs.depthBiasEnable = slope ? VK_TRUE : VK_FALSE; rs.depthBiasSlopeFactor = slope ? -(float)GFX_LIGHT_DEPTH_SLOPE : 0.0f;
    mi.rasterizationSamples = ms ? V.samples : VK_SAMPLE_COUNT_1_BIT;
    ds.depthTestEnable = s->depth_test ? VK_TRUE : VK_FALSE; ds.depthWriteEnable = write ? VK_TRUE : VK_FALSE; ds.depthCompareOp = (VkCompareOp)func;    /* the same order as GFX_CMP_* */
    ba.blendEnable = s->blend ? VK_TRUE : VK_FALSE;
    ba.srcColorBlendFactor = ba.srcAlphaBlendFactor = SRC[s->blend_fn & 3]; ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = DST[s->blend_fn & 3];
    if (beam == 1) { ba.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR; ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE; }       /* so much more of what is there */
    if (lamp) {                          /* alpha holds the glow */
        const int f = s->blend ? s->blend_fn & 3 : -1;
        if (f < 0) { ba.blendEnable = VK_TRUE; ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE; ba.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO; }
        ba.srcAlphaBlendFactor = lamp == 2 ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
        ba.dstAlphaBlendFactor = f < 0 ? VK_BLEND_FACTOR_ZERO : f == GFX_BLEND_ALPHA ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
    }
    ba.colorWriteMask = 15;
    bs.attachmentCount = 1; bs.pAttachments = &ba;
    di.dynamicStateCount = 2; di.pDynamicStates = dy;
    ci.stageCount = 2; ci.pStages = st; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia; ci.pViewportState = &vp; ci.pRasterizationState = &rs;
    ci.pMultisampleState = &mi; ci.pDepthStencilState = &ds; ci.pColorBlendState = &bs; ci.pDynamicState = &di; ci.layout = V.pl; ci.renderPass = V.pass[ms][0];
    good(vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &V.pipes[lo].p), "pipeline");
    return V.pipes[lo].p;
}

/* smoke, dust and drops: flat to the viewer and see-through. With contact shading on they leave the depth alone, or
 * it would shade the air around them. */
static int is_smoke(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    uint32_t i;
    if (prim != GFX_TRIS || !s->depth_test || !s->depth_write || !s->blend || s->blend_fn != GFX_BLEND_ALPHA || n < 3) return 0;
    for (i = 0; i + 2 < n; i += 3) if (v[i].rhw != v[i + 1].rhw || v[i].rhw != v[i + 2].rhw) return 0;
    return 1;
}

/* Tyre marks and other faint things on a surface: the light has to find the surface under them. */
static int is_faint(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    uint32_t i;
    if (prim != GFX_TRIS || !s->depth_test || !s->depth_write || !s->blend || s->blend_fn != GFX_BLEND_ALPHA) return 0;
    for (i = 0; i < n; i++) if (v[i].color >> 24 > 0xB0) return 0;
    return 1;
}

static void draw_with(const GfxState *s, int prim, const GfxVertex *v, uint32_t n, Tex *t, int lamp, int beam) {
    const Target *tg = target();
    VkPipeline p;
    VkDescriptorSet set;
    VkBuffer buf;
    VkDeviceSize at, zero = 0;
    Push u;
    if (!n) return;
    memcpy(room((VkDeviceSize)n * sizeof *v, &buf, &at), v, n * sizeof *v);
    pass_begin();
    p = pipe_get(s, prim, t != NULL, lamp, s->fog != 1 ? 0 : beam == 1 ? 0 : V.fog > 0 && !beam ? 2 : 1, beam);
    if (p != V.cur_pipe) { vkCmdBindPipeline(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); V.cur_pipe = p; }
    if (t) t->used = V.serial; else t = &V.white;
    set = tex_set(t, s);
    if (set != V.cur_set) { vkCmdBindDescriptorSets(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.pl, 0, 1, &set, 0, NULL); V.cur_set = set; }
    if (buf != V.cur_buf) { vkCmdBindVertexBuffers(V.f->cb, 0, 1, &buf, &zero); V.cur_buf = buf; }
    u.sx = 2.0f / (float)tg->w; u.sy = 2.0f / (float)tg->h;
    u.zoff = gfx_light_pass(s) && prim == GFX_TRIS ? (float)(s->depth_write == LIGHT_PLACED ? LIGHT_PLACED_OFFSET : GFX_LIGHT_DEPTH_OFFSET) / 16777216.0f : 0.0f;
    u.aref = (float)s->alpha_ref;
    u.fog[0] = ((s->fog_color >> 16) & 255) / 255.0f; u.fog[1] = ((s->fog_color >> 8) & 255) / 255.0f; u.fog[2] = (s->fog_color & 255) / 255.0f; u.fog[3] = beam == 2 ? 0.38f : V.fog;
    if (beam == 1) {                     /* the darker the night, the more a lamp is over it; and white light is white on a road that the night tints */
        int i;
        const float g = SDL_max(V.light[0] * 0.3f + V.light[1] * 0.59f + V.light[2] * 0.11f, 0.02f), l = GAIN * SDL_powf(g, -0.8f);
        for (i = 0; i < 3; i++) u.fog[i] = SDL_min(l / (g * 0.28f + SDL_max(V.light[i], 0.02f) * 0.72f), 60.0f);       /* most of the way: the ground is not tinted alike everywhere */
    }
    if (!V.push_ok || memcmp(&u, &V.cur_push, sizeof u)) {
        vkCmdPushConstants(V.f->cb, V.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof u, &u);
        V.cur_push = u; V.push_ok = 1;
    }
    vkCmdDraw(V.f->cb, n, 1, (uint32_t)(at / sizeof *v), 0);       /* room() gives multiples of a corner's 32 bytes */
}

static void main_to_picture(void);

/* ---- effects ------------------------------------------------------------------------ */
typedef struct PostPush { float tx, ty, amount, look, area[4], sun[4], right[4], up[4], front[4]; } PostPush;

static int post_pipe(VkPipeline *p, VkShaderModule fs, int a, int b, int c, VkRenderPass pass, VkSampleCountFlagBits samples, int add, int depth) {
    const int32_t spec[3] = {a, b, c};
    const VkSpecializationMapEntry me[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    const VkSpecializationInfo sp = {3, me, sizeof spec, spec};
    VkPipelineShaderStageCreateInfo st[2];
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkPipelineMultisampleStateCreateInfo mi = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ba;
    VkPipelineColorBlendStateCreateInfo bs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo di = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    memset(st, 0, sizeof st); memset(&ba, 0, sizeof ba);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = V.post_vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main"; st[1].pSpecializationInfo = &sp;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; vp.viewportCount = vp.scissorCount = 1;
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f; mi.rasterizationSamples = samples;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    ba.blendEnable = add ? VK_TRUE : VK_FALSE; ba.srcColorBlendFactor = ba.dstColorBlendFactor = ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; ba.colorWriteMask = 15;
    if (add == 2) { ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; ba.colorWriteMask = 7; }     /* over it */
    bs.attachmentCount = 1; bs.pAttachments = &ba; di.dynamicStateCount = 2; di.pDynamicStates = dy;
    ci.stageCount = 2; ci.pStages = st; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia; ci.pViewportState = &vp; ci.pRasterizationState = &rs;
    ci.pMultisampleState = &mi; ci.pDepthStencilState = depth ? &ds : NULL; ci.pColorBlendState = &bs; ci.pDynamicState = &di; ci.layout = V.post_pl; ci.renderPass = pass;
    return good(vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, p), "effects");
}

static int post_set(VkDescriptorPool pool, VkDescriptorSet *set, VkImageView view, int depth) {
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorImageInfo ii = {sampler(!depth, GFX_ADDR_CLAMP, 0, 0), view, depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : L_TEX};
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    ai.descriptorPool = pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &V.dsl;
    if (!good(vkAllocateDescriptorSets(V.dev, &ai, set), "effects")) return 0;
    w.dstSet = *set; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    return 1;
}

static int glow_make(Glow *g, VkDescriptorPool pool, uint32_t w, uint32_t h) {
    VkFramebufferCreateInfo fi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    if (!image_make(&g->im, w, h, 1, VK_FORMAT_R16G16B16A16_SFLOAT, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, COLOR)) return 0;
    g->w = w; g->h = h;
    fi.renderPass = V.glow_pass[0]; fi.attachmentCount = 1; fi.pAttachments = &g->im.view; fi.width = w; fi.height = h; fi.layers = 1;
    if (!good(vkCreateFramebuffer(V.dev, &fi, NULL, &g->fb), "effects") || !post_set(pool, &g->set, g->im.view, 0)) return 0;
    turn(V.f->cb, g->im.img, COLOR, 0, 1, L_NEW, L_TEX);
    return 1;
}

/* all that the effects need, when the renderer starts */
static int has_ext(VkPhysicalDevice pd, const char *name);
static int post_make(void) {
    const VkFormat fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkDescriptorSetLayout dsl[3];
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PostPush)};
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, GLOWS + 6};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorPool pool;
    uint32_t w = V.W, h = V.H;
    int i;
    dsl[0] = dsl[1] = dsl[2] = V.dsl;
    pi.setLayoutCount = 3; pi.pSetLayouts = dsl; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &pr;
    if (!good(vkCreatePipelineLayout(V.dev, &pi, NULL, &V.post_pl), "effects")) return 0;
    mi.codeSize = sizeof spv_post_vert; mi.pCode = spv_post_vert; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.post_vs), "effects")) return 0;
    mi.codeSize = sizeof spv_glow_frag; mi.pCode = spv_glow_frag; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.glow_fs), "effects")) return 0;
    mi.codeSize = sizeof spv_look_frag; mi.pCode = spv_look_frag; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.look_fs), "effects")) return 0;
    if (V.main.ms) { mi.codeSize = sizeof spv_shade_ms_frag; mi.pCode = spv_shade_ms_frag; } else { mi.codeSize = sizeof spv_shade_frag; mi.pCode = spv_shade_frag; }
    if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.shade_fs), "effects")) return 0;
    if (V.main.ms) { mi.codeSize = sizeof spv_wet_ms_frag; mi.pCode = spv_wet_ms_frag; } else { mi.codeSize = sizeof spv_wet_frag; mi.pCode = spv_wet_frag; }
    if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.wet_fs), "effects")) return 0;
    if (V.main.ms) { mi.codeSize = sizeof spv_rays_ms_frag; mi.pCode = spv_rays_ms_frag; } else { mi.codeSize = sizeof spv_rays_frag; mi.pCode = spv_rays_frag; }
    if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.rays_fs), "effects")) return 0;
    mi.codeSize = sizeof spv_smear_frag; mi.pCode = spv_smear_frag; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.smear_fs), "effects")) return 0;
    mi.codeSize = sizeof spv_smooth_frag; mi.pCode = spv_smooth_frag; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.smooth_fs), "effects")) return 0;
    for (i = 0; i < 2; i++) {
        VkAttachmentDescription a;
        VkAttachmentReference rc = {0, L_ATT};
        VkSubpassDescription sp;
        VkSubpassDependency d[2];
        VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        memset(&a, 0, sizeof a); memset(&sp, 0, sizeof sp); memset(d, 0, sizeof d);
        a.format = fmt; a.samples = VK_SAMPLE_COUNT_1_BIT; a.loadOp = i ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = i ? L_TEX : L_NEW; a.finalLayout = L_TEX;
        sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &rc;
        d[0].srcSubpass = VK_SUBPASS_EXTERNAL;        /* after the step before it, and after the last frame's use */
        d[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; d[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        d[0].dstStageMask = d[0].srcStageMask; d[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        d[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        d[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; d[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        d[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; d[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        ci.attachmentCount = 1; ci.pAttachments = &a; ci.subpassCount = 1; ci.pSubpasses = &sp; ci.dependencyCount = 2; ci.pDependencies = d;
        if (!good(vkCreateRenderPass(V.dev, &ci, NULL, &V.glow_pass[i]), "effects")) return 0;
    }
    {
        const VkShaderModule fs[9] = {V.glow_fs, V.glow_fs, V.glow_fs, V.shade_fs, V.smooth_fs, V.wet_fs, V.smear_fs, V.rays_fs, V.rays_fs};
        for (i = 0; i < 9; i++) { const int add = i == 2 || i == 8; if (!post_pipe(&V.glow_pipe[i], fs[i], i < 3 ? i : 0, 0, 0, V.glow_pass[add], VK_SAMPLE_COUNT_1_BIT, add, 0)) return 0; }
        if (V.sharp) {
            const VkDescriptorPoolSize ms = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256};
            VkDescriptorPoolCreateInfo md = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            md.maxSets = 256; md.poolSizeCount = 1; md.pPoolSizes = &ms;
            mi.codeSize = sizeof spv_menu_frag; mi.pCode = spv_menu_frag; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.menu_fs), "effects")) return 0;
            if (!good(vkCreateDescriptorPool(V.dev, &md, NULL, &V.menu_pool), "effects") || !post_pipe(&V.menu_pipe, V.menu_fs, 0, 0, 0, V.pass[1][0], V.samples, 0, 1)) return 0;
        }
        if (!post_pipe(&V.wet_pipe, V.smear_fs, 1, 0, 0, V.pass[1][0], V.samples, 2, 1)) return 0;
    }
    dpi.maxSets = GLOWS + 6; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
    if (!good(vkCreateDescriptorPool(V.dev, &dpi, NULL, &pool), "effects") || !post_set(pool, &V.picture_set, V.picture.view, 0)) return 0;
    if (V.can_shade && !post_set(pool, &V.depth_set, V.main.depth.view, 1)) return 0;
    for (i = 0; i < 2; i++) if (!glow_make(&V.sh[i], pool, (V.W + 1) / 2, (V.H + 1) / 2) || !glow_make(&V.wt[i], pool, (V.W + 1) / 2, (V.H + 1) / 2)) return 0;
    do { w = (w + 1) / 2; h = (h + 1) / 2; } while (h > 800);          /* as wide on the screen at every resolution, and never much work */
    for (i = 0; i < GLOWS; i++, w = SDL_max((w + 1) / 2, 1u), h = SDL_max((h + 1) / 2, 1u)) if (!glow_make(&V.g[i], pool, w, h)) return 0;
    return 1;
}

/* one step of an effect: from (and with, when given) drawn through pipeline step into to */
static void glow_step(int step, const Glow *to, VkDescriptorSet from, VkDescriptorSet with, float tx, float ty, float amount, PostPush *u) {
    VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    VkViewport vp = {0, 0, (float)to->w, (float)to->h, 0, 1};
    VkRect2D sc = {{0, 0}, {to->w, to->h}};
    VkDescriptorSet set[2];
    set[0] = from; set[1] = with;
    u->tx = tx; u->ty = ty; u->amount = amount;
    bi.renderPass = V.glow_pass[step == 2 || step == 8]; bi.framebuffer = to->fb; bi.renderArea = sc;
    vkCmdBeginRenderPass(V.f->cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.glow_pipe[step]);
    vkCmdSetViewport(V.f->cb, 0, 1, &vp); vkCmdSetScissor(V.f->cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.post_pl, 0, with ? 2 : 1, set, 0, NULL);
    vkCmdPushConstants(V.f->cb, V.post_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *u, u);
    vkCmdDraw(V.f->cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(V.f->cb);
}

static void measured(void);

/* drawn over the scene in V.scene; the game's own pipelines and sets have to be given again afterwards */
static void over(VkPipeline p, const VkDescriptorSet *set, uint32_t n, const PostPush *u) {
    const int *a = V.scene;
    const VkRect2D sc = {{a[0], a[1]}, {(uint32_t)(a[2] - a[0]), (uint32_t)(a[3] - a[1])}};
    pass_begin();
    vkCmdBindPipeline(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdSetScissor(V.f->cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.post_pl, 0, n, set, 0, NULL);
    vkCmdPushConstants(V.f->cb, V.post_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *u, u);
    vkCmdDraw(V.f->cb, 3, 1, 0, 0);
    V.cur_pipe = VK_NULL_HANDLE; V.cur_set = VK_NULL_HANDLE; V.cur_buf = VK_NULL_HANDLE; V.push_ok = 0;
}

/* Spray hangs over the wet ground, and must not be taken for it: kept here until that is done. */
typedef struct Later { GfxState s; uint32_t at, n; int lamp; } Later;
static Later *g_later;
static GfxVertex *g_later_v;
static uint32_t g_later_n, g_later_room, g_later_vn, g_later_vroom;
static void smoke_keep(const GfxState *s, const GfxVertex *v, uint32_t n, int lamp) {
    Later *l;
    if (g_later_n == g_later_room) { g_later_room = g_later_room * 2 + 64; g_later = (Later *)realloc(g_later, g_later_room * sizeof *g_later); }
    if (g_later_vn + n > g_later_vroom) { g_later_vroom = (g_later_vn + n) * 2 + 4096; g_later_v = (GfxVertex *)realloc(g_later_v, g_later_vroom * sizeof *g_later_v); }
    if (!g_later || !g_later_v) rt_fatal(NULL, "There is no memory left.");
    l = &g_later[g_later_n++];
    l->s = *s; l->s.depth_write = 0; l->at = g_later_vn; l->n = n; l->lamp = lamp;
    memcpy(g_later_v + g_later_vn, v, n * sizeof *v); g_later_vn += n;
}
static void smoke_draw(void) {
    const int sx0 = V.sx0, sy0 = V.sy0, sx1 = V.sx1, sy1 = V.sy1;
    uint32_t i;
    if (!g_later_n) return;
    V.sx0 = V.scene[0]; V.sy0 = V.scene[1]; V.sx1 = V.scene[2]; V.sy1 = V.scene[3];
    pass_begin(); set_scissor();
    for (i = 0; i < g_later_n; i++) {
        const Later *l = &g_later[i];
        draw_with(&l->s, GFX_TRIS, g_later_v + l->at, l->n, l->s.tex > 0 && l->s.tex < MAX_TEX && V.tex[l->s.tex].made ? &V.tex[l->s.tex] : NULL, l->lamp, 0);
    }
    g_later_n = g_later_vn = 0;
    V.sx0 = sx0; V.sy0 = sy0; V.sx1 = sx1; V.sy1 = sy1;
    set_scissor();
}

static void blit(const Image *src, VkImage dst, int x, int y, int w, int h);
/* ---- sharp menus -------------------------------------------------------------------- */
/* The game's menus are drawn into small (640x480) as ever, so nothing of them changes, and are then made large in one
 * go (menu.frag). What stands in space in them, the cars, is drawn a second time, into main at the screen's size, over
 * what small held before it; what small gets after it (lists, the pointer) is found by comparing with small_was. */
static int menu_images(void) {
    if (!V.sharp) return 0;
    if (V.nmenu >= 128) { vkDeviceWaitIdle(V.dev); vkResetDescriptorPool(V.dev, V.menu_pool, 0); V.nmenu = 0; }
    if (!image_make(&V.small_was, V.small.w, V.small.h, 1, COLOR_FMT, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, COLOR)
        || !post_set(V.menu_pool, &V.menu_set[0], V.small.color.view, 0) || !post_set(V.menu_pool, &V.menu_set[1], V.small_was.view, 0)) { V.sharp = 0; return 0; }
    V.nmenu++;
    turn(V.f->cb, V.small_was.img, COLOR, 0, 1, L_NEW, L_TEX);
    return 1;
}
/* drawing goes to main (1) or to small again (0) */
static void menu_to(int large) {
    static int was[4];
    pass_end();
    if (large) {
        const float kx = (float)V.dw / (float)V.small.w, ky = (float)V.dh / (float)V.small.h;
        was[0] = V.sx0; was[1] = V.sy0; was[2] = V.sx1; was[3] = V.sy1;
        V.sx0 = V.dx + (int)SDL_floorf((float)was[0] * kx); V.sy0 = V.dy + (int)SDL_floorf((float)was[1] * ky);
        V.sx1 = V.dx + (int)SDL_ceilf((float)was[2] * kx); V.sy1 = V.dy + (int)SDL_ceilf((float)was[3] * ky);
    } else { V.sx0 = was[0]; V.sy0 = was[1]; V.sx1 = was[2]; V.sy1 = was[3]; }
    V.is_small = !large; V.large = large;
}
/* small made large into main; keep: only what has changed since small_was */
static void menu_enlarge(int keep) {
    const int x0 = SDL_clamp(V.dx, 0, (int)V.W), y0 = SDL_clamp(V.dy, 0, (int)V.H);
    const VkRect2D sc = {{x0, y0}, {(uint32_t)(SDL_clamp(V.dx + V.dw, x0, (int)V.W) - x0), (uint32_t)(SDL_clamp(V.dy + V.dh, y0, (int)V.H) - y0)}};
    const VkViewport vp = {(float)V.dx, (float)V.dy, (float)V.dw, (float)V.dh, 0, 1}, whole = {0, 0, (float)V.W, (float)V.H, 0, 1};
    PostPush u;
    pass_end();
    turn(V.f->cb, V.small.color.img, COLOR, 0, 1, L_ATT, L_TEX);
    menu_to(1);
    memset(&u, 0, sizeof u); u.tx = (float)V.small.w; u.ty = (float)V.small.h; u.amount = (float)keep;
    if (!keep) { V.pend = 3; V.pend_color[0] = V.pend_color[1] = V.pend_color[2] = 0; V.pend_color[3] = 1; }
    else if (V.menu_depth) V.pend = 2;
    V.menu_depth = 0;
    pass_begin();
    vkCmdBindPipeline(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.menu_pipe);
    vkCmdSetViewport(V.f->cb, 0, 1, &vp); vkCmdSetScissor(V.f->cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.post_pl, 0, 2, V.menu_set, 0, NULL);
    vkCmdPushConstants(V.f->cb, V.post_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof u, &u);
    vkCmdDraw(V.f->cb, 3, 1, 0, 0);
    vkCmdSetViewport(V.f->cb, 0, 1, &whole);
    V.cur_pipe = VK_NULL_HANDLE; V.cur_set = VK_NULL_HANDLE; V.cur_buf = VK_NULL_HANDLE; V.push_ok = 0;
    menu_to(0);
    turn(V.f->cb, V.small.color.img, COLOR, 0, 1, L_TEX, L_ATT);
    V.menu_2d = 0;
}
/* something that stands in space: the game's flat pictures have no depth test. The flares of a car's lights have none
 * either, but come straight after it and are added. */
static int menu_solid(const GfxState *s, int prim, uint32_t n) {
    return prim == GFX_TRIS && n && V.small_was.w && (s->depth_test || (V.menu_open && s->blend && s->blend_fn == GFX_BLEND_ADD));
}
static void menu_begin(void) {
    if (!V.menu_fresh) menu_enlarge(0);
    else if (V.menu_2d || V.menu_depth) menu_enlarge(1);
    V.menu_fresh = V.menu_open = 1;
}
/* small is about to change in another way */
static void menu_flat(void) {
    if (V.menu_open) {
        pass_end();
        turn(V.f->cb, V.small.color.img, COLOR, 0, 1, L_ATT, L_SRC);
        turn(V.f->cb, V.small_was.img, COLOR, 0, 1, L_NEW, L_DST);
        blit(&V.small.color, V.small_was.img, 0, 0, (int)V.small.w, (int)V.small.h);
        turn(V.f->cb, V.small_was.img, COLOR, 0, 1, L_DST, L_TEX);
        turn(V.f->cb, V.small.color.img, COLOR, 0, 1, L_SRC, L_ATT);
        V.menu_open = 0;
    }
    V.menu_2d = 1;
}
static void menu_done(void) {
    if (V.menu_2d && V.small_was.w) menu_enlarge(V.menu_fresh);
    V.menu_fresh = V.menu_open = 0; V.menu_2d = 0;
}
/* corners of small's, drawn in main when that is what is drawn to */
static const GfxVertex *menu_large(const GfxVertex *v, uint32_t n) {
    static GfxVertex *b; static uint32_t room_for;
    const float kx = (float)V.dw / (float)V.small.w, ky = (float)V.dh / (float)V.small.h;
    uint32_t i;
    if (!V.large) return v;
    if (n > room_for) { room_for = n * 2; b = (GfxVertex *)realloc(b, room_for * sizeof *b); if (!b) rt_fatal(NULL, "out of memory"); }
    for (i = 0; i < n; i++) { b[i] = v[i]; b[i].x = (float)V.dx + v[i].x * kx; b[i].y = (float)V.dy + v[i].y * ky; }
    return b;
}
static void draw_to(const GfxState *s, int prim, const GfxVertex *v, uint32_t n, Tex *t) { draw_with(s, prim, menu_large(v, n), n, t, 0, 0); }

#include "gfx_rt.h"

/* where the sun is for this scene, 0 to 1 across the surface, and how strong its rays: u->sun */
static int sun_for(const int *a, PostPush *u) {
    const float w = (float)(a[2] - a[0]), h = (float)(a[3] - a[1]), x = (V.sun[0] - (float)a[0]) / w, y = (V.sun[1] - (float)a[1]) / h;
    const float out = SDL_max(SDL_max(-x, x - 1.0f), SDL_max(-y, y - 1.0f)), day = V.light[0] * 0.3f + V.light[1] * 0.59f + V.light[2] * 0.11f;
    const float k = SDL_clamp(1.0f - out / 0.25f, 0.0f, 1.0f) * SDL_clamp((day - 0.22f) / 0.15f, 0.0f, 1.0f);       /* not the moon */
    u->sun[0] = V.sun[0] / (float)V.W; u->sun[1] = V.sun[1] / (float)V.H; u->sun[2] = k;
    return V.sun_seen && k > 0.02f;
}

/* the scene in V.scene is drawn; the gauges come next */
static void scene_done(void) {
    const int *a = V.scene, large = (int64_t)(a[2] - a[0]) * (a[3] - a[1]) * 4 > (int64_t)V.W * V.H;
    const VkView *e = &V.view[V.nview > 0];
    const float fast = SDL_clamp((e->speed - 18.0f) / 55.0f, 0.0f, 1.2f), strong = V.glow > 1 ? 3.0f : 1.4f, part = (float)(a[3] - a[1]) / (float)V.H;
    const int look = V.look, shade = V.shade && V.can_shade && large, wet = V.wet && V.can_shade && large && e->rain, blur = V.blur && large && fast > 0;
    const int lit = R.can && R.want && large && V.can_shade;
    int glow = V.glow && large && V.lamps, rays, i;
    PostPush u;
    if (!V.light_now) measured();        /* no headlights: all of it is the ground */
    memset(&u, 0, sizeof u);
    u.area[0] = (float)a[0] / (float)V.W; u.area[1] = (float)a[1] / (float)V.H; u.area[2] = (float)a[2] / (float)V.W; u.area[3] = (float)a[3] / (float)V.H;
    memcpy(u.right, e->right, sizeof u.right); memcpy(u.up, e->up, sizeof u.up); memcpy(u.front, e->front, sizeof u.front);
    rays = V.rays && V.can_shade && large && sun_for(a, &u);
    V.tested = V.lamps = 0; V.sun_seen = 0;
    if (!(lit || glow || look || shade || wet || rays || blur || V.soft) || a[2] <= a[0] || a[3] <= a[1]) { V.nview += large; smoke_draw(); return; }
    for (i = 0; i < V.ndone; i++) if (!memcmp(V.done_at[i], a, sizeof V.done_at[i])) { smoke_draw(); return; }        /* once each */
    V.nview += large;
    if (V.ndone < 8) memcpy(V.done_at[V.ndone++], a, sizeof V.done_at[0]);
    if (lit) rt_light(&u);
    if (wet) {                           /* first, and then the spray over it */
        PostPush v = u;
        for (i = 0; i < 3; i++) v.sun[i] = V.light[i];           /* wet.frag: the colour of the light */
        v.look = (float)(V.serial % 100000) * 0.016f;            /* and the time, for what drips into it */
        pass_end(); main_to_picture();
        turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_SRC, L_TEX);
        turn(V.f->cb, V.main.depth.img, depth_aspect(), 0, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        glow_step(5, &V.wt[0], V.depth_set, V.picture_set, 0, 0, V.wet > 1 ? 1.0f : 0.6f, &v);
        glow_step(6, &V.wt[1], V.wt[0].set, VK_NULL_HANDLE, 0, 0, 0, &v);
        turn(V.f->cb, V.main.depth.img, depth_aspect(), 0, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        over(V.wet_pipe, &V.wt[1].set, 1, &v);
        pass_end();
        turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_TEX, L_SRC);
    }
    smoke_draw();
    if (!(glow || look || shade || rays || blur || V.soft)) return;
    pass_end(); main_to_picture();
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_SRC, L_TEX);
    if (shade || rays) turn(V.f->cb, V.main.depth.img, depth_aspect(), 0, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    if (shade) {
        glow_step(3, &V.sh[0], V.depth_set, VK_NULL_HANDLE, 0, 0, V.shade > 1 ? 8.0f : 4.5f, &u);
        glow_step(4, &V.sh[1], V.sh[0].set, VK_NULL_HANDLE, 0, 0, 0, &u);
    }
    if (glow) {
        glow_step(0, &V.g[0], V.picture_set, VK_NULL_HANDLE, 1.0f / (float)V.g[0].w, 1.0f / (float)V.g[0].h, 0, &u);
        for (i = 1; i < GLOWS; i++) glow_step(1, &V.g[i], V.g[i - 1].set, VK_NULL_HANDLE, 1.0f / (float)V.g[i - 1].w, 1.0f / (float)V.g[i - 1].h, 0, &u);
        for (i = GLOWS - 2; i >= 0; i--) glow_step(2, &V.g[i], V.g[i + 1].set, VK_NULL_HANDLE, 1.0f / (float)V.g[i + 1].w, 1.0f / (float)V.g[i + 1].h, 0, &u);
    }
    if (rays) {                          /* into the glow's picture, which is added to the scene in any case */
        const float k = u.sun[2];
        u.sun[2] = k * (V.rays > 1 ? 3.2f : 1.9f) / (strong * part);
        glow_step(glow ? 8 : 7, &V.g[0], V.depth_set, V.picture_set, 0, 0, 0, &u);
        glow = 1;
    }
    if (shade || rays) turn(V.f->cb, V.main.depth.img, depth_aspect(), 0, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    {
        VkPipeline *p = &V.look_pipe[look][glow][shade];
        VkDescriptorSet set[3];
        set[0] = V.picture_set; set[1] = V.g[0].set; set[2] = V.sh[1].set;
        u.amount = strong * part; u.look = V.soft ? 1.0f : 0;
        u.sun[3] = blur ? fast * (V.blur > 1 ? 0.14f : 0.06f) : 0;
        if (!*p) post_pipe(p, V.look_fs, look, glow, shade, V.pass[1][0], V.samples, 0, 1);
        over(*p, set, 3, &u);
    }
    pass_end();
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_TEX, L_SRC);
}

void vk_effects(const VkFx *f) {
    if (V.tested && !f->race) scene_done();
    V.glow = SDL_clamp(f->glow, 0, 2); V.look = SDL_clamp(f->look, 0, 2); V.shade = SDL_clamp(f->shade, 0, 2);
    V.wet = SDL_clamp(f->wet, 0, 2); V.rays = SDL_clamp(f->rays, 0, 2); V.blur = SDL_clamp(f->blur, 0, 2); V.race = f->race;
    V.fog = V.soft && f->race ? f->fog : 0;
}
void vk_view(const VkView v[2]) { memcpy(V.view, v, sizeof V.view); }

/* the sun or the moon: in the sky, before anything with a depth test, one small square flat to the viewer */
static void find_sun(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    const Tex *t;
    float x0, x1, y0, y1;
    uint32_t i;
    if (V.tested || s->depth_test || prim != GFX_TRIS || n != 6 || !s->blend || s->blend_fn > GFX_BLEND_ADD || s->tex <= 0 || s->tex >= MAX_TEX) return;
    t = &V.tex[s->tex];
    if (!t->made || t->gw != t->gh || t->gw > 64 || v[0].rhw > 0.5f) return;
    x0 = x1 = v[0].x; y0 = y1 = v[0].y;
    for (i = 1; i < 6; i++) {
        if (v[i].rhw != v[0].rhw) return;
        x0 = SDL_min(x0, v[i].x); x1 = SDL_max(x1, v[i].x); y0 = SDL_min(y0, v[i].y); y1 = SDL_max(y1, v[i].y);
    }
    if (x1 - x0 < 2.0f || x1 - x0 > (float)V.W * 0.5f) return;
    V.sun[0] = (x0 + x1) * 0.5f; V.sun[1] = (y0 + y1) * 0.5f; V.sun_seen = 1;
}

/* A light: small sprites flat to the viewer. In the sky (before anything with a depth test) that is the sun or the
 * moon; in the scene those that are added to it: head and tail lights, police lights, street lamps, sparks. The
 * light that headlights throw on the road is not flat, and its texture is larger. */
static int is_lamp(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    const Tex *t;
    uint32_t i;
    if (prim != GFX_TRIS || !s->blend || s->tex <= 0 || s->tex >= MAX_TEX || n < 3) return 0;
    t = &V.tex[s->tex];
    if (!t->made || t->gw > 64 || t->gh > 64 || v[0].rhw > 0.5f) return 0;         /* so near: a raindrop on the glass */
    if (s->depth_test ? s->blend_fn != GFX_BLEND_ADD : V.ndone || V.tested || n != 6 || s->blend_fn > GFX_BLEND_ADD || SDL_fabsf(v[0].x - v[1].x) + SDL_fabsf(v[0].x - v[2].x) > (float)V.W * 0.5f) return 0;
    for (i = 0; i + 2 < n; i += 3) if (v[i].rhw != v[i + 1].rhw || v[i].rhw != v[i + 2].rhw) return 0;
    return 1;
}

/* How bright the surfaces are that headlights fall on, without them: a lamp counts for more the darker it is. The
 * game draws some of the ground and then the lights on it, so it is what came since the last light. */
static float g_log[256];
static void measure(const GfxState *s, const GfxVertex *v, uint32_t n) {
    uint32_t i;
    if (!s->depth_test || s->blend_fn != GFX_BLEND_ALPHA) return;
    if (!g_log[255]) for (i = 0; i < 256; i++) g_log[i] = SDL_logf(((float)i + 2.0f) / 255.0f);
    for (i = 0; i < n; i += 3) {         /* by their logarithms, so that a few bright ones do not decide it */
        V.ground[0] += g_log[v[i].color >> 16 & 255]; V.ground[1] += g_log[v[i].color >> 8 & 255]; V.ground[2] += g_log[v[i].color & 255];
    }
    V.ground_n += (n + 2) / 3;
}
static void measured(void) {
    int i;
    for (i = 0; i < 3; i++) { V.light_sum[i] += V.ground[i]; V.ground[i] = 0; }
    V.light_n += V.ground_n; V.ground_n = 0; V.light_now = 1;
}

void vk_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    Tex *t = s->tex > 0 && s->tex < MAX_TEX && V.tex[s->tex].made ? &V.tex[s->tex] : NULL;
    int lamp = 0;
    if (V.is_small && V.sharp) {
        const int solid = menu_solid(s, prim, n);
        if (solid) menu_begin(); else menu_flat();
        if (!(R.want && !V.race && show_car(s, prim, v, n, t))) draw_with(s, prim, v, n, t, 0, 0);
        if (solid) {                     /* and again, at the size of the screen */
            menu_to(1);
            if (!(R.want && !V.race && show_car(s, prim, v, n, t))) draw_to(s, prim, v, n, t);
            menu_to(0);
        }
        return;
    }
    if (R.want && !V.race && show_car(s, prim, v, n, t)) return;
    if (V.race && !V.is_small && (V.glow || V.look || V.shade || V.soft || V.wet || V.rays || V.blur || R.want)) {
        if (V.tested && !s->depth_test) scene_done();
        if (V.rays) find_sun(s, prim, v, n);
        if (V.glow) { lamp = is_lamp(s, prim, v, n) ? 2 : 1; V.lamps += lamp == 2; }
        if (s->depth_test) {
            V.tested++;
            V.scene[0] = SDL_clamp(V.sx0, 0, (int)V.W); V.scene[1] = SDL_clamp(V.sy0, 0, (int)V.H);
            V.scene[2] = SDL_clamp(V.sx1, 0, (int)V.W); V.scene[3] = SDL_clamp(V.sy1, 0, (int)V.H);
        }
        if (V.soft || V.wet || V.rays || R.want) {
            measure(s, v, n);
            if (R.want && R.can && R.now.track && lamp < 2 && is_beam(s, prim, v, n) && (int64_t)(V.scene[2] - V.scene[0]) * (V.scene[3] - V.scene[1]) * 4 > (int64_t)V.W * V.H) { measured(); return; }     /* the lamp's light is worked out instead */
            if (V.soft && lamp < 2 && is_beam(s, prim, v, n)) {
                measured();
                draw_with(s, prim, v, n, t, lamp, 1); draw_with(s, prim, v, n, t, lamp, 2);
                return; }
        }
    }
    /* spray, and with ray tracing what glows: those come after the light, which they are not lit by */
    if (V.race && !V.is_small && (V.wet && V.view[0].rain || R.want && R.can) && V.can_shade && s->depth_test && (int64_t)(V.scene[2] - V.scene[0]) * (V.scene[3] - V.scene[1]) * 4 > (int64_t)V.W * V.H && (is_smoke(s, prim, v, n) || (R.want && R.can && prim == GFX_TRIS && gfx_light_pass(s)))) { smoke_keep(s, v, n, lamp); return; }
    if (V.race && (V.shade && is_smoke(s, prim, v, n) || R.want && R.can && is_faint(s, prim, v, n))) { GfxState a = *s; a.depth_write = 0; draw_with(&a, prim, v, n, t, lamp, 0); return; }
    draw_with(s, prim, v, n, t, lamp, 0);
}

void vk_viewport(int x0, int y0, int x1, int y1) {
    V.sx0 = x0; V.sy0 = y0; V.sx1 = x1; V.sy1 = y1;
    if (V.in_pass) set_scissor();
}

void vk_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth) {
    const Target *t = target();
    float c[4];
    x0 = SDL_clamp(x0, 0, (int)t->w); y0 = SDL_clamp(y0, 0, (int)t->h); x1 = SDL_clamp(x1, 0, (int)t->w); y1 = SDL_clamp(y1, 0, (int)t->h);
    if (x1 <= x0 || y1 <= y0 || !(clear_color || clear_depth)) return;
    if (V.tested) scene_done();          /* the next view of a split screen starts */
    if (V.is_small && V.sharp) { if (clear_color) menu_flat(); if (clear_depth) V.menu_depth = 1; }
    c[0] = ((color >> 16) & 255) / 255.0f; c[1] = ((color >> 8) & 255) / 255.0f; c[2] = (color & 255) / 255.0f; c[3] = V.glow && V.race ? 0 : 1;
    if (!V.in_pass && !x0 && !y0 && x1 == (int)t->w && y1 == (int)t->h) {       /* the whole surface before anything is drawn: the pass starts with it, which GPUs do fastest */
        if (clear_color) { memcpy(V.pend_color, c, sizeof c); V.pend |= 1; }
        if (clear_depth) V.pend |= 2;
        return;
    }
    pass_begin();
    {
        VkClearAttachment a[2];
        VkClearRect r;
        uint32_t n = 0;
        memset(a, 0, sizeof a);
        if (clear_color) { a[n].aspectMask = COLOR; memcpy(a[n].clearValue.color.float32, c, sizeof c); n++; }
        if (clear_depth) { a[n].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; a[n].clearValue.depthStencil.depth = 1.0f; n++; }
        r.rect.offset.x = x0; r.rect.offset.y = y0; r.rect.extent.width = (uint32_t)(x1 - x0); r.rect.extent.height = (uint32_t)(y1 - y0);
        r.baseArrayLayer = 0; r.layerCount = 1;
        vkCmdClearAttachments(V.f->cb, n, a, 1, &r);
    }
}

void vk_target(uint32_t w, uint32_t h, int dx, int dy, int dw, int dh) {
    pass_end();
    V.is_small = w != 0; V.menu_fresh = 0; V.menu_2d = 1; V.menu_open = 0;
    if (w) {
        if (V.small.w != w || V.small.h != h) {
            if (V.small.w) { Junk *j = junk(); j->im = V.small.color; j->fb[0] = V.small.fb; j = junk(); j->im = V.small.depth; if (V.small_was.w) { j = junk(); j->im = V.small_was; memset(&V.small_was, 0, sizeof V.small_was); } }
            if (!target_make(&V.small, w, h, 0)) rt_fatal(NULL, "Vulkan: there is no memory left for the picture.");
            target_first(&V.small);
            menu_images();
        }
        V.dx = dx; V.dy = dy; V.dw = dw; V.dh = dh;
    }
    V.sx0 = V.sy0 = 0; V.sx1 = (int)target()->w; V.sy1 = (int)target()->h;
}

void vk_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1, uint32_t width) {
    const Target *t = target();
    GfxVertex q[6];
    GfxState s;
    int i, sx0 = V.sx0, sy0 = V.sy0, sx1 = V.sx1, sy1 = V.sy1;
    float w = (float)t->w, a = (float)y0, b = (float)y1, u = (float)t->w / (float)V.screen.im.w, va = a / (float)V.screen.im.h, vb = b / (float)V.screen.im.h;
    if (width > V.screen.im.w || y1 > V.screen.im.h) return;
    if (V.is_small && V.sharp) menu_flat();
    tex_put(&V.screen, 0, y0, width, y1 - y0, argb);
    memset(q, 0, sizeof q); memset(&s, 0, sizeof s);
    q[0].y = a; q[0].v = va; q[1].x = w; q[1].y = a; q[1].u = u; q[1].v = va; q[2].x = w; q[2].y = b; q[2].u = u; q[2].v = vb;
    q[3] = q[0]; q[4] = q[2]; q[5].y = b; q[5].v = vb;
    for (i = 0; i < 6; i++) { q[i].rhw = 1; q[i].color = 0xFFFFFFFFu; q[i].spec = 0xFF000000u; }
    s.texop = GFX_TEX_DECAL;
    vk_viewport(0, 0, (int)t->w, (int)t->h);
    draw_with(&s, GFX_TRIS, q, 6, &V.screen, 0, 0);
    vk_viewport(sx0, sy0, sx1, sy1);
}


/* ---- reading ------------------------------------------------------------------------ */
/* main's samples averaged into picture, which is left ready to be copied from */
static void resolve(void) {
    VkImageResolve r;
    memset(&r, 0, sizeof r);
    r.srcSubresource.aspectMask = r.dstSubresource.aspectMask = COLOR; r.srcSubresource.layerCount = r.dstSubresource.layerCount = 1;
    r.extent.width = V.W; r.extent.height = V.H; r.extent.depth = 1;
    turn(V.f->cb, V.main.color.img, COLOR, 0, 1, L_ATT, L_SRC);
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_NEW, L_DST);
    vkCmdResolveImage(V.f->cb, V.main.color.img, L_SRC, V.picture.img, L_DST, 1, &r);
    turn(V.f->cb, V.main.color.img, COLOR, 0, 1, L_SRC, L_ATT);
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_DST, L_SRC);
}

/* an image that is ready to be copied from, now: what is recorded is sent and waited for. after: what it goes
 * back to (L_SRC: stays) */
static void read_image(const Image *im, VkImageLayout after, uint32_t *argb) {
    const VkMemoryPropertyFlags vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    VkDeviceSize n = (VkDeviceSize)im->w * im->h * 4;
    VkBufferImageCopy r;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    if (V.rbs < n) {
        if (V.rbs) { vkDeviceWaitIdle(V.dev); vkDestroyBuffer(V.dev, V.rb, NULL); vkFreeMemory(V.dev, V.rbm, NULL); }
        if (!buffer_make(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, vis | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, vis, &V.rb, &V.rbm, &V.rbp, &V.rb_coherent))
            rt_fatal(NULL, "Vulkan: there is no memory left to read the picture.");
        V.rbs = n;
    }
    memset(&r, 0, sizeof r);
    r.imageSubresource.aspectMask = COLOR; r.imageSubresource.layerCount = 1;
    r.imageExtent.width = im->w; r.imageExtent.height = im->h; r.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(V.f->cb, im->img, L_SRC, V.rb, 1, &r);
    vkCmdPipelineBarrier(V.f->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    if (after != L_SRC) turn(V.f->cb, im->img, COLOR, 0, 1, L_SRC, after);
    frame_send(VK_NULL_HANDLE, VK_NULL_HANDLE);
    frame_begin();                       /* the same frame's memory again: this waits for it */
    if (!V.rb_coherent) { VkMappedMemoryRange mr = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, V.rbm, 0, VK_WHOLE_SIZE}; vkInvalidateMappedMemoryRanges(V.dev, 1, &mr); }
    memcpy(argb, V.rbp, (size_t)n);
}

/* soft: picture, which is ready to be copied from, in 8 bits */
static void to_plain(void) {
    turn(V.f->cb, V.plain.img, COLOR, 0, 1, L_NEW, L_DST);
    blit(&V.picture, V.plain.img, 0, 0, (int)V.W, (int)V.H);
    turn(V.f->cb, V.plain.img, COLOR, 0, 1, L_DST, L_SRC);
}

/* main as it is, in picture, which is left ready to be copied from */
static void main_to_picture(void) {
    if (V.main.ms) { resolve(); return; }
    turn(V.f->cb, V.main.color.img, COLOR, 0, 1, L_ATT, L_SRC);
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_NEW, L_DST);
    blit(&V.main.color, V.picture.img, 0, 0, (int)V.W, (int)V.H);
    turn(V.f->cb, V.main.color.img, COLOR, 0, 1, L_SRC, L_ATT);
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_DST, L_SRC);
}

void vk_read(uint32_t *argb) {
    pass_end();
    if (target() == &V.main && V.soft) { main_to_picture(); to_plain(); read_image(&V.plain, L_SRC, argb); }
    else if (target()->ms) { resolve(); read_image(&V.picture, L_SRC, argb); }
    else { turn(V.f->cb, target()->color.img, COLOR, 0, 1, L_ATT, L_SRC); read_image(&target()->color, L_ATT, argb); }
}
void vk_read_picture(uint32_t *argb) {
    if (V.soft) { if (V.out != &V.picture) return; to_plain(); read_image(&V.plain, L_SRC, argb); }
    else read_image(V.out, L_SRC, argb);
}

/* ---- the window --------------------------------------------------------------------- */
static void swap_kill(void) {
    uint32_t i;
    if (V.dev) vkDeviceWaitIdle(V.dev);
    for (i = 0; i < V.nsci; i++) if (V.done[i]) vkDestroySemaphore(V.dev, V.done[i], NULL);
    memset(V.done, 0, sizeof V.done);
    V.nsci = 0;
}

/* 0: there is nothing to show in now (minimized) */
static int swap_make(int vsync) {
    VkSurfaceCapabilitiesKHR cap;
    VkSurfaceFormatKHR f[64];
    VkPresentModeKHR m[16], mode = VK_PRESENT_MODE_FIFO_KHR;
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSwapchainKHR old = V.sc;
    uint32_t n = 64, i, k = 0;
    int w = 0, h = 0;
    swap_kill();
    if (!good(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.pd, V.surf, &cap), "window")) return 0;
    SDL_GetWindowSizeInPixels(V.win, &w, &h);
    if (cap.currentExtent.width != 0xFFFFFFFFu) { w = (int)cap.currentExtent.width; h = (int)cap.currentExtent.height; }
    else { w = SDL_clamp(w, (int)cap.minImageExtent.width, (int)SDL_min(cap.maxImageExtent.width, 65535u)); h = SDL_clamp(h, (int)cap.minImageExtent.height, (int)SDL_min(cap.maxImageExtent.height, 65535u)); }
    if (w <= 0 || h <= 0 || !cap.maxImageExtent.width) { V.sc_stale = 1; return 0; }
    vkGetPhysicalDeviceSurfaceFormatsKHR(V.pd, V.surf, &n, f);
    for (i = 0; i < n; i++)
        if ((f[i].format == VK_FORMAT_B8G8R8A8_UNORM || f[i].format == VK_FORMAT_R8G8B8A8_UNORM) && f[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { k = i; break; }
    if (!n || i == n || !(cap.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) { good(VK_ERROR_FORMAT_NOT_SUPPORTED, "the window's colours"); return 0; }
    if (!vsync) {                        /* the newest frame without tearing where there is such a mode, as fast as it goes */
        n = 16;
        vkGetPhysicalDeviceSurfacePresentModesKHR(V.pd, V.surf, &n, m);
        for (i = 0; i < n; i++) if (m[i] == VK_PRESENT_MODE_IMMEDIATE_KHR && mode == VK_PRESENT_MODE_FIFO_KHR) mode = m[i];
            else if (m[i] == VK_PRESENT_MODE_MAILBOX_KHR) mode = m[i];
    }
    n = SDL_max(cap.minImageCount + 1, 3u);
    if (cap.maxImageCount && n > cap.maxImageCount) n = cap.maxImageCount;
    ci.surface = V.surf; ci.minImageCount = n; ci.imageFormat = f[k].format; ci.imageColorSpace = f[k].colorSpace;
    ci.imageExtent.width = (uint32_t)w; ci.imageExtent.height = (uint32_t)h; ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.preTransform = cap.currentTransform; ci.presentMode = mode; ci.clipped = VK_TRUE; ci.oldSwapchain = old;
    for (i = 0; i < 4; i++) if (cap.supportedCompositeAlpha >> i & 1) { ci.compositeAlpha = (VkCompositeAlphaFlagBitsKHR)(1u << i); break; }       /* opaque when it can be */
    V.sc = VK_NULL_HANDLE;
    i = (uint32_t)good(vkCreateSwapchainKHR(V.dev, &ci, NULL, &V.sc), "window");
    if (old) vkDestroySwapchainKHR(V.dev, old, NULL);
    if (!i) { V.sc = VK_NULL_HANDLE; return 0; }
    V.nsci = 16;
    if (vkGetSwapchainImagesKHR(V.dev, V.sc, &V.nsci, V.sci) != VK_SUCCESS) { V.nsci = 0; good(VK_ERROR_INITIALIZATION_FAILED, "the window's images"); return 0; }
    for (i = 0; i < V.nsci; i++) good(vkCreateSemaphore(V.dev, &si, NULL, &V.done[i]), "semaphore");
    V.sc_fmt = ci.imageFormat; V.sc_ext = ci.imageExtent; V.sc_vsync = vsync; V.sc_stale = 0;
    rt_log("gfx: window %dx%d, %u images, %s", w, h, V.nsci, mode == VK_PRESENT_MODE_FIFO_KHR ? "in step with the screen" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "newest frame" : "at once");
    return 1;
}

static void letterbox(int ww, int wh, int r[4]) {          /* keeping the picture's shape */
    if ((int64_t)ww * V.H > (int64_t)wh * V.W) { r[3] = wh; r[2] = (int)((int64_t)wh * V.W / V.H); }
    else { r[2] = ww; r[3] = (int)((int64_t)ww * V.H / V.W); }
    r[0] = (ww - r[2]) / 2; r[1] = (wh - r[3]) / 2;
}

static void blit(const Image *src, VkImage dst, int x, int y, int w, int h) {
    VkImageBlit b;
    memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = COLOR; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = (int32_t)src->w; b.srcOffsets[1].y = (int32_t)src->h; b.srcOffsets[1].z = 1;
    b.dstOffsets[0].x = x; b.dstOffsets[0].y = y; b.dstOffsets[1].x = x + w; b.dstOffsets[1].y = y + h; b.dstOffsets[1].z = 1;
    vkCmdBlitImage(V.f->cb, src->img, L_SRC, dst, L_DST, 1, &b, VK_FILTER_LINEAR);
}
static void black(VkImage img) {
    VkClearColorValue c = {{0, 0, 0, 1}};
    VkImageSubresourceRange r = {COLOR, 0, 1, 0, 1};
    vkCmdClearColorImage(V.f->cb, img, L_DST, &c, 1, &r);
}

/* the overlay: the first rectangle is its ground, the others lie in it; copied over the picture in one go */
void vk_fill(int x, int y, int w, int h, uint32_t argb) {
    int i, j;
    if (!V.fdirty) { free(V.fpx); V.fpx = (uint32_t *)malloc((size_t)w * (size_t)h * 4); V.fx = x; V.fy = y; V.fw = w; V.fh = h; V.fdirty = 1; }
    if (V.sc_fmt == VK_FORMAT_R8G8B8A8_UNORM) argb = (argb & 0xFF00FF00u) | (argb >> 16 & 255) | (argb & 255) << 16;
    for (j = SDL_max(y, V.fy); j < y + h && j < V.fy + V.fh; j++)
        for (i = SDL_max(x, V.fx); i < x + w && i < V.fx + V.fw; i++) V.fpx[(size_t)(j - V.fy) * (size_t)V.fw + (size_t)(i - V.fx)] = argb;
}

void vk_present(int vsync, int r[4], const VkHooks *hk) {
    VkResult e = VK_NOT_READY;
    uint32_t at = 0;
    int ww = 0, wh = 0, shown = 0, back = 0;
    if (V.tested) scene_done();
    V.ndone = 0;
    if (V.light_n > 50) {
        int i;
        for (i = 0; i < 3; i++) V.light[i] += (SDL_expf((float)(V.light_sum[i] / V.light_n)) - V.light[i]) * (V.light[i] > 0 ? 0.1f : 1.0f);
    }
    memset(V.light_sum, 0, sizeof V.light_sum); V.light_n = 0;
    memset(V.ground, 0, sizeof V.ground); V.ground_n = 0; V.light_now = 0; V.nview = 0; V.sun_seen = 0;
    pass_end();
    if (V.is_small && V.sharp) menu_done();
    if (V.is_small && !V.sharp) {        /* the mode-sized surface, scaled into the display one */
        int x0 = SDL_clamp(V.dx, 0, (int)V.W), y0 = SDL_clamp(V.dy, 0, (int)V.H), x1 = SDL_clamp(V.dx + V.dw, x0, (int)V.W), y1 = SDL_clamp(V.dy + V.dh, y0, (int)V.H);
        V.out = &V.picture;
        turn(V.f->cb, V.small.color.img, COLOR, 0, 1, L_ATT, L_SRC);
        turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_NEW, L_DST);
        black(V.picture.img);
        turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_DST, L_DST);
        if (x1 > x0 && y1 > y0) blit(&V.small.color, V.picture.img, x0, y0, x1 - x0, y1 - y0);
        turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_DST, L_SRC);
        turn(V.f->cb, V.small.color.img, COLOR, 0, 1, L_SRC, L_ATT);
    } else if (V.main.ms || V.soft) { V.out = &V.picture; main_to_picture(); }
    else { V.out = &V.main.color; back = 1; turn(V.f->cb, V.main.color.img, COLOR, 0, 1, L_ATT, L_SRC); }
    hk->picture();

    SDL_GetWindowSizeInPixels(V.win, &ww, &wh);
    if (!V.sc || V.sc_stale || V.sc_vsync != vsync) swap_make(vsync);
    if (V.sc && V.nsci) {
        e = vkAcquireNextImageKHR(V.dev, V.sc, 500000000u, V.f->got, VK_NULL_HANDLE, &at);
        if (e == VK_ERROR_OUT_OF_DATE_KHR && swap_make(vsync)) e = vkAcquireNextImageKHR(V.dev, V.sc, 500000000u, V.f->got, VK_NULL_HANDLE, &at);
        if (e == VK_SUBOPTIMAL_KHR || e == VK_ERROR_OUT_OF_DATE_KHR) V.sc_stale = 1;
        else if (e < 0) good(e, "the window's next image");
        shown = e == VK_SUCCESS || e == VK_SUBOPTIMAL_KHR;
    }
    if (shown) {
        letterbox((int)V.sc_ext.width, (int)V.sc_ext.height, r);
        turn(V.f->cb, V.sci[at], COLOR, 0, 1, L_NEW, L_DST);
        if (r[2] != (int)V.sc_ext.width || r[3] != (int)V.sc_ext.height) { black(V.sci[at]); turn(V.f->cb, V.sci[at], COLOR, 0, 1, L_DST, L_DST); }
        if (r[2] > 0 && r[3] > 0) blit(V.out, V.sci[at], r[0], r[1], r[2], r[3]);
        V.fdirty = 0;
        hk->overlay(r[0], r[1], r[2], r[3]);
        if (V.fdirty && V.fx >= 0 && V.fy >= 0 && V.fx + V.fw <= (int)V.sc_ext.width && V.fy + V.fh <= (int)V.sc_ext.height) {
            VkBufferImageCopy c;
            VkBuffer buf;
            memset(&c, 0, sizeof c);
            memcpy(room((VkDeviceSize)V.fw * (VkDeviceSize)V.fh * 4, &buf, &c.bufferOffset), V.fpx, (size_t)V.fw * (size_t)V.fh * 4);
            c.imageSubresource.aspectMask = COLOR; c.imageSubresource.layerCount = 1;
            c.imageOffset.x = V.fx; c.imageOffset.y = V.fy; c.imageExtent.width = (uint32_t)V.fw; c.imageExtent.height = (uint32_t)V.fh; c.imageExtent.depth = 1;
            turn(V.f->cb, V.sci[at], COLOR, 0, 1, L_DST, L_DST);
            vkCmdCopyBufferToImage(V.f->cb, buf, V.sci[at], L_DST, 1, &c);
        }
        turn(V.f->cb, V.sci[at], COLOR, 0, 1, L_DST, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    if (back) turn(V.f->cb, V.main.color.img, COLOR, 0, 1, L_SRC, L_ATT);
    frame_send(shown ? V.f->got : VK_NULL_HANDLE, shown ? V.done[at] : VK_NULL_HANDLE);
    if (shown) {
        VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &V.done[at]; pi.swapchainCount = 1; pi.pSwapchains = &V.sc; pi.pImageIndices = &at;
        e = vkQueuePresentKHR(V.queue, &pi);
        if (e == VK_ERROR_OUT_OF_DATE_KHR || e == VK_SUBOPTIMAL_KHR) V.sc_stale = 1;
        else good(e, "showing the picture");
        if (ww != (int)V.sc_ext.width || wh != (int)V.sc_ext.height) V.sc_stale = 1;      /* Wayland: the window's size is ours to follow */
    } else SDL_Delay(10);                /* minimized: the game goes on, at no more than it would show */
    V.out = NULL;
    V.nf = (V.nf + 1) % FRAMES;
    frame_begin();
}

/* ---- start ------------------------------------------------------------------------- */
static int has_ext(VkPhysicalDevice pd, const char *name) {
    uint32_t n = 0, i;
    int ok = 0;
    VkExtensionProperties *e;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
    e = (VkExtensionProperties *)malloc((n + 1) * sizeof *e);
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, e);
    for (i = 0; i < n && !ok; i++) ok = !strcmp(e[i].extensionName, name);
    free(e);
    return ok;
}

/* the card: a graphics card before the processor's own graphics, before anything else */
static int pick(void) {
    VkPhysicalDevice pd[16];
    uint32_t n = 16, i, k;
    int best = 0;
    const char *cpu = getenv("NFS3_VK_CPU");
    if (!good(vkEnumeratePhysicalDevices(V.inst, &n, pd), "graphics cards")) return 0;
    for (i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        VkQueueFamilyProperties q[32];
        uint32_t nq = 32;
        int score;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? (cpu ? 1 : 0) : 2;
        if (score <= best || !has_ext(pd[i], VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
        vkGetPhysicalDeviceQueueFamilyProperties(pd[i], &nq, q);
        for (k = 0; k < nq; k++) {
            VkBool32 show = VK_FALSE;
            if (!(q[k].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (vkGetPhysicalDeviceSurfaceSupportKHR(pd[i], k, V.surf, &show) != VK_SUCCESS || !show) continue;
            best = score; V.pd = pd[i]; V.family = k; V.prop = p;
            break;
        }
    }
    return best > 0;
}

static VkSampleCountFlagBits samples_for(int want) {
    VkSampleCountFlags can = V.prop.limits.framebufferColorSampleCounts & V.prop.limits.framebufferDepthSampleCounts;
    if (V.can_shade && !(V.prop.limits.sampledImageDepthSampleCounts & VK_SAMPLE_COUNT_4_BIT)) V.can_shade = 0;
    int s = 8;
    for (; s > 1; s /= 2) if (s <= want && can & (VkSampleCountFlags)s) return (VkSampleCountFlagBits)s;
    return VK_SAMPLE_COUNT_1_BIT;
}

/* the surfaces for V.W x V.H with V.samples */
static int surfaces(void) {
    if (V.W > V.prop.limits.maxImageDimension2D || V.H > V.prop.limits.maxImageDimension2D) return 0;
    if (!target_make(&V.main, V.W, V.H, 1)) return 0;
    if (image_make(&V.picture, V.W, V.H, 1, V.fmt, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, COLOR)) {
        if (!V.soft || image_make(&V.plain, V.W, V.H, 1, COLOR_FMT, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, COLOR)) return 1;
        image_kill(&V.picture);
    }
    vkDestroyFramebuffer(V.dev, V.main.fb, NULL); image_kill(&V.main.color); image_kill(&V.main.depth);
    memset(&V.main, 0, sizeof V.main);
    return 0;
}

static int start(SDL_Window *win, uint32_t less_w, uint32_t less_h, int samples, float aniso, int soft, char *err, size_t errlen) {
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
    PFN_vkCreateInstance create;
    PFN_vkEnumerateInstanceVersion version;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    VkPhysicalDeviceFeatures can, use;
    const char *ext[4] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    void *chain = NULL;
    const float one = 1.0f;
    uint32_t v = VK_API_VERSION_1_0, n;
    int i;
    if (!gipa) { snprintf(err, errlen, "no Vulkan on this PC"); return 0; }
    create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    version = (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    if (version) version(&v);
    app.pApplicationName = "ThirdGear"; app.apiVersion = SDL_min(v, VK_API_VERSION_1_2);
    ii.pApplicationInfo = &app; ii.ppEnabledExtensionNames = SDL_Vulkan_GetInstanceExtensions(&ii.enabledExtensionCount);
    if (!create || !good(create(&ii, NULL, &V.inst), "start")) { V.inst = VK_NULL_HANDLE; snprintf(err, errlen, "Vulkan does not start"); return 0; }
#define X(f) if (!(vk##f = (PFN_vk##f)gipa(V.inst, "vk" #f))) { snprintf(err, errlen, "vk" #f " is missing"); return 0; }
    INSTANCE_FNS(X)
#undef X
    if (!SDL_Vulkan_CreateSurface(win, V.inst, NULL, &V.surf)) { snprintf(err, errlen, "no Vulkan in this window: %s", SDL_GetError()); return 0; }
    if (!pick()) { snprintf(err, errlen, "no graphics card with Vulkan"); return 0; }
    vkGetPhysicalDeviceMemoryProperties(V.pd, &V.memp);
    vkGetPhysicalDeviceFeatures(V.pd, &can);
    memset(&use, 0, sizeof use);
    use.samplerAnisotropy = can.samplerAnisotropy;
    V.aniso = !can.samplerAnisotropy || aniso < 1.0f ? 1.0f : SDL_min(aniso, V.prop.limits.maxSamplerAnisotropy);
    qi.queueFamilyIndex = V.family; qi.queueCount = 1; qi.pQueuePriorities = &one;
    di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi; di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = ext; di.pEnabledFeatures = &use;
    R.can = R.want && rt_features(V.pd, &chain);
    if (R.can) { di.enabledExtensionCount = 4; di.pNext = chain; }
    else if (R.want) rt_log("gfx: this graphics card or its driver cannot trace rays: the game runs without");
    if (!good(vkCreateDevice(V.pd, &di, NULL, &V.dev), "graphics card")) { V.dev = VK_NULL_HANDLE; snprintf(err, errlen, "the graphics card does not start with Vulkan"); return 0; }
#define X(f) if (!(vk##f = (PFN_vk##f)vkGetDeviceProcAddr(V.dev, "vk" #f))) { snprintf(err, errlen, "vk" #f " is missing"); return 0; }
    DEVICE_FNS(X)
    if (R.can) { RT_FNS(X) }
#undef X
    vkGetDeviceQueue(V.dev, V.family, 0, &V.queue);
    {   /* 24 bits of depth, as OpenGL; AMD has only the 32-bit one */
        static const VkFormat f[] = {VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT};
        VkFormatProperties fp;
        for (i = getenv("NFS3_VK_D32") ? 2 : 0; i < 3; i++) {
            vkGetPhysicalDeviceFormatProperties(V.pd, f[i], &fp);
            if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) { V.depth_fmt = f[i]; V.can_shade = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0; break; }
        }
        if (i == 3) { snprintf(err, errlen, "no depth buffer"); return 0; }
    }
    V.soft = soft != 0; V.fmt = soft ? VK_FORMAT_R16G16B16A16_SFLOAT : COLOR_FMT;
    snprintf(err, errlen, "Vulkan could not be set up");
    for (i = 0; i < FRAMES; i++) {
        Frame *f = &V.fr[i];
        VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, V.family};
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkCommandBuffer cb[2];
        if (!good(vkCreateCommandPool(V.dev, &pi, NULL, &f->pool), "commands")) return 0;
        ai.commandPool = f->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 2;
        if (!good(vkAllocateCommandBuffers(V.dev, &ai, cb), "commands")) return 0;
        f->up = cb[0]; f->cb = cb[1];
        if (!good(vkCreateFence(V.dev, &fi, NULL, &f->fence), "fence") || !good(vkCreateSemaphore(V.dev, &si, NULL, &f->got), "semaphore")) return 0;
    }
    {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        li.bindingCount = 1; li.pBindings = &b;
        if (!good(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &V.dsl), "layout")) return 0;
        pi.setLayoutCount = 1; pi.pSetLayouts = &V.dsl; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &pr;
        if (!good(vkCreatePipelineLayout(V.dev, &pi, NULL, &V.pl), "layout")) return 0;
        mi.codeSize = sizeof spv_game_vert; mi.pCode = spv_game_vert;
        if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.vs), "shader")) return 0;
        mi.codeSize = sizeof spv_game_frag; mi.pCode = spv_game_frag;
        if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &V.fs), "shader")) return 0;
    }
    {   /* a size or anti-aliasing that is too much for the card: less, as gfx_gl.c's targets() */
        const struct { uint32_t w, h; int s; } t[] = {{V.W, V.H, samples}, {V.W, V.H, 0}, {less_w, less_h, samples}, {less_w, less_h, 0}, {1920, 1080, samples}, {1920, 1080, 0}, {1280, 720, 0}, {640, 480, 0}};
        for (i = 0; i < 8; i++) {
            V.W = t[i].w; V.H = t[i].h; V.samples = samples_for(t[i].s); g_fail = VK_SUCCESS;
            if (!V.pass[0][0] || i) { memset(V.pass, 0, sizeof V.pass); if (!passes_make()) return 0; }
            if (surfaces()) break;
        }
        if (i == 8) return 0;
        if (i) rt_log("gfx: %ux%u with %dx anti-aliasing is more than this graphics card can do: %ux%u with %dx", t[0].w, t[0].h, samples ? samples : 1, V.W, V.H, (int)V.samples);
    }
    if (!swap_make(1) && g_fail < 0) { snprintf(err, errlen, "Vulkan cannot show in this window"); return 0; }
    frame_begin();
    tex_make(&V.screen, V.W, V.H, 1);
    tex_make(&V.white, 1, 1, 1);
    { const uint32_t w = 0xFFFFFFFFu; tex_put(&V.white, 0, 0, 1, 1, &w); }
    target_first(&V.main);
    if (!post_make()) return 0;
    if (R.can && !(V.can_shade && rt_make() && show_make())) { rt_log("gfx: ray tracing could not be set up: the game runs without"); R.can = 0; g_fail = VK_SUCCESS; }
    V.sx1 = (int)V.W; V.sy1 = (int)V.H;
    if (g_fail < 0) return 0;
    n = V.prop.apiVersion;
    rt_log("gfx: Vulkan %u.%u.%u, %s, driver %08x; render target %ux%u", VK_API_VERSION_MAJOR(n), VK_API_VERSION_MINOR(n), VK_API_VERSION_PATCH(n), V.prop.deviceName, V.prop.driverVersion, V.W, V.H);
    rt_log("gfx: anti-aliasing %dx, anisotropic filtering %gx, depth %s; the card can trace rays: %s", (int)V.samples, (double)V.aniso,
           V.depth_fmt == VK_FORMAT_D32_SFLOAT ? "32 bit" : "24 bit", has_ext(V.pd, "VK_KHR_ray_query") ? "yes" : "no");
    return 1;
}

void vk_sharp_menus(int on) { V.sharp = on; }
void vk_rt_want(int on) { R.want = on; }
int vk_rt_on(void) { return R.want && R.can; }

int vk_start(SDL_Window *win, uint32_t *width, uint32_t *height, uint32_t less_w, uint32_t less_h, int *samples, float *aniso, int soft, char *err, size_t errlen) {
    V.win = win; V.W = *width; V.H = *height;
    if (start(win, less_w, less_h, *samples, *aniso, soft, err, errlen)) {
        g_trying = 0;
        *width = V.W; *height = V.H; *samples = V.samples == VK_SAMPLE_COUNT_1_BIT ? 0 : (int)V.samples; *aniso = V.aniso;
        return 1;
    }
    /* OpenGL takes over: the window has to be free of Vulkan. What the card holds goes with the device. */
    if (V.dev) {
        if (vkDeviceWaitIdle) vkDeviceWaitIdle(V.dev);
        if (V.sc && vkDestroySwapchainKHR) { swap_kill(); vkDestroySwapchainKHR(V.dev, V.sc, NULL); }
    }
    if (V.surf && vkDestroySurfaceKHR) vkDestroySurfaceKHR(V.inst, V.surf, NULL);
    V.sc = VK_NULL_HANDLE; V.surf = VK_NULL_HANDLE;
    return 0;
}
