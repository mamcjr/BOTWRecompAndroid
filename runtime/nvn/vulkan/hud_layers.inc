// The LSFG input is the clean composite. Each generated scene receives the original HUD draws and final conversion
// in the submission that recorded the corresponding game draw, while its descriptors and buffers are still live.
static const uint64_t hud_scene_vertex = 0xc0fd18c638a4dc1eull;
static const uint64_t hud_final_vertex = 0x8add2a357e13b02bull;
static uint64_t hud_host_visible_store;
static struct {
    HudLayerState policy;
    uint64_t frame;
    bool frame_valid;
    const NvnTexture *scene, *output;
    VkImage scene_image, output_image;
    uint32_t width, height;
    const TexBackend *output_backend;
    TexBackend *intermediate[LSFG_MAX_GENERATIONS], *generated[LSFG_MAX_GENERATIONS];
    VkImageView srgb[LSFG_MAX_GENERATIONS];
    int count;
    uint64_t hold;
} hud;

static void hud_frame_begin(void) {
    uint64_t frame = renderer_present_count();
    if (hud.frame_valid && hud.frame == frame) return;
    memset(&hud, 0, sizeof hud);
    hud.frame = frame;
    hud.frame_valid = true;
    hud_frame_enabled = vk_fg_hud_enabled(frame);
}

static void hud_capture_reset(void) {
    memset(&hud, 0, sizeof hud);
    hud_host_visible_store = 0;
    hud_unmapped_store_seq = 0;
    hud_frame_enabled = false;
    vk_fg_hud_reset();
}

static bool hud_capture_tracking(void) {
    return hud_frame_enabled &&
           (hud.policy.phase == HUD_LAYER_COLLECTING || hud.policy.phase == HUD_LAYER_READY);
}

void vk_hud_invalidate_frame(void) {
    if (hud.frame_valid) hud_layer_invalidate(&hud.policy, hud.policy.target);
}

static void hud_invalidate_target(NvnTexture *t) {
    if (!t || !hud_capture_tracking()) return;
    TexBackend *b = t->backend;
    if (hud.policy.phase == HUD_LAYER_COLLECTING &&
        (t == hud.scene || (b && b->image && b->image == hud.scene_image))) vk_hud_invalidate_frame();
    if (hud.policy.phase == HUD_LAYER_READY &&
        (t == hud.output || (b && b->image && b->image == hud.output_image))) vk_hud_invalidate_frame();
}

static void hud_note_image_writes(ShaderInfo *shader, int stage) {
    if (!hud_capture_tracking()) return;
    for (int i = 0; i < shader->ntex; i++) {
        if (!shader->tex[i].is_image) continue;
        NvnTexture *texture = shader_texture_object(stage, &shader->tex[i]);
        if (texture) hud_invalidate_target(texture);
        else vk_hud_invalidate_frame();
    }
}

static bool hud_single_image(const TexBackend *b) {
    return b && b->image && b->base_type == VK_IMAGE_VIEW_TYPE_2D && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           b->layers == 1 && b->levels == 1 && b->samples == 1 && b->depth == 1 && !b->skip;
}

static bool hud_full_target(const TexBackend *b) {
    return ss.vp.x == 0 && ss.vp.y == (float)b->height && ss.vp.width == (float)b->width &&
           ss.vp.height == -(float)b->height && ss.sc.offset.x == 0 && ss.sc.offset.y == 0 &&
           ss.sc.extent.width == b->width && ss.sc.extent.height == b->height;
}

static bool hud_replayable(const Prog *pr, const Pipe *pp) {
    return pp->k.ncolor == 1 && pp->k.samples == VK_SAMPLE_COUNT_1_BIT &&
           pp->k.depth == VK_FORMAT_UNDEFINED && pp->k.stencil == VK_FORMAT_UNDEFINED &&
           !ss.dt && !ss.dw && !ss.sten && !nfeedback && !ninplace &&
           !botw_hud_stage_may_store(pr->vi->uses_gmem, pr->vi->uses_gmem_map, pr->vi->uses_gmem_store) &&
           !botw_hud_stage_may_store(pr->fi->uses_gmem, pr->fi->uses_gmem_map, pr->fi->uses_gmem_store);
}

static bool hud_samples_target(ShaderInfo *si, int stage, const NvnTexture *t, VkImage image) {
    for (int i = 0; i < si->ntex; i++) {
        ShaderTexture *texture = &si->tex[i];
        if (texture->is_image) return true;
        NvnTexture *sample = shader_texture_object(stage, texture);
        if (sample && naliases) sample = alias_read(sample);
        TexBackend *b = sample ? sample->backend : NULL;
        if (sample == t || (b && b->image && b->image == image)) return true;
    }
    return false;
}

// Vulkan may bind the imported heap even when the device-local vertex cache rejects a GPU-written page.
static bool hud_range_pages(uint64_t addr, uint64_t bytes) {
    return addr >= HEAP_BASE && addr - HEAP_BASE < gmem_size && bytes <= gmem_size - (addr - HEAP_BASE) &&
           vc_gpu_pages_init() && botw_hud_cpu_pages(vc_page_gpu, HEAP_MAX / VC_PAGE, VC_PAGE, addr - HEAP_BASE, bytes,
                                                    hud_heap_coherent, 0, 0);
}

static uint64_t hud_last_heap_store(void) {
    uint64_t store = vk_last_gmem_store_seq();
    return store > hud_unmapped_store_seq ? store : hud_unmapped_store_seq;
}

static bool hud_cpu_range(uint64_t addr, uint64_t bytes) {
    return hud_last_heap_store() <= hud_host_visible_store && hud_range_pages(addr, bytes);
}

static bool hud_geometry_layout(const Prog *pr, bool final) {
    if (pr->vi->attr_mask != (final ? 1u : 3u) || pr->vi->uses_gmem || pr->fi->uses_discard ||
        !pr->vkey.depth_minus_one || pr->vkey.flip_x || pr->vkey.flip_y || !pr->code[0] ||
        st.nattrib < (final ? 1 : 2) || st.attrib[0] != 0x22 || (!final && st.attrib[1] != (24u << 13 | 0x16u)) ||
        st.nstream < 1 || st.stream[0][0] != 32 || st.stream[0][1] || (pr->vi->cbwin_mask & (1u << 3))) return false;
    uint64_t vs = hmix(1469598103934665603ull, (const void *)(uintptr_t)(pr->code[0] + 0x30), 0x200);
    return vs == (final ? hud_final_vertex : hud_scene_vertex);
}

static bool hud_prepare_geometry(const Prog *pr, const CmdRec *r, bool indexed) {
    extern bool framepace_in_menu(void);
    bool final = g_cur_fs_hash == hud_final_shader;
    if ((!final && g_cur_fs_hash != hud_scene_shader) || g_debug_frame || !gmem_buf || !hud_heap_coherent ||
        !indexed || r->x[0] != 4 || (r->x[1] != 1 && r->x[1] != 2) || r->x[2] != (final ? 6 : 3) ||
        r->x[4] || r->x[5] || r->x[6] > 1 || st.prim_restart || st.rt.ncolor != 1 || st.rt.depth ||
        !st.rt.color[0] || botw_hud_stage_may_store(pr->fi->uses_gmem, pr->fi->uses_gmem_map, pr->fi->uses_gmem_store) ||
        framepace_in_menu()) return false;
    NvnTexture *target = st.rt.color[0];
    TexBackend *b = target->backend;
    if (!hud_single_image(b) || vk_texture_scale_group(target) != RS_OUT ||
        b->format != (final ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_A2B10G10R10_UNORM_PACK32) ||
        (final ? hud.policy.phase != HUD_LAYER_COLLECTING || b->width != hud.width || b->height != hud.height
               : hud.policy.phase != HUD_LAYER_NONE) ||
        !hud_geometry_layout(pr, final)) return false;
    uint64_t isz = r->x[1] == 1 ? 2 : 4;
    if (r->x[3] % isz || st.vbuf[0].size != (final ? 128 : 96) ||
        !hud_range_pages(st.vbuf[0].addr, st.vbuf[0].size) || !hud_range_pages(r->x[3], r->x[2] * isz)) return false;

    uint64_t store = hud_last_heap_store();
    if (store <= hud_host_visible_store) return true;
    // Storage shaders can address outside their declared buffers. Publish all earlier writes to the coherent
    // host mapping before capturing the exact CPU inputs. Do this before recording the original draw's bindings.
    vk_end_pass();
    VkMemoryBarrier2 barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo dependency = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
        .pMemoryBarriers = &barrier};
    vkCmdPipelineBarrier2(vk_cmd(), &dependency);
    uint64_t seq = vk_pending_seq();
    renderer_submit();

    const uint64_t budget_ns = 20000000ull;
    uint64_t start = SDL_GetTicksNS();
    bool done;
    if (seq_thread_on()) done = seq_wait_done_for(seq, budget_ns);
    else {
        VkSemaphoreWaitInfo wait = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
            .pSemaphores = &g_vk.timeline, .pValues = &seq};
        done = vkWaitSemaphores(g_vk.dev, &wait, budget_ns) == VK_SUCCESS;
    }
    uint64_t elapsed = SDL_GetTicksNS() - start;
    if (hud.frame % 120 == 119 || !done) {
        static unsigned timeouts;
        if (done || timeouts++ < 8)
            LOG("[lsfg-hud] geometry sync frame %llu %s: %.2f ms, store %llu, barrier %llu\n",
                (unsigned long long)hud.frame, final ? "output" : "scene", elapsed / 1e6,
                (unsigned long long)store, (unsigned long long)seq);
    }
    // A renderer-provided staging span can independently meet the coverage checks. Keep a failed wait latched
    // through both boundaries so such a span cannot make the original frame eligible again.
    return botw_hud_geometry_sync_result(&hud.policy, &hud_host_visible_store, store, done);
}

static const float *hud_cb3_snapshot(const VkDescriptorBufferInfo *binding, uint64_t bytes) {
    if (!binding->buffer || binding->range < bytes) return NULL;
    for (int i = 0; i < nchunks; i++) {
        const Chunk *chunk = &chunks[i];
        if (chunk->buf == binding->buffer && chunk->ptr && binding->offset <= chunk->used &&
            bytes <= chunk->used - binding->offset) return (const void *)(chunk->ptr + binding->offset);
    }
    return NULL;
}

static bool hud_fullscreen_geometry(const Prog *pr, const Pipe *pp, const HudGeometry *draw, bool final) {
    unsigned count = final ? 6 : 3;
    if (!draw->indexed || !draw->indices || draw->count != count || draw->instances != 1 || draw->first ||
        draw->base_vertex || draw->base_instance || st.prim_restart || ss.topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
        ss.cull != (final ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE) || !pp->k.poly_fill ||
        !hud_geometry_layout(pr, final)) return false;

    uint64_t position_bytes = final ? 128 : 96;
    const uint8_t *positions = draw->positions;
    if (!positions || draw->position_bytes < position_bytes) return false;
    const float *cb3 = hud_cb3_snapshot(&draw->vertex_cb3, final ? 80 : 88);
    if (!cb3) return false;

    unsigned index_size = draw->index_type == VK_INDEX_TYPE_UINT16 ? 2 : draw->index_type == VK_INDEX_TYPE_UINT32 ? 4 : 0;
    unsigned indices[6];
    if (!botw_hud_snapshot_indices(draw->indices, index_size, count, final ? 4 : 3, indices)) return false;
    float vertices[4][3] = {0};
    for (unsigned i = 0; i < (final ? 4u : 3u); i++) memcpy(vertices[i], positions + 32 * i, sizeof vertices[i]);

    // These shader variants use CB3 for clip-space z (scene) and for all four clip coordinates (final).
    if (!final) return cb3[21] >= -1 && cb3[21] <= 1 && botw_hud_scene_triangle(vertices, indices);
    static const float matrix[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, -1, 0, 0, 0, 1};
    for (unsigned i = 0; i < 16; i++) if (cb3[4 + i] != matrix[i]) return false;
    // Vulkan's negative-height viewport and framebuffer winding convention cancel each other's sign reversal.
    return botw_hud_final_quad(vertices, indices, ss.ff == VK_FRONT_FACE_COUNTER_CLOCKWISE);
}

typedef struct {
    __typeof__(ss) state;
    const VkDynVi *vi;
    uint32_t streams, count, instances, first, base_instance;
    int32_t base_vertex;
    bool indexed;
} HudDraw;

static bool hud_replay(VkCommandBuffer cb, TexBackend *dst, VkImageView view, VkFormat format, VkAttachmentLoadOp load,
                       const HudDraw *draw, VkDescriptorSet fragment) {
    if (!view) return false;
    vk_full_barrier(cb);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = load, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, {dst->width, dst->height}}, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &ca};
    if (!vk_begin_rendering(cb, &ri, &format, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT)) return false;

    const __typeof__(ss) *s = &draw->state;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->pipe);
    if (g_vk.dyn_vi)
        vkCmdSetVertexInputEXT(cb, draw->vi->nb, draw->vi->nb ? draw->vi->vb : NULL,
                              draw->vi->na, draw->vi->na ? draw->vi->va : NULL);
    if (g_vk.eds) {
        vkCmdSetDepthTestEnable(cb, s->dt);
        vkCmdSetDepthWriteEnable(cb, s->dw);
        vkCmdSetDepthCompareOp(cb, s->dop);
        vkCmdSetStencilTestEnable(cb, s->sten);
        vkCmdSetCullMode(cb, s->cull);
        vkCmdSetFrontFace(cb, s->ff);
        vkCmdSetPrimitiveTopology(cb, s->topo);
    }
    if (g_vk.eds2) {
        vkCmdSetPrimitiveRestartEnable(cb, s->pre);
        vkCmdSetDepthBiasEnable(cb, s->dbe);
    }
    vkCmdSetDepthBias(cb, s->db[1], s->db[2], s->db[0]);
    vkCmdSetBlendConstants(cb, s->bc);
    vkCmdSetViewport(cb, 0, 1, &s->vp);
    vkCmdSetScissor(cb, 0, 1, &s->sc);
    VkDescriptorSet sets[2] = {s->sets[0], fragment ? fragment : s->sets[1]};
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->layout, 0, 2, sets, s->ndyn, s->dyn);
    for (uint32_t i = 0; i < 17; i++) if (draw->streams & (1u << i))
        vkCmdBindVertexBuffers(cb, i, 1, &s->vb[i], &s->vo[i]);
    if (draw->indexed) {
        vkCmdBindIndexBuffer(cb, s->ib, s->io, s->it);
        vkCmdDrawIndexed(cb, draw->count, draw->instances, 0, draw->base_vertex, draw->base_instance);
    } else {
        vkCmdDraw(cb, draw->count, draw->instances, draw->first, draw->base_instance);
    }
    vk_end_rendering(cb);
    ss_forget();
    return true;
}

static void hud_start_scene(NvnTexture *target, TexBackend *b) {
    if (hud.policy.phase != HUD_LAYER_NONE) {
        vk_hud_invalidate_frame();
        return;
    }
    vk_end_pass();
    hud.scene = target;
    hud.scene_image = b->image;
    hud.width = b->width;
    hud.height = b->height;
    hud_layer_scene(&hud.policy, hud.frame, (uint64_t)(uintptr_t)target);
    TexBackend *encoded = post_image(HUD_ENCODED, b->width, b->height, VK_FORMAT_R8G8B8A8_UNORM);
    const float pc[8] = {0};
    VkImageView original = post_view(b);
    if (!encoded || !post_pass(vk_cmd(), "hud_encode.frag", &original, 1, encoded, pc, false, true)) {
        vk_hud_invalidate_frame();
        return;
    }
    hud.count = vk_fg_hud_prepare(encoded, hud.generated, hud.srgb, &hud.hold);
    for (int i = 0; i < hud.count; i++) {
        TexBackend *intermediate = post_image(HUD_GENERATED + i, b->width, b->height, b->format);
        VkImageView input[2] = {post_view(hud.generated[i]), original};
        if (!intermediate || !post_pass(vk_cmd(), "hud_decode.frag", input, 2, intermediate, pc, false, true)) {
            vk_hud_invalidate_frame();
            return;
        }
        hud.intermediate[i] = intermediate;
    }
}

static bool hud_clean_composite(Prog *pr, Pipe *pp, NvnTexture *target, TexBackend *b, const HudGeometry *geometry) {
    // The 1.9.0 scene composite is an opaque fullscreen draw from RS_SCENE into the 10-bit RS_OUT intermediate.
    extern bool framepace_in_menu(void);
    if (!hud_single_image(b) || b->format != VK_FORMAT_A2B10G10R10_UNORM_PACK32 || pp->k.color[0] != b->format ||
        pp->k.blend_on || (pp->k.write_mask[0] & 7) != 7 || pr->fi->ntex != 1 || pr->fi->tex[0].is_image ||
        vk_texture_scale_group(target) != RS_OUT || !hud_full_target(b) || !hud_replayable(pr, pp) ||
        !hud_fullscreen_geometry(pr, pp, geometry, false) || framepace_in_menu()) return false;
    NvnTexture *source = shader_texture_object(1, &pr->fi->tex[0]);
    return source && vk_texture_scale_group(source) == RS_SCENE;
}

static VkDescriptorSet hud_final_set(const Prog *pr, const HudDraw *draw, VkSampler sampler, VkImageView view) {
    VkCopyDescriptorSet copies[MAX_BIND];
    uint32_t n = 0;
    for (int i = 0; i < pr->nbinds; i++) {
        const VkBindingInfo *b = &pr->binds[i];
        if (b->set != 1 || b->binding == 32) continue;
        copies[n++] = (VkCopyDescriptorSet){.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,
            .srcSet = draw->state.sets[1], .srcBinding = b->binding, .dstBinding = b->binding, .descriptorCount = 1};
    }
    VkDescriptorSet set = alloc_set(pr->set_layout[1], true);
    if (!set) return VK_NULL_HANDLE;
    for (uint32_t i = 0; i < n; i++) copies[i].dstSet = set;
    VkDescriptorImageInfo input = {sampler, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 32,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &input};
    vkUpdateDescriptorSets(g_vk.dev, 1, &write, n, copies);
    return set;
}

static void hud_finish_scene(Prog *pr, Pipe *pp, NvnTexture *target, TexBackend *b, const HudDraw *draw,
                             const VkDescriptorImageInfo *textures, const HudGeometry *geometry) {
    // Verified final BOTW draw: one sampled scene/HUD image, rendered into the presented RGBA8 UNORM image via sRGB.
    NvnTexEntry *entry = pr->fi->ntex == 1 ? shader_texture_entry(1, &pr->fi->tex[0]) : NULL;
    TexBackend *source = entry && entry->tex ? entry->tex->backend : NULL;
    if (hud.policy.phase != HUD_LAYER_COLLECTING || !entry || entry->tex != hud.scene ||
        !source || source->image != hud.scene_image || !hud_single_image(b) || vk_texture_scale_group(target) != RS_OUT ||
        b->format != VK_FORMAT_R8G8B8A8_UNORM || pp->k.color[0] != VK_FORMAT_R8G8B8A8_SRGB ||
        pp->k.blend_on || pp->k.write_mask[0] != 0xf ||
        !hud_fullscreen_geometry(pr, pp, geometry, true) ||
        !hud_full_target(b) || !hud_replayable(pr, pp) || pr->fi->tex[0].is_image ||
        pr->fi->tex[0].type != TEXTYPE_2D || pr->fi->tex[0].shadow || !textures[0].sampler ||
        !textures[0].imageView || textures[0].imageLayout != VK_IMAGE_LAYOUT_GENERAL ||
        vk_sampled_format(entry->tex, &entry->view, entry->has_view) != source->format ||
        hud_samples_target(pr->vi, 0, hud.scene, hud.scene_image)) {
        vk_hud_invalidate_frame();
        return;
    }
    // texture_info can substitute an alias, feedback or dummy view even when the logical texture entry matches.
    VkImageView expected = vk_view(entry->tex, &entry->view, entry->has_view, false, TEXTYPE_2D);
    if (!expected || textures[0].imageView != expected) {
        vk_hud_invalidate_frame();
        return;
    }
    bool input_binding = false;
    for (int i = 0; i < pr->nbinds; i++) {
        const VkBindingInfo *binding = &pr->binds[i];
        if (binding->set == 1 && binding->binding == 32 && binding->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
            input_binding = true;
    }
    if (!input_binding) {
        vk_hud_invalidate_frame();
        return;
    }
    uint64_t seq = vk_pending_seq();
    if (hud.count) {
        vk_end_pass();
        if (vk_pending_seq() != seq) {
            vk_hud_invalidate_frame();
            return;
        }
        VkCommandBuffer cb = vk_cmd();
        for (int i = 0; i < hud.count; i++) {
            TexBackend *scene = hud.intermediate[i];
            VkImageView sampled = scene_sample_view(entry, scene, post_view(scene));
            if (!sampled || !hud.srgb[i]) {
                vk_hud_invalidate_frame();
                return;
            }
            VkDescriptorSet fragment = hud_final_set(pr, draw, textures[0].sampler, sampled);
            if (!fragment || !hud_replay(cb, hud.generated[i], hud.srgb[i], pp->k.color[0], VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                            draw, fragment)) {
                vk_hud_invalidate_frame();
                return;
            }
        }
        vk_full_barrier(cb);
    }
    if (!hud_layer_finish(&hud.policy, hud.frame, (uint64_t)(uintptr_t)hud.scene, seq)) {
        vk_hud_invalidate_frame();
        return;
    }
    hud.output = target;
    hud.output_image = b->image;
    hud.output_backend = b;
}

static void hud_after_draw(Prog *pr, Pipe *pp, const VkDynVi *vi, const VkDescriptorImageInfo *textures,
                           uint32_t writes, const HudGeometry *geometry) {
    if (hud.policy.phase == HUD_LAYER_INVALID || g_debug_frame) return;
    hud_note_image_writes(pr->vi, 0);
    hud_note_image_writes(pr->fi, 1);
    if (hud.policy.phase == HUD_LAYER_INVALID) return;
    if (st.rt.ncolor != 1) {
        for (int i = 0; i < st.rt.ncolor; i++)
            if (writes & (1u << i)) hud_invalidate_target(st.rt.color[i]);
        return;
    }
    NvnTexture *target = st.rt.color[0];
    if (!target || !(writes & 1)) return;
    TexBackend *b = target->backend;
    if (g_cur_fs_hash == hud_scene_shader) {
        if (hud_clean_composite(pr, pp, target, b, geometry)) hud_start_scene(target, b);
        else hud_invalidate_target(target);
        return;
    }
    // The same fragment shader also creates small HUD effects. Only a same-size RS_OUT draw can be the final conversion.
    bool final = g_cur_fs_hash == hud_final_shader && b && b->format == VK_FORMAT_R8G8B8A8_UNORM &&
                 botw_hud_final_target(vk_texture_scale_group(target) == RS_OUT, hud.width, hud.height, b->width, b->height);
    if (hud.policy.phase == HUD_LAYER_READY) {
        if (final) vk_hud_invalidate_frame();
        else hud_invalidate_target(target);
        return;
    }
    if (hud.policy.phase != HUD_LAYER_COLLECTING || !b) return;
    if (!final && target != hud.scene) {
        hud_invalidate_target(target);
        return;
    }

    HudDraw draw = {.state = ss, .vi = vi, .streams = g_vk.dyn_vi ? vi->used_streams : pp->k.used_streams,
        .count = geometry->count, .instances = geometry->instances, .first = geometry->first,
        .base_instance = geometry->base_instance, .base_vertex = geometry->base_vertex, .indexed = geometry->indexed};
    if (final) {
        hud_finish_scene(pr, pp, target, b, &draw, textures, geometry);
        return;
    }
    bool supported = b->image == hud.scene_image && pp->k.color[0] == b->format && hud_replayable(pr, pp) &&
                     !hud_samples_target(pr->fi, 1, hud.scene, hud.scene_image) &&
                     !hud_samples_target(pr->vi, 0, hud.scene, hud.scene_image);
    hud_layer_draw(&hud.policy, hud.frame, (uint64_t)(uintptr_t)target, supported);
    if (!supported) {
        static unsigned logs;
        if (logs++ < 8) LOG("[lsfg-hud] unsupported BOTW UI draw %016llx\n", (unsigned long long)g_cur_fs_hash);
        return;
    }
    if (!hud.count) return;
    uint64_t seq = vk_pending_seq();
    vk_end_pass();
    if (vk_pending_seq() != seq) {
        vk_hud_invalidate_frame();
        return;
    }
    VkCommandBuffer cb = vk_cmd();
    for (int i = 0; i < hud.count; i++) {
        TexBackend *dst = hud.intermediate[i];
        if (!hud_replay(cb, dst, post_view(dst), dst->format, VK_ATTACHMENT_LOAD_OP_LOAD, &draw, VK_NULL_HANDLE)) {
            vk_hud_invalidate_frame();
            return;
        }
    }
}

bool vk_hud_take_present(TexBackend *game, TexBackend **gen, uint64_t *hold, int *count) {
    uint64_t frame = renderer_present_count();
    bool ready = hud_layer_present_ready(&hud.policy, frame) && game && game == hud.output_backend &&
                 game->image && game->image == hud.output_image;
    static uint64_t captured, fallback;
    static int last_count = -1;
    captured += ready;
    fallback += !ready;
    int generated = ready ? hud.count : 0;
    if (frame % 120 == 0 || generated != last_count)
        LOG("[lsfg-hud] BOTW frame %llu: split %llu fallback %llu, UI draws %u, phase %d, generated %d\n",
            (unsigned long long)frame, (unsigned long long)captured, (unsigned long long)fallback,
            hud.policy.draws, hud.policy.phase, generated);
    last_count = generated;
    if (!ready) return false;
    memcpy(gen, hud.generated, (size_t)generated * sizeof *gen);
    *hold = hud.hold;
    *count = generated;
    return true;
}
