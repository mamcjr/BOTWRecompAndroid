// Swap2 Neural Super Resolution (S2NSR) at BOTW's scene -> final image composite (exec.c scene_upscale), from Swap2-
// Native's vka_npu.c. Video > Upscaler: S2NSR, offered where the app has the NPU's helper (npu_client.c).
//
// The network runs on the NPU at the scene's own size and gives a correction (a residual); the GPU upscales and adds it
// (s2/s2nsr.comp):
//   PASS 0: the scene packed as RGBA8 into buffer A, which the NPU reads too (a hardware buffer, no copy)
//   the worker thread: once that submission is done, the helper runs the network from A into B
//   PASS 1 / 2: the upscale plus the newest residual finished, an earlier frame's: the GPU never waits for the NPU. The
//     residual is moved by the camera's motion since then (scene_cam.h, the scene's depth); what moves by itself keeps
//     it a frame behind. No camera, or a cut: no residual this frame, the upscale alone
// Without trained weights (<app files>/npu/s2nsr.ndsw; there are none for BOTW yet) the network is a stand-in, a plain
// sharpening, and the upscale FSR 1's EASU (a lighter one): it shows that the path works, not what a trained one gives.
//
// The scene is in display values already (A2B10G10R10 or RGBA8, not linear light): the shader's enc 2.
// Switches: LARECOMP_S2NSR_STRENGTH (1) of the residual; LARECOMP_S2NSR_SHARP, _WEIGHTS, _NET (npu_client.h).
#include "s2nsr.h"
#include "s2nfg.h"
#ifndef __ANDROID__
bool vk_nsr_offered(const char **why) { if (why) *why = "Android only"; return false; }
int vk_nsr_status(const char **why) { if (why) *why = "Android only"; return -1; }
TexBackend *vk_nsr_upscale(TexBackend *in, uint32_t ow, uint32_t oh) { (void)in, (void)ow, (void)oh; return NULL; }
#else
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "npu_client.h"
#include "../../rt.h"
#include "s2/s2_spv.h"

bool vk_seq_wait_helper(uint64_t seq);
void vk_gp_note(VkCommandBuffer cb, const char *what);

typedef struct {  // s2nsr.comp Pc
    int32_t isz[2], osz[2], enc;
    float strength;
    int32_t stride, warp, rsz[2], yup, pad;
    float r[16], used[2], rused[2];
} NsrPc;
_Static_assert(sizeof(NsrPc) == 128, "NsrPc: more than every Vulkan driver has");

typedef struct {
    NpuBuf a, b;
    bool pending;          // recorded, the worker not done with it
    uint64_t seq, read;    // the submission that wrote A; the last one that reads B
    uint64_t frame;        // which frame's it is (for the newest one)
    int gi;                // the network it was packed for
    uint32_t iw, ih;
    bool cam;
    CamM4 view, vp;
    float used[2];
} Slot;
typedef struct { bool built; uint32_t w, h; } Graph;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;                       // a slot was recorded
    int state;                               // 0 not started, 1 building, 2 ready, -1 failed
    char fail[300];
    uint32_t cw, ch;                         // the buffers' capacity: the largest input a network is built for
    size_t abytes, bbytes;
    Graph g[S2_NGRAPH];
    int gi;                                  // the current one
    bool growing, nogrow, trained, toobig;   // toobig: the input is over the capacity
    int ctl, exe;
    Slot s[S2_NSLOT];
    unsigned next;
    uint64_t frames;
    int latest;                              // the slot with the newest finished residual (-1: none)
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkPipeline pack, compose;
    TexBackend out;
    uint64_t runs, used, nores, skipped;
    double npu_ms;
} N = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .latest = -1, .ctl = -1, .exe = -1};

bool vk_nsr_offered(const char **why) {
    static char w[200];
    bool ok = npu_offered(w, sizeof w);
    if (why) *why = ok ? "" : w;
    return ok;
}
int vk_nsr_status(const char **why) {
    pthread_mutex_lock(&N.mu);
    int st = N.state;
    bool big = N.toobig;
    pthread_mutex_unlock(&N.mu);
    if (why) *why = st < 0 ? N.fail : big ? "the resolution was raised: restart the app" : "";
    return st < 0 || big ? -1 : st == 2 ? 1 : 2;
}

static bool graph_new(int gi, uint32_t w, uint32_t h, char *why, size_t n) {
    s2_graph m = {.h.type = S2_GRAPH, .gi = gi, .w = w, .hgt = h};
    s2_reply r;
    if (!npu_ask(N.ctl, &m, sizeof m, NULL, 0, &r, why, n)) return false;
    LOG("[s2nsr] network for inputs up to %ux%u: %s, %.2f GMAC, compiled in %.0f ms\n", w, h,
        N.trained ? "trained" : "the stand-in (sharpening)", r.gmac, r.ms);
    return true;
}

static VkPipeline pipeline(VkShaderModule m, int32_t pass) {
    VkSpecializationMapEntry se = {0, 0, 4};
    VkSpecializationInfo si = {1, &se, 4, &pass};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = N.pl,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main",
                                                .pSpecializationInfo = &si}};
    VkPipeline p = VK_NULL_HANDLE;
    return vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p) ? VK_NULL_HANDLE : p;
}

// The helper's session: its settings, our buffers, the network of N.g[gi], and the worker's own connection
static bool session(int gi, char *why, size_t n) {
    s2_reply r;
    s2_bufs bm = {.h.type = S2_BUFS, .nslot = S2_NSLOT, .abytes = N.abytes, .bbytes = N.bbytes};
    int fds[2 * S2_NSLOT];
    for (int i = 0; i < S2_NSLOT; i++) fds[i] = N.s[i].a.fd, fds[S2_NSLOT + i] = N.s[i].b.fd;
    if (!npu_ask(N.ctl, &bm, sizeof bm, fds, 2 * S2_NSLOT, &r, why, n) || !graph_new(gi, N.g[gi].w, N.g[gi].h, why, n)) return false;
    N.g[gi].built = true;
    s2_hdr am = {.type = S2_ATTACH};
    if ((N.exe = npu_connect(why, n)) < 0 || !npu_ask(N.exe, &am, sizeof am, NULL, 0, &r, why, n)) return false;
    npu_timeout(N.exe, 2000);
    return true;
}
// (worker) A run failed: Android may have ended the helper's process while the app was in the background. A new session
// with the same buffers, SGSR 1 meanwhile; false when that fails too, or after 5 of them
static bool reconnect(char *why, size_t n) {
    static int times;
    if (++times > 5) return false;
    LOG("[s2nsr] the network's run failed: %s; the helper is asked again\n", why);
    for (;;) {  // (a network being built uses the connection)
        pthread_mutex_lock(&N.mu);
        bool wait = N.growing;
        if (!wait) {
            N.state = 1, N.latest = -1;
            for (int i = 0; i < S2_NSLOT; i++) N.s[i].pending = false;
            for (int g = 0; g < S2_NGRAPH; g++) N.g[g].built = false;
        }
        pthread_mutex_unlock(&N.mu);
        if (!wait) break;
        usleep(20000);
    }
    close(N.exe), close(N.ctl);
    N.exe = N.ctl = -1;
    s2_reply r;
    if ((N.ctl = npu_connect(why, n)) < 0 || !npu_hello(N.ctl, &r, why, n)) return false;
    if (r.trained != N.trained) { snprintf(why, n, "its weights changed"); return false; }
    if (!session(N.gi, why, n)) return false;
    pthread_mutex_lock(&N.mu);
    N.state = 2, N.nogrow = false;
    pthread_mutex_unlock(&N.mu);
    return true;
}

static void *worker(void *arg);
static bool build(char *why, size_t n) {
    s2_reply r;
    for (int i = 0; i < 3 && N.ctl < 0; i++) N.ctl = npu_connect(why, n);  // (the app may still be unpacking QNN)
    if (N.ctl < 0 || !npu_hello(N.ctl, &r, why, n)) return false;
    N.trained = r.trained;
    LOG("[s2nsr] the NPU's helper: QNN %s, API %u.%u, power %s\n", r.provider, r.api_major, r.api_minor, r.power);
    N.abytes = (size_t)N.cw * N.ch * 4, N.bbytes = N.abytes * (N.trained ? 4 : 1);
    for (int i = 0; i < S2_NSLOT; i++)
        if (!npu_buf_new(&N.s[i].a, N.abytes, why, n) || !npu_buf_new(&N.s[i].b, N.bbytes, why, n)) return false;
    const VkDescriptorType t[5] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
    VkDescriptorSetLayoutBinding b[5];
    for (uint32_t i = 0; i < 5; i++) b[i] = (VkDescriptorSetLayoutBinding){i, t[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = b};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(NsrPc)};
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof s2nsr_spv, .pCode = s2nsr_spv};
    VkShaderModule m = VK_NULL_HANDLE;
    bool ok = !vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &N.dsl);
    VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &N.dsl,
                                     .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    ok = ok && !vkCreatePipelineLayout(g_vk.dev, &pi, NULL, &N.pl) && !vkCreateShaderModule(g_vk.dev, &mi, NULL, &m);
    if (ok) N.pack = pipeline(m, 0), N.compose = pipeline(m, N.trained ? 2 : 1);
    if (m) vkDestroyShaderModule(g_vk.dev, m, NULL);
    if (!ok || !N.pack || !N.compose) { snprintf(why, n, "the GPU's driver refused its shaders"); return false; }
    if (!session(0, why, n)) return false;
    pthread_t th;
    if (pthread_create(&th, NULL, worker, NULL)) { snprintf(why, n, "its thread was not started"); return false; }
    pthread_detach(th);
    return true;
}
static void *build_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "s2nsr-build");
    vk_fp_thread("s2nsr-build");
    char why[300] = "";
    bool ok = build(why, sizeof why);
    if (!ok) {  // (nothing of it was used by the GPU yet)
        if (N.exe >= 0) close(N.exe);
        if (N.ctl >= 0) close(N.ctl);
        for (int i = 0; i < S2_NSLOT; i++) npu_buf_free(&N.s[i].a), npu_buf_free(&N.s[i].b);
        LOG("[s2nsr] unavailable: %s (SGSR 1 instead)\n", why);
    }
    pthread_mutex_lock(&N.mu);
    snprintf(N.fail, sizeof N.fail, "%s", why);
    N.state = ok ? 2 : -1;
    pthread_mutex_unlock(&N.mu);
    return NULL;
}
// A network for an input larger than the current one's (another Internal resolution), beside the running one
static void *grow_thread(void *arg) {
    int gi = (int)(intptr_t)arg;
    pthread_setname_np(pthread_self(), "s2nsr-build");
    char why[300] = "";
    bool ok = graph_new(gi, N.g[gi].w, N.g[gi].h, why, sizeof why);
    if (!ok) LOG("[s2nsr] no network for %ux%u: %s\n", N.g[gi].w, N.g[gi].h, why);
    pthread_mutex_lock(&N.mu);
    N.growing = false;
    if (ok) N.g[gi].built = true, N.gi = gi, N.latest = -1;
    else N.nogrow = true;
    pthread_mutex_unlock(&N.mu);
    return NULL;
}
static void start_thread(void *(*fn)(void *), void *arg, bool *failed) {
    pthread_t th;
    *failed = pthread_create(&th, NULL, fn, arg) != 0;
    if (!*failed) pthread_detach(th);
}

// The oldest pending slot: its submission waited for, then the network
static void *worker(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "s2nsr-npu");
    vk_fp_thread("s2nsr-npu");
    char why[300] = "";
    for (;;) {
        pthread_mutex_lock(&N.mu);
        int si;
        for (;;) {
            si = -1;
            for (int i = 0; i < S2_NSLOT; i++)
                if (N.s[i].pending && (si < 0 || N.s[i].frame < N.s[si].frame)) si = i;
            if (si >= 0) break;
            pthread_cond_wait(&N.cv, &N.mu);
        }
        Slot *s = &N.s[si];
        uint64_t seq = s->seq;
        s2_exec m = {.h.type = S2_EXEC, .gi = s->gi, .slot = si};
        pthread_mutex_unlock(&N.mu);
        while (!vk_seq_wait_helper(seq)) usleep(1000);  // (the submission may not be made yet)
        s2_reply r;
        bool ok = npu_ask(N.exe, &m, sizeof m, NULL, 0, &r, why, sizeof why);
        int old = -1;
        pthread_mutex_lock(&N.mu);
        s->pending = false;
        if (ok) {
            N.runs++, N.npu_ms += r.ms;
            if (s->gi == N.gi && (N.latest < 0 || s->frame > N.s[N.latest].frame)) N.latest = si;
            if (N.runs == 60 || N.runs % 3600 == 0)
                LOG("[s2nsr] %llu runs, %.2f ms each; %llu frames with a residual, %llu without, %llu found every buffer busy\n",
                    (unsigned long long)N.runs, N.npu_ms / (double)N.runs, (unsigned long long)N.used, (unsigned long long)N.nores,
                    (unsigned long long)N.skipped);
        } else N.state = 1, N.latest = -1;  // (the helper gone, or the network refused: SGSR 1 from the next frame)
        for (int g = 0; g < S2_NGRAPH && ok && !N.growing; g++) {  // (a network nothing was packed for any more)
            bool busy = g == N.gi || !N.g[g].built;
            for (int i = 0; i < S2_NSLOT; i++) busy |= N.s[i].pending && N.s[i].gi == g;
            if (!busy) old = g;
        }
        pthread_mutex_unlock(&N.mu);
        if (!ok) {
            if (reconnect(why, sizeof why)) continue;
            pthread_mutex_lock(&N.mu);
            N.state = -1;
            snprintf(N.fail, sizeof N.fail, "%s", why);
            pthread_mutex_unlock(&N.mu);
            LOG("[s2nsr] the network's run failed: %s (SGSR 1 instead)\n", why);
            return NULL;
        }
        if (old >= 0) {
            s2_exec fm = {.h.type = S2_FREE, .gi = old};
            npu_ask(N.exe, &fm, sizeof fm, NULL, 0, &r, why, sizeof why);
            pthread_mutex_lock(&N.mu);
            N.g[old].built = false;
            pthread_mutex_unlock(&N.mu);
        }
    }
}

static VkImageView view_of(TexBackend *t) {
    static const VkComponentMapping id = {0};
    return vk_image_view(t, VK_IMAGE_VIEW_TYPE_2D, t->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}
static bool out_image(uint32_t w, uint32_t h) {
    TexBackend *t = &N.out;
    if (t->image && t->width == w && t->height == h) return true;
    if (t->image) vk_views_forget(t), vk_defer_image(t->image, t->mem);
    memset(t, 0, sizeof *t);
    // (RGBA16F: every Vulkan GPU stores to it, and it keeps the scene's 10 bits)
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &t->image, &t->mem, NULL)) { t->image = VK_NULL_HANDLE; return false; }
    t->format = ci.format, t->base_type = VK_IMAGE_VIEW_TYPE_2D, t->width = w, t->height = h;
    t->depth = t->layers = t->levels = t->samples = 1;
    t->aspect = VK_IMAGE_ASPECT_COLOR_BIT, t->gpu_owned = t->uploaded = true;
    vk_image_init_layout(vk_cmd(), t->image, t->aspect);
    return true;
}

static uint32_t up8(uint32_t v) { return (v + 7) & ~7u; }

// (with N.mu) whether the current network takes an iw x ih input; if not, one that does is started
static bool network_fits(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    if (!N.state) {
        uint32_t w = up8(iw), h = up8(ih), cw = up8(ow * 3 / 4), ch = up8(oh * 3 / 4);
        N.g[0].w = w, N.g[0].h = h, N.gi = 0;
        N.cw = cw > w ? cw : w, N.ch = ch > h ? ch : h;  // (room for a higher Internal resolution later)
        N.state = 1;
        bool failed;
        start_thread(build_thread, NULL, &failed);
        if (failed) N.state = -1, snprintf(N.fail, sizeof N.fail, "its build thread was not started");
    }
    if (N.state != 2) return false;
    const Graph *g = &N.g[N.gi];
    if (iw <= g->w && ih <= g->h) { N.toobig = false; return true; }
    if (iw > N.cw || ih > N.ch) {  // (the buffers are as large as the first frame asked for)
        if (!N.toobig) LOG("[s2nsr] an input of %ux%u is over its buffers' %ux%u: SGSR 1 until the app starts again\n", iw, ih, N.cw, N.ch);
        N.toobig = true;
        return false;
    }
    if (N.growing || N.nogrow) return false;
    for (int i = 0; i < S2_NGRAPH; i++)
        if (i != N.gi && !N.g[i].built) {
            // (a quarter more in what grew: Dynamic resolution climbs in small steps, and each new network takes a while)
            uint32_t w = iw > g->w ? up8(iw + iw / 4) : g->w, h = ih > g->h ? up8(ih + ih / 4) : g->h;
            N.g[i].w = w < N.cw ? w : N.cw, N.g[i].h = h < N.ch ? h : N.ch;
            bool failed;
            N.growing = true;
            start_thread(grow_thread, (void *)(intptr_t)i, &failed);
            if (failed) N.growing = false, N.nogrow = true;
            break;
        }
    return false;
}

TexBackend *vk_nsr_upscale(TexBackend *in, uint32_t ow, uint32_t oh) {
    const char *no;
    if (!vk_nsr_offered(&no)) return NULL;
    uint32_t iw = in->width, ih = in->height, dw = 0, dh = 0;
    const SceneNow *c = s2_scene();
    VkImageView depth = c ? s2_scene_depth(&dw, &dh) : VK_NULL_HANDLE;
    static float strength = -1;
    if (strength < 0) { const char *e = getenv("LARECOMP_S2NSR_STRENGTH"); strength = e && *e ? fmaxf((float)atof(e), 0) : 1; }
    TexBackend *res = NULL;
    pthread_mutex_lock(&N.mu);
    if (!network_fits(iw, ih, ow, oh) || !out_image(ow, oh)) goto out;
    // A free slot: the worker is done with it, the GPU is past what wrote its A and read its B, and it isn't the newest
    uint64_t done = vk_completed_seq();
    int si = -1;
    for (int k = 0; k < S2_NSLOT && si < 0; k++) {
        int i = (int)((N.next + (unsigned)k) % S2_NSLOT);
        const Slot *f = &N.s[i];
        if (!f->pending && i != N.latest && f->seq <= done && f->read <= done) si = i;
    }
    int ri = N.latest;
    NsrPc pc = {.isz = {(int32_t)iw, (int32_t)ih}, .osz = {(int32_t)ow, (int32_t)oh}, .enc = 2, .stride = (int32_t)N.g[N.gi].w,
                .rsz = {(int32_t)iw, (int32_t)ih}, .used = {1, 1}, .rused = {1, 1}};
    if (c && dw && dh) pc.used[0] = fminf(c->w / (float)dw, 1), pc.used[1] = fminf(c->h / (float)dh, 1), pc.yup = c->yup;
    if (ri >= 0) {
        const Slot *o = &N.s[ri];
        if (o->gi == N.gi && (N.trained || (o->iw == iw && o->ih == ih)) && c && depth && o->cam && !cam_cut(&c->view, &o->view, 8, 0.6) &&
            cam_reproj(&c->vp, &o->vp, c->zero_one, pc.r)) {
            pc.strength = strength, pc.warp = 1;
            pc.rsz[0] = (int32_t)o->iw, pc.rsz[1] = (int32_t)o->ih;
            memcpy(pc.rused, o->used, sizeof pc.rused);
        } else ri = -1;
    }
    if (ri >= 0) N.used++;
    else N.nores++;
    if (si < 0) N.skipped++;
    // (B of any slot stands in where there is no residual: its strength is 0, nothing of it is seen)
    int bi_ = ri >= 0 ? ri : si >= 0 ? si : 0, ai_ = si >= 0 ? si : bi_;
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkDescriptorSet ds = vk_alloc_set(N.dsl);
    VkDescriptorImageInfo ii[5] = {[0] = {vk_default_sampler(false), view_of(in), VK_IMAGE_LAYOUT_GENERAL},
                                   [3] = {VK_NULL_HANDLE, view_of(&N.out), VK_IMAGE_LAYOUT_GENERAL},
                                   [4] = {vk_default_sampler(false), pc.warp ? depth : view_of(in), VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bi[5] = {[1] = {N.s[ai_].a.buf, 0, VK_WHOLE_SIZE}, [2] = {N.s[bi_].b.buf, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[5];
    for (uint32_t i = 0; i < 5; i++)
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = i, .descriptorCount = 1,
                                      .descriptorType = i == 1 || i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                                        : i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .pImageInfo = i == 1 || i == 2 ? NULL : &ii[i], .pBufferInfo = i == 1 || i == 2 ? &bi[i] : NULL};
    vkUpdateDescriptorSets(g_vk.dev, 5, w, 0, NULL);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, N.pl, 0, 1, &ds, 0, NULL);
    vkCmdPushConstants(cb, N.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    if (si >= 0) {
        vk_gp_note(cb, "s2nsr: the scene packed for the NPU");
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, N.pack);
        vkCmdDispatch(cb, (iw + 7) / 8, (ih + 7) / 8, 1);
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                               .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                               .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
    }
    vk_gp_note(cb, "s2nsr: the upscale");
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, N.compose);
    vkCmdDispatch(cb, (ow + 7) / 8, (oh + 7) / 8, 1);
    vk_full_barrier(cb);
    uint64_t seq = vk_pending_seq();
    N.s[bi_].read = seq;
    if (si >= 0) {
        Slot *s = &N.s[si];
        s->seq = seq, s->frame = ++N.frames, s->gi = N.gi, s->iw = iw, s->ih = ih, s->pending = true;
        s->cam = c != NULL;
        if (c) s->view = c->view, s->vp = c->vp;
        memcpy(s->used, pc.used, sizeof s->used);
        N.next = (unsigned)si + 1;
        pthread_cond_signal(&N.cv);
    }
    res = &N.out;
out:
    pthread_mutex_unlock(&N.mu);
    return res;
}
#endif
