/* Ray tracing for gfx_vk.c, which includes this: the track and the cars as structures that the card can follow rays
 * through (VK_KHR_acceleration_structure, VK_KHR_ray_query), and a pass that lights the scene with them (light.frag).
 * The game draws everything as ever; this only says how much light gets where. */
#define RT_FNS(X) X(CreateAccelerationStructureKHR) X(DestroyAccelerationStructureKHR) X(GetAccelerationStructureBuildSizesKHR) \
    X(CmdBuildAccelerationStructuresKHR) X(GetAccelerationStructureDeviceAddressKHR) X(GetBufferDeviceAddress)
#define X(n) static PFN_vk##n vk##n;
RT_FNS(X)
#undef X

typedef struct RtBuf { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceAddress at; VkDeviceSize size; } RtBuf;
typedef struct RtShape { VkAccelerationStructureKHR as; VkDeviceAddress at; RtBuf store, pos, scratch; } RtShape;
typedef struct RtFrame { VkAccelerationStructureKHR as; RtBuf store, scratch, inst, lights; VkDescriptorSet set; int bound; } RtFrame;

static struct {
    int want, can, built;                /* built: the frame's world is there (V.serial) */
    uint64_t serial;
    uint32_t align;
    RtShape shape[256];
    RtBuf attr, mask; uint32_t holes; int track;
    RtFrame fr[FRAMES];
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkShaderModule light_fs, lit_fs, even_fs;
    VkPipeline light, smooth, lit;
    Glow lt[2];
    RtScene now;
    /* the car in the menu */
    struct { RtShape car; VkAccelerationStructureKHR as; RtBuf store, scratch, inst; VkDescriptorSet set; } show[FRAMES];
    VkDescriptorSetLayout show_dsl; VkPipelineLayout show_pl; VkShaderModule show_vs, show_fs; VkPipeline show_pipe[2][3];
    uint64_t show_serial; float show_mid[3], show_floor; int show_ok;
} R;

static int rt_buf(RtBuf *b, VkDeviceSize size, VkBufferUsageFlags use, int host) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VkMemoryAllocateFlagsInfo fi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkBufferDeviceAddressInfo di = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    VkMemoryRequirements q;
    int t;
    memset(b, 0, sizeof *b);
    bi.size = size; bi.usage = use | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!good(vkCreateBuffer(V.dev, &bi, NULL, &b->buf), "ray tracing")) return 0;
    vkGetBufferMemoryRequirements(V.dev, b->buf, &q);
    t = host ? mem_type(q.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) : mem_type(q.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    fi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT; ai.pNext = &fi; ai.allocationSize = q.size; ai.memoryTypeIndex = (uint32_t)t;
    if (t < 0 || !good(vkAllocateMemory(V.dev, &ai, NULL, &b->mem), "ray tracing memory") || !good(vkBindBufferMemory(V.dev, b->buf, b->mem, 0), "ray tracing memory")) return 0;
    if (host && !good(vkMapMemory(V.dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void **)&b->ptr), "ray tracing memory")) return 0;
    di.buffer = b->buf; b->at = vkGetBufferDeviceAddress(V.dev, &di); b->size = size;
    return 1;
}
static void rt_drop(RtBuf *b) {
    if (b->buf) vkDestroyBuffer(V.dev, b->buf, NULL);
    if (b->mem) vkFreeMemory(V.dev, b->mem, NULL);
    memset(b, 0, sizeof *b);
}

static int rt_features(VkPhysicalDevice pd, void **chain) {
    static VkPhysicalDeviceRayQueryFeaturesKHR rq = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    static VkPhysicalDeviceAccelerationStructureFeaturesKHR as = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    static VkPhysicalDeviceBufferDeviceAddressFeatures ba = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceFeatures2 f = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceProperties2 p = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    PFN_vkGetPhysicalDeviceFeatures2 gf = (PFN_vkGetPhysicalDeviceFeatures2)((PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr())(V.inst, "vkGetPhysicalDeviceFeatures2");
    PFN_vkGetPhysicalDeviceProperties2 gp = (PFN_vkGetPhysicalDeviceProperties2)((PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr())(V.inst, "vkGetPhysicalDeviceProperties2");
    if (!gf || !gp || V.prop.apiVersion < VK_API_VERSION_1_2 || !has_ext(pd, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) || !has_ext(pd, VK_KHR_RAY_QUERY_EXTENSION_NAME) || !has_ext(pd, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME)) return 0;
    rq.pNext = &as; as.pNext = &ba; f.pNext = &rq; gf(pd, &f);
    if (!rq.rayQuery || !as.accelerationStructure || !ba.bufferDeviceAddress) return 0;
    as.accelerationStructureCaptureReplay = as.accelerationStructureIndirectBuild = as.accelerationStructureHostCommands = as.descriptorBindingAccelerationStructureUpdateAfterBind = VK_FALSE;
    ba.bufferDeviceAddressCaptureReplay = ba.bufferDeviceAddressMultiDevice = VK_FALSE;
    p.pNext = &ap; gp(pd, &p); R.align = SDL_max(ap.minAccelerationStructureScratchOffsetAlignment, 1u);
    *chain = &rq;
    return 1;
}

static void rt_wait(VkCommandBuffer cb, VkPipelineStageFlags to, VkAccessFlags what) {
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR; b.dstAccessMask = what;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, to, 0, 1, &b, 0, NULL, 0, NULL);
}

static int rt_as(VkAccelerationStructureTypeKHR type, uint32_t ngeo, const VkAccelerationStructureGeometryKHR *g, const uint32_t *count, uint32_t room_for, VkAccelerationStructureKHR *as, RtBuf *store, RtBuf *scratch, VkCommandBuffer cb) {
    VkAccelerationStructureBuildGeometryInfoKHR b = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    VkAccelerationStructureBuildSizesInfoKHR z = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    VkAccelerationStructureBuildRangeInfoKHR r[2];
    const VkAccelerationStructureBuildRangeInfoKHR *pr = r;
    uint32_t i;
    memset(r, 0, sizeof r);
    for (i = 0; i < ngeo; i++) r[i].primitiveCount = count[i];
    b.type = type; b.flags = type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    b.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; b.geometryCount = ngeo; b.pGeometries = g;
    if (!*as) {
        VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        uint32_t most[2];
        for (i = 0; i < ngeo; i++) most[i] = room_for ? room_for : count[i];
        vkGetAccelerationStructureBuildSizesKHR(V.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b, most, &z);
        if (!rt_buf(store, z.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0) || !rt_buf(scratch, z.buildScratchSize + R.align, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0)) return 0;
        ci.buffer = store->buf; ci.size = z.accelerationStructureSize; ci.type = type;
        if (!good(vkCreateAccelerationStructureKHR(V.dev, &ci, NULL, as), "ray tracing")) return 0;
    }
    b.dstAccelerationStructure = *as; b.scratchData.deviceAddress = (scratch->at + R.align - 1) / R.align * R.align;
    vkCmdBuildAccelerationStructuresKHR(cb, 1, &b, &pr);
    return 1;
}

/* a shape from the game: the track (0) or a car's model */
void vk_rt_mesh(int id, RtMesh *m) {
    RtShape *s;
    VkAccelerationStructureGeometryKHR g[2];
    uint32_t count[2], n = 0, i;
    if (!R.can || id < 0 || id >= 256) { rtscene_free(m); return; }
    s = &R.shape[id];
    if (s->as) {
        vkDeviceWaitIdle(V.dev); vkDestroyAccelerationStructureKHR(V.dev, s->as, NULL);      /* another track is loaded: nobody sees it */
        rt_drop(&s->store); rt_drop(&s->pos); rt_drop(&s->scratch); memset(s, 0, sizeof *s);
    }
    if (!id) {
        rt_drop(&R.attr); rt_drop(&R.mask); R.track = 0;
        if (!rt_buf(&R.attr, (VkDeviceSize)m->ntri * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1) || !rt_buf(&R.mask, (VkDeviceSize)m->nmask * 512, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1)) { R.can = 0; return; }
        memcpy(R.attr.ptr, m->attr, (size_t)m->ntri * 16); memcpy(R.mask.ptr, m->mask, (size_t)m->nmask * 512);
        R.holes = m->nopaque; for (i = 0; i < FRAMES; i++) R.fr[i].bound = 0;
    }
    if (!rt_buf(&s->pos, (VkDeviceSize)m->ntri * 36, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1)) { R.can = 0; return; }
    memcpy(s->pos.ptr, m->pos, (size_t)m->ntri * 36);
    memset(g, 0, sizeof g);
    for (i = 0; i < 2; i++) {
        const uint32_t a = i ? m->nopaque : 0, k = i ? m->ntri - m->nopaque : m->nopaque;
        if (!k) continue;
        g[n].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR; g[n].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; g[n].flags = i ? 0 : VK_GEOMETRY_OPAQUE_BIT_KHR;
        g[n].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        g[n].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT; g[n].geometry.triangles.vertexStride = 12; g[n].geometry.triangles.maxVertex = 3 * k - 1;
        g[n].geometry.triangles.vertexData.deviceAddress = s->pos.at + (VkDeviceAddress)a * 36; g[n].geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
        count[n++] = k;
    }
    if (!rt_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, n, g, count, 0, &s->as, &s->store, &s->scratch, V.f->up)) { R.can = 0; return; }
    rt_wait(V.f->up, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    {
        VkAccelerationStructureDeviceAddressInfoKHR ai = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        ai.accelerationStructure = s->as; s->at = vkGetAccelerationStructureDeviceAddressKHR(V.dev, &ai);
    }
    if (!id) R.track = 1;
    rtscene_free(m);
}
void vk_rt_scene(const RtScene *s) { R.now = *s; }

/* this frame's world: the track, and the cars where they are. Outside of a pass. */
static int rt_world(void) {
    RtFrame *f = &R.fr[V.f - V.fr];
    VkAccelerationStructureInstanceKHR *in;
    VkAccelerationStructureGeometryKHR g;
    uint32_t n = 0, i;
    int k;
    if (!R.can || !R.now.track || !R.track || !R.shape[0].as) return 0;
    if (R.serial == V.serial) return R.built;
    R.serial = V.serial; R.built = 0;
    if (!f->inst.buf && (!rt_buf(&f->inst, sizeof *in * (RT_CARS + 1), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1) || !rt_buf(&f->lights, 16 + sizeof(RtLight) * RT_LIGHTS, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 1))) { R.can = 0; return 0; }
    in = (VkAccelerationStructureInstanceKHR *)f->inst.ptr;
    for (k = -1; k < R.now.ncar; k++) {
        const int id = k < 0 ? 0 : R.now.car[k].mesh;
        VkAccelerationStructureInstanceKHR x;
        if (id < 0 || id >= 256 || !R.shape[id].as) continue;
        memset(&x, 0, sizeof x);
        if (k < 0) x.transform.matrix[0][0] = x.transform.matrix[1][1] = x.transform.matrix[2][2] = 1; else memcpy(x.transform.matrix, R.now.car[k].m, 48);
        x.instanceCustomIndex = (uint32_t)(k + 1); x.mask = k < 0 ? 1 : 2; x.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR; x.accelerationStructureReference = R.shape[id].at;
        in[n++] = x;
    }
    memset(&g, 0, sizeof g);
    g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR; g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    g.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR; g.geometry.instances.data.deviceAddress = f->inst.at;
    if (!rt_as(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, 1, &g, &n, RT_CARS + 1, &f->as, &f->store, &f->scratch, V.f->cb)) { R.can = 0; return 0; }
    rt_wait(V.f->cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    ((uint32_t *)f->lights.ptr)[0] = (uint32_t)R.now.nlight; ((uint32_t *)f->lights.ptr)[1] = R.holes;
    memcpy(f->lights.ptr + 16, R.now.light, sizeof(RtLight) * (size_t)R.now.nlight);
    if (!f->bound) {
        VkWriteDescriptorSetAccelerationStructureKHR wa = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        VkWriteDescriptorSet w[4];
        VkDescriptorBufferInfo bi[3];
        memset(w, 0, sizeof w); memset(bi, 0, sizeof bi);
        wa.accelerationStructureCount = 1; wa.pAccelerationStructures = &f->as;
        bi[0].buffer = R.attr.buf; bi[1].buffer = R.mask.buf; bi[2].buffer = f->lights.buf;
        for (i = 0; i < 4; i++) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = f->set; w[i].dstBinding = i; w[i].descriptorCount = 1;
            w[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            if (i) { bi[i - 1].range = VK_WHOLE_SIZE; w[i].pBufferInfo = &bi[i - 1]; } else w[i].pNext = &wa;
        }
        vkUpdateDescriptorSets(V.dev, 4, w, 0, NULL);
        f->bound = 1;
    }
    return R.built = 1;
}

static int rt_make(void) {
    VkDescriptorSetLayoutBinding b[4];
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout l[2], ls[FRAMES];
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PostPush)};
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, FRAMES}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * FRAMES}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2}};
    VkDescriptorPoolCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorSet set[FRAMES];
    VkDescriptorPool pool;
    int i;
    memset(b, 0, sizeof b);
    for (i = 0; i < 4; i++) { b[i].binding = (uint32_t)i; b[i].descriptorCount = 1; b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT; b[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR; }
    li.bindingCount = 4; li.pBindings = b;
    if (!good(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &R.dsl), "ray tracing")) return 0;
    l[0] = V.dsl; l[1] = R.dsl; pi.setLayoutCount = 2; pi.pSetLayouts = l; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &pr;
    if (!good(vkCreatePipelineLayout(V.dev, &pi, NULL, &R.pl), "ray tracing")) return 0;
    if (V.main.ms) { mi.codeSize = sizeof spv_light_ms_frag; mi.pCode = spv_light_ms_frag; } else { mi.codeSize = sizeof spv_light_frag; mi.pCode = spv_light_frag; }
    if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &R.light_fs), "ray tracing")) return 0;
    mi.codeSize = sizeof spv_lit_frag; mi.pCode = spv_lit_frag;
    if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &R.lit_fs), "ray tracing")) return 0;
    if (V.main.ms) { mi.codeSize = sizeof spv_even_ms_frag; mi.pCode = spv_even_ms_frag; } else { mi.codeSize = sizeof spv_even_frag; mi.pCode = spv_even_frag; }
    if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &R.even_fs), "ray tracing")) return 0;
    {   /* light.frag's layout is its own */
        VkPipelineLayout was = V.post_pl;
        int ok;
        V.post_pl = R.pl; ok = post_pipe(&R.light, R.light_fs, 0, 0, 0, V.glow_pass[0], VK_SAMPLE_COUNT_1_BIT, 0, 0); V.post_pl = was;
        if (!ok || !post_pipe(&R.smooth, R.even_fs, 0, 0, 0, V.glow_pass[0], VK_SAMPLE_COUNT_1_BIT, 0, 0) || !post_pipe(&R.lit, R.lit_fs, 0, 0, 0, V.pass[1][0], V.samples, 0, 1)) return 0;
    }
    di.maxSets = FRAMES + 2; di.poolSizeCount = 3; di.pPoolSizes = ps;
    if (!good(vkCreateDescriptorPool(V.dev, &di, NULL, &pool), "ray tracing")) return 0;
    for (i = 0; i < FRAMES; i++) ls[i] = R.dsl;
    ai.descriptorPool = pool; ai.descriptorSetCount = FRAMES; ai.pSetLayouts = ls;
    if (!good(vkAllocateDescriptorSets(V.dev, &ai, set), "ray tracing")) return 0;
    for (i = 0; i < FRAMES; i++) R.fr[i].set = set[i];
    return glow_make(&R.lt[0], pool, V.W, V.H) && glow_make(&R.lt[1], pool, V.W, V.H);
}

static void rt_step(VkPipeline p, VkPipelineLayout pl, const Glow *to, const VkDescriptorSet *set, uint32_t n, const PostPush *u) {
    VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    VkViewport vp = {0, 0, (float)to->w, (float)to->h, 0, 1};
    VkRect2D sc = {{0, 0}, {to->w, to->h}};
    bi.renderPass = V.glow_pass[0]; bi.framebuffer = to->fb; bi.renderArea = sc;
    vkCmdBeginRenderPass(V.f->cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdSetViewport(V.f->cb, 0, 1, &vp); vkCmdSetScissor(V.f->cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, n, set, 0, NULL);
    vkCmdPushConstants(V.f->cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *u, u);
    vkCmdDraw(V.f->cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(V.f->cb);
}

/* lights the scene in V.scene. u: its place and the viewer */
static int rt_light(const PostPush *u) {
    PostPush v = *u;
    VkDescriptorSet set[3];
    const float day = V.light[0] * 0.3f + V.light[1] * 0.59f + V.light[2] * 0.11f;
    int i;
    pass_end();
    if (!rt_world()) return 0;
    for (i = 0; i < 3; i++) v.sun[i] = R.now.sun[i];
    v.sun[3] = R.now.rain ? 0 : SDL_clamp((day - 0.20f) / 0.15f, 0.0f, 1.0f);        /* no sun at night or behind clouds */
    main_to_picture();
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_SRC, L_TEX);
    turn(V.f->cb, V.main.depth.img, depth_aspect(), 0, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    set[0] = V.depth_set; set[1] = R.fr[V.f - V.fr].set;
    rt_step(R.light, R.pl, &R.lt[0], set, 2, &v);
    for (i = 0; i < 3; i++) v.sun[i] = V.light[i];
    set[0] = R.lt[0].set; set[1] = V.depth_set;
    for (i = 0; i < 3; i++) { v.look = (float)(1 << i); set[0] = R.lt[i & 1].set; rt_step(R.smooth, V.post_pl, &R.lt[!(i & 1)], set, 2, &v); }
    turn(V.f->cb, V.main.depth.img, depth_aspect(), 0, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    set[0] = R.lt[1].set; set[1] = V.picture_set;
    over(R.lit, set, 2, &v);
    pass_end();
    turn(V.f->cb, V.picture.img, COLOR, 0, 1, L_TEX, L_SRC);
    return 1;
}

/* ---- the car in the menu ------------------------------------------------------------- */
/* The game draws it in one go, upside down for the floor (paler) and then as it is, and then what it mirrors, added.
 * Its corners are on the screen; the menu's camera never moves: 320 dots for one metre at a distance of one, tilted
 * down by 25 degrees. So the car's shape is known again from them, and nothing else is needed. */
#define SHOW_TRIS 4096
typedef struct ShowVertex { float x, y, z, rhw; uint32_t col; float u, v, n[3]; } ShowVertex;
typedef struct ShowPush { float area[4], floor[4], mid[4]; } ShowPush;
static const float SHOW_UP[3] = {0.0f, 0.90631f, -0.42262f};

static int show_make(void) {
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ShowPush)};
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, FRAMES};
    VkDescriptorPoolCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    VkDescriptorSetLayout l[2];
    VkDescriptorPool pool;
    int i, large;
    li.bindingCount = 1; li.pBindings = &b;
    if (!good(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &R.show_dsl), "ray tracing")) return 0;
    l[0] = V.dsl; l[1] = R.show_dsl; pi.setLayoutCount = 2; pi.pSetLayouts = l; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &pr;
    if (!good(vkCreatePipelineLayout(V.dev, &pi, NULL, &R.show_pl), "ray tracing")) return 0;
    mi.codeSize = sizeof spv_show_vert; mi.pCode = spv_show_vert; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &R.show_vs), "ray tracing")) return 0;
    mi.codeSize = sizeof spv_show_frag; mi.pCode = spv_show_frag; if (!good(vkCreateShaderModule(V.dev, &mi, NULL, &R.show_fs), "ray tracing")) return 0;
    di.maxSets = FRAMES; di.poolSizeCount = 1; di.pPoolSizes = &ps;
    if (!good(vkCreateDescriptorPool(V.dev, &di, NULL, &pool), "ray tracing")) return 0;
    ai.descriptorPool = pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &R.show_dsl;
    for (i = 0; i < FRAMES; i++) if (!good(vkAllocateDescriptorSets(V.dev, &ai, &R.show[i].set), "ray tracing")) return 0;
    for (large = 0; large < 2; large++) for (i = 0; i < 3; i++) {
        const int32_t what = i;
        const VkSpecializationMapEntry me = {0, 0, 4};
        const VkSpecializationInfo sp = {1, &me, 4, &what};
        VkPipelineShaderStageCreateInfo st[2];
        const VkVertexInputBindingDescription vb = {0, sizeof(ShowVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription va[4] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ShowVertex, col)}, {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ShowVertex, u)}, {3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ShowVertex, n)}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState ba;
        VkPipelineColorBlendStateCreateInfo bs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        const VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        memset(st, 0, sizeof st); memset(&ba, 0, sizeof ba);
        st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = R.show_vs; st[0].pName = "main";
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = R.show_fs; st[1].pName = "main"; st[1].pSpecializationInfo = &sp;
        vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &vb; vi.vertexAttributeDescriptionCount = 4; vi.pVertexAttributeDescriptions = va;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; vp.viewportCount = vp.scissorCount = 1;
        rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f; ms.rasterizationSamples = large ? V.samples : VK_SAMPLE_COUNT_1_BIT;
        ds.depthTestEnable = i ? VK_TRUE : VK_FALSE; ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        ba.blendEnable = VK_TRUE; ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE; ba.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA; ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO; ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE; ba.colorWriteMask = 7;
        bs.attachmentCount = 1; bs.pAttachments = &ba; dn.dynamicStateCount = 2; dn.pDynamicStates = dy;
        ci.stageCount = 2; ci.pStages = st; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia; ci.pViewportState = &vp; ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms; ci.pDepthStencilState = &ds; ci.pColorBlendState = &bs; ci.pDynamicState = &dn; ci.layout = R.show_pl; ci.renderPass = V.pass[large][0];
        if (!good(vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &R.show_pipe[large][i]), "ray tracing")) return 0;
    }
    return 1;
}

static void show_place(const GfxVertex *v, float *p) {
    const float w = 1.0f / v->rhw;
    p[0] = (v->x - (float)V.small.w * 0.5f) / ((float)V.small.w * 0.5f) * w; p[1] = -(v->y - (float)V.small.h * 0.5f) / ((float)V.small.w * 0.5f) * w; p[2] = w;
}

/* the car's triangles of a draw, those of the brightest alpha, with smooth normals: how many corners */
static uint32_t show_take(const GfxVertex *v, uint32_t n, ShowVertex *o, float (*pos)[3]) {
    static float fn[SHOW_TRIS][3];
    static int head[1024], next[SHOW_TRIS * 3];
    uint32_t i, k, m = 0, most = 0;
    for (i = 0; i < n; i++) most = SDL_max(most, v[i].color >> 24);
    for (i = 0; i + 2 < n && m + 3 <= SHOW_TRIS * 3; i += 3) {
        float a[3], b[3], *f = fn[m / 3], l;
        if (v[i].color >> 24 != most || !(v[i].rhw > 0) || !(v[i + 1].rhw > 0) || !(v[i + 2].rhw > 0)) continue;
        for (k = 0; k < 3; k++) {
            ShowVertex *q = &o[m + k];
            q->x = v[i + k].x; q->y = v[i + k].y; q->z = v[i + k].z; q->rhw = v[i + k].rhw; q->col = v[i + k].color; q->u = v[i + k].u; q->v = v[i + k].v;
            show_place(&v[i + k], pos[m + k]);
        }
        for (k = 0; k < 3; k++) { a[k] = pos[m + 1][k] - pos[m][k]; b[k] = pos[m + 2][k] - pos[m][k]; }
        f[0] = a[1] * b[2] - a[2] * b[1]; f[1] = a[2] * b[0] - a[0] * b[2]; f[2] = a[0] * b[1] - a[1] * b[0];
        l = f[0] * pos[m][0] + f[1] * pos[m][1] + f[2] * pos[m][2];          /* towards the viewer: the game draws only those */
        if (l > 0) for (k = 0; k < 3; k++) f[k] = -f[k];
        m += 3;
    }
    for (i = 0; i < 1024; i++) head[i] = -1;
#define CELL(p) (((uint32_t)(int)floorf((p)[0] * 50.0f + 0.5f) * 73856093u ^ (uint32_t)(int)floorf((p)[1] * 50.0f + 0.5f) * 19349663u ^ (uint32_t)(int)floorf((p)[2] * 50.0f + 0.5f) * 83492791u) & 1023)
    for (i = 0; i < m; i++) { const uint32_t h = CELL(pos[i]); next[i] = head[h]; head[h] = (int)i; }
    for (i = 0; i < m; i++) {
        const float *f = fn[i / 3], lf = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]) + 1e-12f;
        float s[3] = {f[0], f[1], f[2]}, l;
        int j;
        for (j = head[CELL(pos[i])]; j >= 0; j = next[j]) {
            const float *g = fn[j / 3], lg = sqrtf(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]) + 1e-12f;
            if ((uint32_t)j / 3 == i / 3 || fabsf(pos[i][0] - pos[j][0]) + fabsf(pos[i][1] - pos[j][1]) + fabsf(pos[i][2] - pos[j][2]) > 0.006f || (f[0] * g[0] + f[1] * g[1] + f[2] * g[2]) / (lf * lg) < 0.72f) continue;
            for (k = 0; k < 3; k++) s[k] += g[k];
        }
        l = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]) + 1e-12f;
        for (k = 0; k < 3; k++) o[i].n[k] = s[k] / l;
    }
    return m;
}

static int show_build(const float (*pos)[3], uint32_t n) {
    const int k = (int)(V.f - V.fr);
    VkAccelerationStructureGeometryKHR g;
    VkAccelerationStructureInstanceKHR x;
    uint32_t tri = n / 3, one = 1;
    const int first = !R.show[k].as;
    if (!R.show[k].inst.buf && (!rt_buf(&R.show[k].inst, sizeof x, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1) || !rt_buf(&R.show[k].car.pos, SHOW_TRIS * 36, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1))) return 0;
    memcpy(R.show[k].car.pos.ptr, pos, (size_t)n * 12);
    memset(&g, 0, sizeof g);
    g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR; g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    g.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR; g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT; g.geometry.triangles.vertexStride = 12;
    g.geometry.triangles.maxVertex = SHOW_TRIS * 3 - 1; g.geometry.triangles.vertexData.deviceAddress = R.show[k].car.pos.at; g.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    if (!rt_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, 1, &g, &tri, SHOW_TRIS, &R.show[k].car.as, &R.show[k].car.store, &R.show[k].car.scratch, V.f->cb)) return 0;
    rt_wait(V.f->cb, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    {
        VkAccelerationStructureDeviceAddressInfoKHR ai = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        ai.accelerationStructure = R.show[k].car.as;
        memset(&x, 0, sizeof x);
        x.transform.matrix[0][0] = x.transform.matrix[1][1] = x.transform.matrix[2][2] = 1; x.mask = 0xFF; x.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        x.accelerationStructureReference = vkGetAccelerationStructureDeviceAddressKHR(V.dev, &ai);
        memcpy(R.show[k].inst.ptr, &x, sizeof x);
    }
    memset(&g, 0, sizeof g);
    g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR; g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    g.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR; g.geometry.instances.data.deviceAddress = R.show[k].inst.at;
    if (!rt_as(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, 1, &g, &one, 1, &R.show[k].as, &R.show[k].store, &R.show[k].scratch, V.f->cb)) return 0;
    rt_wait(V.f->cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    if (first) {
        VkWriteDescriptorSetAccelerationStructureKHR wa = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wa.accelerationStructureCount = 1; wa.pAccelerationStructures = &R.show[k].as;
        w.pNext = &wa; w.dstSet = R.show[k].set; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    }
    return 1;
}

static void show_draw(int what, const GfxState *s, Tex *t, const ShowVertex *v, uint32_t n) {
    ShowPush u;
    VkDescriptorSet set[2];
    VkBuffer buf;
    VkDeviceSize at;
    int i;
    ShowVertex *to;
    const float kx = V.large ? (float)V.dw / (float)V.small.w : 1.0f, ky = V.large ? (float)V.dh / (float)V.small.h : 1.0f;
    to = (ShowVertex *)room((VkDeviceSize)n * sizeof *v, &buf, &at);
    memcpy(to, v, n * sizeof *v);
    if (V.large) for (i = 0; i < (int)n; i++) { to[i].x = (float)V.dx + v[i].x * kx; to[i].y = (float)V.dy + v[i].y * ky; }
    pass_begin();
    u.area[0] = (float)V.small.w; u.area[1] = (float)V.small.h; u.area[2] = u.area[3] = (float)V.small.w * 0.5f;
    if (V.large) { u.area[0] = (float)V.W; u.area[1] = (float)V.H; u.area[3] = (float)V.dw * 0.5f; u.area[2] = (float)V.dx + u.area[3]; }     /* it is in the middle from top to bottom */
    for (i = 0; i < 3; i++) { u.floor[i] = SHOW_UP[i]; u.mid[i] = R.show_mid[i]; }
    u.floor[3] = R.show_floor; u.mid[3] = (float)what;
    if (t) t->used = V.serial; else t = &V.white;
    set[0] = tex_set(t, s); set[1] = R.show[V.f - V.fr].set;
    vkCmdBindPipeline(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, R.show_pipe[V.large][what]);
    vkCmdBindDescriptorSets(V.f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, R.show_pl, 0, 2, set, 0, NULL);
    vkCmdBindVertexBuffers(V.f->cb, 0, 1, &buf, &at);
    vkCmdPushConstants(V.f->cb, R.show_pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof u, &u);
    vkCmdDraw(V.f->cb, n, 1, 0, 0);
    V.cur_pipe = VK_NULL_HANDLE; V.cur_set = VK_NULL_HANDLE; V.cur_buf = VK_NULL_HANDLE; V.push_ok = 0;
}

/* a draw of the menu: 1 when it was the car, which is then drawn */
static int show_car(const GfxState *s, int prim, const GfxVertex *v, uint32_t n, Tex *t) {
    static ShowVertex car[SHOW_TRIS * 3];
    static float pos[SHOW_TRIS * 3][3];
    static GfxVertex part[2][SHOW_TRIS * 3];
    uint32_t i, k, m, a = 0, b = 0, most = 0, least = 255;
    if (!R.can || !(V.is_small || V.large) || prim != GFX_TRIS || !s->depth_test || !s->blend || n < 150 || n > SHOW_TRIS * 3) return 0;
    if (s->blend_fn == GFX_BLEND_ADD ? !R.show_ok || R.show_serial != V.serial : s->blend_fn != GFX_BLEND_ALPHA || n < 600) return 0;
    for (i = 0; i < n; i++) { most = SDL_max(most, v[i].color >> 24); least = SDL_min(least, v[i].color >> 24); }
    if (most == least) return 0;         /* no mirror image: another screen, whose camera is not known */
    for (i = 0; i + 2 < n; i += 3) {     /* the mirror image first */
        const int c = v[i].color >> 24 == most;
        memcpy(part[c] + (c ? b : a), v + i, 3 * sizeof *v);
        if (c) b += 3; else a += 3;
    }
    if (s->blend_fn == GFX_BLEND_ADD) {
        if (a) draw_to(s, prim, part[0], a, t);
        m = show_take(part[1], b, car, pos);
        if (m) show_draw(2, s, t, car, m);
        return 1;
    }
    m = show_take(part[1], b, car, pos);
    if (m < 300) return 0;
    for (k = 0; k < 3; k++) {
        float lo = 1e9f, hi = -1e9f;
        for (i = 0; i < m; i++) { lo = SDL_min(lo, pos[i][k]); hi = SDL_max(hi, pos[i][k]); }
        R.show_mid[k] = (lo + hi) * 0.5f;
    }
    R.show_floor = 1e9f;
    for (i = 0; i < m; i++) R.show_floor = SDL_min(R.show_floor, pos[i][0] * SHOW_UP[0] + pos[i][1] * SHOW_UP[1] + pos[i][2] * SHOW_UP[2]);
    if (a) draw_to(s, prim, part[0], a, t);
    pass_end();
    R.show_serial = V.serial;
    if (!V.large && !(R.show_ok = show_build((const float (*)[3])pos, m))) { R.can = 0; draw_to(s, prim, part[1], b, t); return 1; }
    {
        ShowVertex q[6];
        const float w = (float)V.small.w, h = (float)V.small.h;
        memset(q, 0, sizeof q);
        for (i = 0; i < 6; i++) { q[i].x = i == 1 || i == 2 || i == 4 ? w : 0; q[i].y = i == 2 || i == 4 || i == 5 ? h : 0; q[i].rhw = 1; }
        show_draw(0, s, NULL, q, 6);
    }
    draw_to(s, prim, part[1], b, t);
    show_draw(1, s, t, car, m);
    return 1;
}
