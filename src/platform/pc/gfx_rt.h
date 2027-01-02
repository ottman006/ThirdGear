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

static int rt_as(VkAccelerationStructureTypeKHR type, uint32_t ngeo, const VkAccelerationStructureGeometryKHR *g, const uint32_t *count, VkAccelerationStructureKHR *as, RtBuf *store, RtBuf *scratch, VkCommandBuffer cb) {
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
        for (i = 0; i < ngeo; i++) most[i] = type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR ? RT_CARS + 1 : count[i];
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
    if (!rt_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, n, g, count, &s->as, &s->store, &s->scratch, V.f->up)) { R.can = 0; return; }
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
    if (!rt_as(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, 1, &g, &n, &f->as, &f->store, &f->scratch, V.f->cb)) { R.can = 0; return 0; }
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
