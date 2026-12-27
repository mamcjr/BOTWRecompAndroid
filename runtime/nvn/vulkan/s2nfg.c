// Swap2 Neural Frame Generation (S2NFG) in BOTW's present: one generated frame for each of the game's, made from the
// game's own depth and camera. From Swap2-Native's vka_s2nfg.c. Video > Frame generation > Generator.
//
// A frame, all on the render thread and in its command buffers:
//   G-buffer draws (exec.c): the camera is read from their constants (scene_cam.h) and the depth target remembered
//   the scene's composite into the final image (exec.c scene_composite): the depth into this frame's record at the work
//     size (s2/s2nfg_cap.comp)
//   the present (device.c): the finished picture copied beside its depth, then s2/s2nfg.comp: PASS 0 moves this frame
//     and the one before to the generated frame's camera at the work size, PASS 1 composes it at the full size. The HUD,
//     which does not move with the camera, comes from the game's frame (PASS 0's mask, kept from frame to frame)
// The generated camera: half a step past this frame's (extrapolation, the default: shown after the game's frame, which is
// not held back) or halfway between the two (LARECOMP_S2NFG_MODE=1: shown before it, a frame of latency, as LSFG).
//
// Between the two passes a small network may correct what moves by itself, on a Snapdragon's NPU (npu_client.c). It needs
// weights trained on the game (<app files>/npu/s2nfg.nfgw); there are none yet, and without them its result is zero, so
// by default nothing is asked of the NPU: buffer B holds the zero result and both passes run back to back, without a wait,
// on any GPU. With the network the render thread waits for PASS 0 and the NPU, some milliseconds a frame.
//
// Two records are enough, and no fences: one thread records everything, one queue runs it in order, and a record is
// written again only after the frame that read it was recorded.
//
// Switches: LARECOMP_S2NFG=0/1 (over the setting); LARECOMP_S2NFG_MODE 0/1; LARECOMP_S2NFG_SIZE=<w>x<h> (the work size,
// 640x360); LARECOMP_S2NFG_NPU=0 never the network, 1 also without weights (its cost measured); LARECOMP_S2NFG_STRENGTH
// (1) of its residual; LARECOMP_S2NFG_GUARD (1), LARECOMP_S2NFG_HUD_MOVE (2 pixels), LARECOMP_S2NFG_HUD_DIFF (0.02),
// LARECOMP_S2NFG_NEAR (1 metre; 0 off): s2nfg.comp, s2nfg_cap.comp; LARECOMP_S2NFG_DEBUG: 1 the HUD mask, 2 the
// alignment's confidence, 3 the alignment alone, 4 the game's frame again, 5 the guard and the filled holes, 6 the
// network's choice of the frame in place; LARECOMP_S2NFG_DUMP=<count>: training frames (nfg-<n>.bin, Swap2-Native's
// fsr/s2nfg_train.py reads them) into LARECOMP_S2NFG_DUMP_DIR (s2nfgdump), no generated ones meanwhile.
#include "s2nfg.h"
#include "s2nsr.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __ANDROID__
#include <pthread.h>
#include <unistd.h>
#include "npu_client.h"
#endif
#include "../../hle.h"
#include "../../rt.h"
#include "../../settings.h"
#include "s2/s2_spv.h"

uint64_t plat_now_ns(void);
uint32_t nvn_depth_mode(void);
bool renderer_origin_lower_left(void);
void renderer_texture_scale(NvnTexture *t, float *sx, float *sy);
uint64_t renderer_present_count(void);
void renderer_submit(void);
void renderer_flush(void);
void vk_gp_note(VkCommandBuffer cb, const char *what);
void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);

static float envf(const char *name, float def) {
    const char *e = getenv(name);
    return e && *e ? (float)atof(e) : def;
}

// ================================================================== the scene's camera
static SceneNow scene;
static CamLayout cam_at;       // where the matrices are, once found
static int cam_slot = -1;      // ... and in which vertex constant buffer
static unsigned cam_misses;    // (frames in a row whose G-buffer draws showed no camera there)
static uint64_t look_frame;
static int looks;
RT_ON_RESET(s2_scene_reset) { memset(&scene, 0, sizeof scene); }  // (the next boot has other textures)

bool s2_scene_wanted(void) { return vk_nfg_on() || g_settings.upscaler == UPSCALE_S2NSR; }
bool s2_scene_done(void) { return scene.frame == renderer_present_count() + 1; }

void s2_scene_draw(const void *cbuf, uint64_t size, int slot, NvnTexture *depth, float vw, float vh) {
    enum { MIN = 11 * 16, MAX = 0x1000 };  // (a 3x4 view and two 4x4 matrices at least)
    if (!cbuf || size < MIN || !(vw > 0) || !(vh > 0)) return;
    if (size > MAX) size = MAX;
    uint64_t now = renderer_present_count() + 1;
    if (look_frame != now) {  // (a frame's first look: the one before found none?)
        if (look_frame && look_frame != scene.frame) cam_misses++;
        else cam_misses = 0;
        look_frame = now, looks = 0;
        if (cam_misses == 120 && cam_slot >= 0) LOG("[s2] the camera is no longer where it was: looking again\n"), cam_slot = -1;
    }
    // (known: that slot's buffer; else a search, at most 24 buffers of a frame)
    if (cam_slot >= 0 && (slot != cam_slot || size < (uint64_t)(cam_at.proj + 4) * 16)) return;
    const float *u = cbuf;
    if (cam_slot < 0) {
        if (looks++ >= 24) return;
        if (!scene_cam_find(u, size / 4, &cam_at)) {
            static int told;
            if (look_frame && !told && slot == 0 && size >= 0x900) {  // (what a new layout looks like, once)
                told = 1;
                LOG("[s2] no camera in the G-buffer's constants (%#llx bytes):", (unsigned long long)size);
                for (int i = 0; i < 64; i++) LOG("%s%.6g", i % 4 ? " " : " | ", u[i]);
                LOG("\n");
            }
            return;
        }
        cam_slot = slot;
        LOG("[s2] camera found: vertex constant buffer %d (%#llx bytes), view at +%#x, view-projection +%#x, projection +%#x\n",
            slot, (unsigned long long)size, cam_at.view * 16, cam_at.vp * 16, cam_at.proj * 16);
    }
    if ((uint64_t)(cam_at.view + 3) * 16 > size || (uint64_t)(cam_at.vp + 4) * 16 > size) return;
    SceneNow s = {.frame = now, .zero_one = nvn_depth_mode() != 0, .yup = !renderer_origin_lower_left(), .depth = depth};
    if (!cam_read(u, &cam_at, &s.view, &s.vp)) return;
    float sx = 1, sy = 1;
    renderer_texture_scale(depth, &sx, &sy);
    s.w = vw * sx, s.h = vh * sy;
    scene = s;
}

const SceneNow *s2_scene(void) { return s2_scene_done() ? &scene : NULL; }

VkImageView s2_scene_depth(uint32_t *w, uint32_t *h) {
    TexBackend *b = s2_scene_done() ? scene.depth->backend : NULL;
    if (!b || !b->image || !(b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || b->samples > 1) return VK_NULL_HANDLE;
    *w = b->width, *h = b->height;
    static const VkComponentMapping id = {0};
    return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, b->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_DEPTH_BIT);
}

// ================================================================== the generator
typedef struct { int32_t wsz[2], dsz[2]; float cut, far_d; int32_t rev, pad; } CapPc;  // s2nfg_cap.comp Pc
typedef struct {                                                                       // s2nfg.comp Pc (std140)
    float r0[16], r1[16], rnp[16];
    int32_t wsz[2], fsz[2], yup, swz, dbg, guard;
    float prior, strength, hudmove, huddiff, zinf;
    int32_t zo, sep, pad;
} NfgPc;
_Static_assert(sizeof(NfgPc) == 256, "NfgPc");

typedef struct {
    TexBackend depth, color;  // at the work size (R32F, the depth as stored); the picture: the scene alone in the game's
                              // format, linear light (sep), or the finished one with its HUD, its bytes as they are (RGBA8)
    CamM4 view, vp;
    bool zo, yup, swz, sep, cap, ok;  // cap: the depth is this frame's; ok: the picture too
} Rec;

enum { NG_NOREC, NG_NOPREV, NG_SIZE, NG_CUT, NG_PACE, NG_ROOM, NG_N };
static struct {
    int state;  // 0 not tried, 1 ready, -1 unavailable
    char reason[256];
    uint32_t ww, wh;
    VkDescriptorSetLayout cdsl, mdsl;
    VkPipelineLayout cpl, mpl;
    VkPipeline cap, pre, comp, gain;
    VkBuffer k;     // the gain PASS 2 measures
    VmaAllocation kmem;
    VkBuffer a, b;  // the network's input and its result, the GPU's own (the zero result: PASS 1 adds nothing)
    VmaAllocation amem, bmem;
    bool cleared;
    Rec rec[2];
    int cur;
    TexBackend out, small;
    uint64_t last_ns, dt[8];
    unsigned ndt;
    int generating, no_room;
    int sep_skip;   // frames for which vk_nfg_scene takes no copy
    uint64_t gens, none[NG_N], logged;
    int dump_left, dump_n;
#ifdef __ANDROID__
    _Atomic int npu;  // 0 not tried, 1 building, 2 ready, -1 not used
    NpuBuf na, nb;
    int ctl, exe;
    bool npu_cleared;
    double npu_ms, wait_ms;
#endif
} S;

bool vk_nfg_on(void) {
    if (g_vk.hdr_active) return false;
    static int env = -2;
    if (env == -2) env = getenv("LARECOMP_S2NFG") ? atoi(getenv("LARECOMP_S2NFG")) != 0 : -1;
    return env >= 0 ? env : g_settings.lsfg && g_settings.fg_engine == FG_S2NFG;
}
bool vk_nfg_after(void) {
    static int mode = -1;
    if (mode < 0) mode = envf("LARECOMP_S2NFG_MODE", 0) != 0;
    return !mode;
}

static bool fail(const char *why) {
    S.state = -1;
    snprintf(S.reason, sizeof S.reason, "%s", why);
    LOG("[s2nfg] unavailable: %s\n", why);
    return false;
}

// An image of our own as the present and vk_image_view take textures; made again when its size changes
static void image_free(TexBackend *t) {
    if (t->image) vk_views_forget(t), vk_defer_image(t->image, t->mem);
    memset(t, 0, sizeof *t);
}
static bool image_for(TexBackend *t, uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage) {
    if (t->image && t->width == w && t->height == h && t->format == f) return true;
    image_free(t);
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkResult r = vmaCreateImage(g_vk.vma, &ci, &ai, &t->image, &t->mem, NULL);
    if (r) {
        t->image = VK_NULL_HANDLE;
        LOG("[s2nfg] image %ux%u (format %d): %d\n", w, h, f, r);
        return fail("out of memory for its images");
    }
    t->format = f, t->base_type = VK_IMAGE_VIEW_TYPE_2D, t->width = w, t->height = h;
    t->depth = t->layers = t->levels = t->samples = 1;
    t->aspect = VK_IMAGE_ASPECT_COLOR_BIT, t->gpu_owned = t->uploaded = true;
    vk_image_init_layout(vk_cmd(), t->image, t->aspect);
    return true;
}
static VkImageView view_of(TexBackend *t) {
    static const VkComponentMapping id = {0};
    return vk_image_view(t, VK_IMAGE_VIEW_TYPE_2D, t->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

static bool buffer_new(VkDeviceSize n, VkBuffer *b, VmaAllocation *m) {
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    return vmaCreateBuffer(g_vk.vma, &bi, &ai, b, m, NULL) == VK_SUCCESS;
}

static VkPipeline pipeline(const uint32_t *code, size_t n, VkPipelineLayout pl, int32_t pass) {
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = code};
    VkShaderModule m;
    if (vkCreateShaderModule(g_vk.dev, &mi, NULL, &m)) return VK_NULL_HANDLE;
    VkSpecializationMapEntry se = {0, 0, 4};
    VkSpecializationInfo si = {1, &se, 4, &pass};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main",
                                                .pSpecializationInfo = pass >= 0 ? &si : NULL}};
    VkPipeline p = VK_NULL_HANDLE;
#ifdef __ANDROID__
    uint64_t fpcr = vk_fp_host("s2nfg pipeline");
#endif
    if (vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &ci, NULL, &p)) p = VK_NULL_HANDLE;
#ifdef __ANDROID__
    vk_fp_put(fpcr);
#endif
    vkDestroyShaderModule(g_vk.dev, m, NULL);
    return p;
}

static bool layouts(void) {
    const VkDescriptorType IM = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SI = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                           SB = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, UB = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    const VkDescriptorType ct[2] = {IM, SI}, mt[10] = {IM, IM, IM, IM, SB, SB, SI, UB, IM, SB};
    VkDescriptorSetLayoutBinding cb[2], mb[10];
    for (uint32_t i = 0; i < 2; i++) cb[i] = (VkDescriptorSetLayoutBinding){i, ct[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    for (uint32_t i = 0; i < 10; i++) mb[i] = (VkDescriptorSetLayoutBinding){i, mt[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo cl = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = cb};
    VkDescriptorSetLayoutCreateInfo ml = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 10, .pBindings = mb};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &cl, NULL, &S.cdsl) || vkCreateDescriptorSetLayout(g_vk.dev, &ml, NULL, &S.mdsl)) return false;
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CapPc)};
    VkPipelineLayoutCreateInfo cp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &S.cdsl,
                                     .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    VkPipelineLayoutCreateInfo mp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &S.mdsl};
    return !vkCreatePipelineLayout(g_vk.dev, &cp, NULL, &S.cpl) && !vkCreatePipelineLayout(g_vk.dev, &mp, NULL, &S.mpl);
}

static bool ready(void) {
    if (S.state) return S.state > 0;
    uint64_t t0 = plat_now_ns();
    if (!layouts()) return fail("its descriptor layouts were refused");
    S.cap = pipeline(s2nfg_cap_spv, sizeof s2nfg_cap_spv, S.cpl, -1);
    S.pre = pipeline(s2nfg_spv, sizeof s2nfg_spv, S.mpl, 0);
    S.comp = pipeline(s2nfg_spv, sizeof s2nfg_spv, S.mpl, 1);
    S.gain = pipeline(s2nfg_spv, sizeof s2nfg_spv, S.mpl, 2);
    if (!S.cap || !S.pre || !S.comp || !S.gain) return fail("the GPU's driver refused its shaders");
    S.dump_left = (int)envf("LARECOMP_S2NFG_DUMP", 0);
    S.state = 1;
    LOG("[s2nfg] ready in %.1f ms: %s\n", (plat_now_ns() - t0) / 1e6,
        vk_nfg_after() ? "extrapolation (the generated frame after the game's)" : "interpolation (before it, a frame of latency)");
    return true;
}

// The work size, and what is kept at it: for the scene whose depth is iw x ih. The network was made for 640x360, and the
// training frames are at it; without them the depth is kept at its own size (at most NW x NH) and follows the Internal
// resolution: at 640x360 the outlines of near things were steps of 4 pixels in a 2400x1080 picture (POCO, 2026-12-21)
static bool sized(uint32_t iw, uint32_t ih) {
    enum { NW = 1280, NH = 544 };
    static bool native;
    uint32_t ww = S.ww, wh = S.wh;
    if (!S.a) {
        const char *e = getenv("LARECOMP_S2NFG_SIZE"), *w8 = getenv("LARECOMP_S2NFG_WEIGHTS"), *npu = getenv("LARECOMP_S2NFG_NPU");
        unsigned w = 0, h = 0;
        ww = 640, wh = 360;
        if (e && sscanf(e, "%ux%u", &w, &h) == 2 && w >= 64 && h >= 64 && w <= 1920 && h <= 1088) ww = (w + 7) & ~7u, wh = (h + 7) & ~7u;
        else native = !(w8 && *w8) && !(npu && atoi(npu)) && !S.dump_left;
        VkDeviceSize px = native ? NW * NH : (VkDeviceSize)ww * wh;
        if (!buffer_new(px * 8, &S.a, &S.amem) || !buffer_new(px * 4, &S.b, &S.bmem) || !buffer_new(256, &S.k, &S.kmem))
            return fail("out of memory for its buffers");
    }
    if (native) {
        double k = fmin(1, fmin((double)NW / iw, (double)NH / ih));
        ww = ((uint32_t)(iw * k) + 7) & ~7u, wh = ((uint32_t)(ih * k) + 7) & ~7u;
    }
    if (ww != S.ww || wh != S.wh) {
        static int told;
        if (told++ < 20) LOG("[s2nfg] work size %ux%u (the scene's depth: %ux%u)\n", ww, wh, iw, ih);
        S.ww = ww, S.wh = wh, S.cleared = false;  // (the mask in A is laid out by the size)
    }
    return image_for(&S.rec[S.cur].depth, ww, wh, VK_FORMAT_R32_SFLOAT,
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
}

// ---- the network on the NPU (optional)
#ifdef __ANDROID__
static void *npu_build(void *arg) {
    (void)arg;
    vk_fp_thread("s2nfg-npu");
    char why[300] = "";
    const char *weights = getenv("LARECOMP_S2NFG_WEIGHTS");
    s2_reply r = {0};
    s2_fg_bufs bm = {.h.type = S2_FG_BUFS, .abytes = (uint64_t)S.ww * S.wh * 8, .bbytes = (uint64_t)S.ww * S.wh * 4};
    s2_fg_graph gm = {.h.type = S2_FG_GRAPH, .w = S.ww, .hgt = S.wh};
    snprintf(gm.weights, sizeof gm.weights, "%s", weights ? weights : "");
    s2_hdr am = {.type = S2_ATTACH};
    S.ctl = S.exe = -1;
    for (int i = 0; i < 3 && S.ctl < 0; i++) S.ctl = npu_connect(why, sizeof why);  // (the app may still be unpacking QNN)
    bool ok = S.ctl >= 0 && npu_hello(S.ctl, &r, why, sizeof why) && npu_buf_new(&S.na, bm.abytes, why, sizeof why) &&
              npu_buf_new(&S.nb, bm.bbytes, why, sizeof why);
    if (ok) {
        int fds[2] = {S.na.fd, S.nb.fd};
        memset(S.nb.mapped, 0x80, bm.bbytes);
        ok = npu_ask(S.ctl, &bm, sizeof bm, fds, 2, &r, why, sizeof why) && npu_ask(S.ctl, &gm, sizeof gm, NULL, 0, &r, why, sizeof why);
    }
    double gmac = r.gmac, ms = r.ms;
    int trained = r.trained;
    ok = ok && (S.exe = npu_connect(why, sizeof why)) >= 0 && npu_ask(S.exe, &am, sizeof am, NULL, 0, &r, why, sizeof why);
    if (ok) npu_timeout(S.exe, 1000);  // (the render thread waits for it: a hung NPU must not hold the game)
    if (ok) LOG("[s2nfg] NPU: %s network, %.2f GMAC, compiled in %.0f ms\n", trained ? "trained" : "stand-in (its result is zero)", gmac, ms);
    else {
        LOG("[s2nfg] NPU not used: %s\n", why);
        if (S.exe >= 0) close(S.exe);
        if (S.ctl >= 0) close(S.ctl);
        S.exe = S.ctl = -1;
        npu_buf_free(&S.na), npu_buf_free(&S.nb);
    }
    atomic_store(&S.npu, ok ? 2 : -1);
    return NULL;
}
static bool npu_ready(void) {
    int st = atomic_load(&S.npu);
    if (st) return st == 2;
    char why[200];
    const char *e = getenv("LARECOMP_S2NFG_NPU"), *w = getenv("LARECOMP_S2NFG_WEIGHTS");
    if (e && *e ? !atoi(e) : !(w && *w)) { atomic_store(&S.npu, -1); return false; }
    if (!npu_offered(why, sizeof why)) { LOG("[s2nfg] NPU not used: %s\n", why); atomic_store(&S.npu, -1); return false; }
    atomic_store(&S.npu, 1);
    pthread_t th;
    if (pthread_create(&th, NULL, npu_build, NULL)) atomic_store(&S.npu, -1);
    else pthread_detach(th);
    return false;
}
// PASS 0 is recorded: run it, then the network from A into B
static void npu_run(void) {
    uint64_t t0 = plat_now_ns(), seq = vk_pending_seq();
    renderer_submit();
    vk_wait_seq(seq);
    uint64_t t1 = plat_now_ns();
    s2_hdr m = {.type = S2_FG_EXEC};
    s2_reply r;
    char why[300] = "";
    if (!npu_ask(S.exe, &m, sizeof m, NULL, 0, &r, why, sizeof why)) {
        LOG("[s2nfg] the network's run failed (%s): off, the GPU's alignment alone\n", why);
        atomic_store(&S.npu, -1);  // (its buffers stay: this frame's PASS 1 reads them)
        memset(S.nb.mapped, 0x80, S.nb.size);
    }
    S.wait_ms += (t1 - t0) / 1e6, S.npu_ms += (plat_now_ns() - t1) / 1e6;
}
#endif

// ---- the frame
bool vk_nfg_capture(void) {
    const SceneNow *s = s2_scene();
    extern bool widescreen_in_menu(void);  // (the pause menu and the map: nothing there moves with the camera)
    if (!vk_nfg_on() || !s || S.rec[S.cur].cap || S.state < 0 || widescreen_in_menu()) return false;
    uint32_t iw, ih;
    VkImageView dv = s2_scene_depth(&iw, &ih);
    if (!dv) return false;
    vk_end_pass();  // (before sized(): its images' first barriers can't be inside a pass)
    if (!ready() || !sized(iw, ih)) return false;
    Rec *c = &S.rec[S.cur];
    VkCommandBuffer cb = vk_cmd();
    vk_gp_note(cb, "s2nfg: the depth");
    vk_full_barrier(cb);
    VkDescriptorSet ds = vk_alloc_set(S.cdsl);
    VkDescriptorImageInfo ii[2] = {{vk_default_sampler(false), dv, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, view_of(&c->depth), VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet w[2];
    for (uint32_t i = 0; i < 2; i++)
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = i, .descriptorCount = 1,
                                      .descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .pImageInfo = &ii[i]};
    vkUpdateDescriptorSets(g_vk.dev, 2, w, 0, NULL);
    CapPc pc = {.wsz = {(int32_t)S.ww, (int32_t)S.wh}, .dsz = {(int32_t)fminf(s->w, (float)iw), (int32_t)fminf(s->h, (float)ih)}};
    if (pc.dsz[0] < 1) pc.dsz[0] = 1;
    if (pc.dsz[1] < 1) pc.dsz[1] = 1;
    // (a distance: at 6 near planes, as in the game this came from, the cut was 3 m here and took Link's back, nearer than
    // his legs, for the scene behind him - his upper body scattered in the generated frames; POCO, 2026-12-21)
    static float near_m = -1;
    if (near_m < 0) near_m = fmaxf(envf("LARECOMP_S2NFG_NEAR", 1), 0);
    cam_near_cut(&s->vp, s->zero_one, near_m, &pc.cut, &pc.far_d, &pc.rev);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.cap);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.cpl, 0, 1, &ds, 0, NULL);
    vkCmdPushConstants(cb, S.cpl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, S.ww / 8, S.wh / 8, 1);
    vk_full_barrier(cb);
    c->view = s->view, c->vp = s->vp, c->zo = s->zero_one, c->yup = s->yup, c->cap = true, c->sep = false;
    return true;
}

// Right after the scene's composite into b, the final image, was drawn and before the HUD is (exec.c): the scene alone
void vk_nfg_scene(TexBackend *b) {
    Rec *c = &S.rec[S.cur];
    if (S.dump_left) return;  // (the frames for training have the whole picture)
    if (S.sep_skip) { S.sep_skip--; return; }
    if (!c->cap || !b || !b->image || b->samples > 1 || b->aspect != VK_IMAGE_ASPECT_COLOR_BIT) return;
    switch (b->format) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: break;
    default: return;  // (the finished picture is taken instead, and its HUD guessed)
    }
    VkCommandBuffer cb = vk_cmd();
    if (!image_for(&c->color, b->width, b->height, b->format,  // (as it is, 10 bits: its linear light would band in 8)
                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return;
    vk_gp_note(cb, "s2nfg: the scene's copy");
    const VkImageSubresourceLayers l = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkOffset3D e = {(int32_t)b->width, (int32_t)b->height, 1};
    VkImageBlit r = {.srcSubresource = l, .srcOffsets = {{0, 0, 0}, e}, .dstSubresource = l, .dstOffsets = {{0, 0, 0}, e}};
    vk_full_barrier(cb);
    vkCmdBlitImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, c->color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
    vk_full_barrier(cb);
    c->swz = false, c->sep = true;
}

// The finished picture into the record, its bytes as they are. false: a format that can't be
static bool copy_picture(VkCommandBuffer cb, TexBackend *game, Rec *c) {
    bool raw = false, bgr = false;
    switch (game->format) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: raw = true; break;
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: raw = bgr = true; break;
    default: break;
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, game->format, &fp);
    if (!raw && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) {
        static int told;
        if (!told++) LOG("[s2nfg] the game's image (format %d) can't be copied: not generating\n", game->format);
        return false;
    }
    if (!image_for(&c->color, game->width, game->height, VK_FORMAT_R8G8B8A8_UNORM,
                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return false;
    const VkImageSubresourceLayers l = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    vk_full_barrier(cb);
    if (raw) {
        VkImageCopy r = {.srcSubresource = l, .dstSubresource = l, .extent = {game->width, game->height, 1}};
        vkCmdCopyImage(cb, game->image, VK_IMAGE_LAYOUT_GENERAL, c->color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else {
        VkOffset3D e = {(int32_t)game->width, (int32_t)game->height, 1};
        VkImageBlit r = {.srcSubresource = l, .srcOffsets = {{0, 0, 0}, e}, .dstSubresource = l, .dstOffsets = {{0, 0, 0}, e}};
        vkCmdBlitImage(cb, game->image, VK_IMAGE_LAYOUT_GENERAL, c->color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_NEAREST);
    }
    c->swz = bgr;
    return true;
}

// LARECOMP_S2NFG_DUMP: the picture and the depth at the work size with the camera, one file a frame (waits for the GPU)
static void dump(VkCommandBuffer cb, Rec *c) {
    if (!image_for(&S.small, S.ww, S.wh, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return;
    const VkImageSubresourceLayers l = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    uint64_t px = (uint64_t)S.ww * S.wh;
    vk_full_barrier(cb);
    VkImageBlit bl = {.srcSubresource = l, .srcOffsets = {{0, 0, 0}, {(int32_t)c->color.width, (int32_t)c->color.height, 1}},
                      .dstSubresource = l, .dstOffsets = {{0, 0, 0}, {(int32_t)S.ww, (int32_t)S.wh, 1}}};
    vkCmdBlitImage(cb, c->color.image, VK_IMAGE_LAYOUT_GENERAL, S.small.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
    vk_full_barrier(cb);
    VkSpan out = vk_readback(px * 8);
    VkBufferImageCopy r = {.bufferOffset = out.off, .imageSubresource = l, .imageExtent = {S.ww, S.wh, 1}};
    vkCmdCopyImageToBuffer(cb, S.small.image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &r);
    r.bufferOffset = out.off + px * 4;
    vkCmdCopyImageToBuffer(cb, c->depth.image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &r);
    renderer_flush();
    vk_readback_ready(px * 8);
    const char *dir = getenv("LARECOMP_S2NFG_DUMP_DIR");
    if (!dir || !*dir) dir = "s2nfgdump";
    if (!S.dump_n) mkdir(dir, 0770);
    char path[600];
    uint32_t serial = (uint32_t)renderer_present_count();
    snprintf(path, sizeof path, "%s/nfg-%08u.bin", dir, serial);
    FILE *f = fopen(path, "wb");
    if (!f) { LOG("[s2nfg] %s can't be written: the dump stops\n", path); S.dump_left = 0; return; }
    uint32_t ver = 2;
    int32_t hd[6] = {(int32_t)S.ww, (int32_t)S.wh, c->zo, c->yup, c->swz, (int32_t)serial};
    fwrite("NFGD", 1, 4, f), fwrite(&ver, 4, 1, f), fwrite(hd, 4, 6, f), fwrite(c->vp.m, 8, 16, f);
    size_t n = fwrite(out.ptr, 1, px * 8, f);
    if (fclose(f) || n != px * 8) { LOG("[s2nfg] %s was not written whole (disk full?): the dump stops\n", path); S.dump_left = 0; return; }
    S.dump_n++, S.dump_left--;
    if (S.dump_n == 1 || !S.dump_left) LOG("[s2nfg] %d training frames in %s\n", S.dump_n, dir);
}

// The game's frame interval, the median of the last 8 (0: not steady yet: a load, a menu, the first frames)
static double interval_ns(void) {
    uint64_t now = plat_now_ns(), d = S.last_ns ? now - S.last_ns : 0;
    S.last_ns = now;
    if (!d || d > 150000000ull) { S.ndt = 0; return 0; }
    S.dt[S.ndt++ % 8] = d;
    if (S.ndt < 5) return 0;
    uint64_t s[8];
    unsigned n = S.ndt < 8 ? S.ndt : 8;
    for (unsigned i = 0; i < n; i++) {
        unsigned j = i;
        for (; j && s[j - 1] > S.dt[i]; j--) s[j] = s[j - 1];
        s[j] = S.dt[i];
    }
    return (double)s[n / 2];
}

static void pass(VkCommandBuffer cb, VkPipeline p, const NfgPc *pc, Rec *n, Rec *o, TexBackend *full, VkBuffer a, VkBuffer b, uint32_t w, uint32_t h) {
    VkDescriptorSet ds = vk_alloc_set(S.mdsl);
    VkSpan u = vk_transient_copy(pc, sizeof *pc, 256);
    VkDescriptorImageInfo ii[7] = {{vk_default_sampler(true), view_of(&n->color), VK_IMAGE_LAYOUT_GENERAL},
                                   {vk_default_sampler(true), view_of(&o->color), VK_IMAGE_LAYOUT_GENERAL},
                                   {vk_default_sampler(false), view_of(&n->depth), VK_IMAGE_LAYOUT_GENERAL},
                                   {vk_default_sampler(false), view_of(&o->depth), VK_IMAGE_LAYOUT_GENERAL},
                                   {0}, {0}, {VK_NULL_HANDLE, view_of(&S.out), VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bi[8] = {[4] = {a, 0, VK_WHOLE_SIZE}, [5] = {b, 0, VK_WHOLE_SIZE}, [7] = {u.buf, u.off, sizeof *pc}};
    const VkDescriptorImageInfo fi = {vk_default_sampler(true), view_of(full), VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo ki = {S.k, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr[10];
    for (uint32_t i = 0; i < 8; i++)
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = i, .descriptorCount = 1,
                                       .descriptorType = i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i < 6 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                                         : i == 6 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                       .pImageInfo = i < 4 || i == 6 ? &ii[i] : NULL, .pBufferInfo = i == 4 || i == 5 || i == 7 ? &bi[i] : NULL};
    wr[8] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 8, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &fi};
    wr[9] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 9, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &ki};
    vkUpdateDescriptorSets(g_vk.dev, 10, wr, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, S.mpl, 0, 1, &ds, 0, NULL);
    vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    vk_full_barrier(cb);
}

static int none(int why) {
    S.none[why]++;
    S.generating = 0;
    return 0;
}

// What generate() decided and vk_nfg_record() records
static struct { NfgPc pc; Rec *n, *o; TexBackend *full; bool on; } P;

// LARECOMP_S2NFG_SHOTS=<count>:<first>: from the <first>th generated frame on, <count> of them, the game's frames they
// were made from and those frames' scenes without the HUD, kept in memory (the game goes on at nearly its speed), then written as PNG into LARECOMP_S2NFG_DUMP_DIR.
// Only frames whose camera turned by more than 0.01 radians since the one before
static void shots(VkCommandBuffer cb, Rec *n) {
    enum { MAX = 16 };
    static int count = -1, first, got;
    static uint8_t *px[MAX][3];
    static uint32_t w, h;
    if (count < 0) {
        const char *e = getenv("LARECOMP_S2NFG_SHOTS");
        count = 0;
        if (e && sscanf(e, "%d:%d", &count, &first) < 1) count = 0;
        if (count > MAX) count = MAX;
    }
    if (!count || got >= count || S.gens < (uint64_t)first) return;
    const Rec *o = n == &S.rec[0] ? &S.rec[1] : &S.rec[0];
    if (!cam_cut(&n->view, &o->view, 1e9, 0.01)) return;  // (only while the camera turns)
    if (!got) w = S.out.width, h = S.out.height;
    uint64_t size = (uint64_t)w * h * 4;
    if (S.out.width != w || S.out.height != h) return;
    const TexBackend *t[3] = {P.full, &S.out, &n->color};
    static uint8_t *dp[MAX];
    static uint32_t dw[MAX], dh[MAX];
    const uint64_t dsize = (uint64_t)n->depth.width * n->depth.height * 4;
    VkSpan rb = vk_readback(size * 3 + dsize);
    for (int i = 0; i < 3; i++) {
        VkBufferImageCopy r = {.bufferOffset = rb.off + size * (uint64_t)i, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, t[i]->image, VK_IMAGE_LAYOUT_GENERAL, rb.buf, 1, &r);
    }
    VkBufferImageCopy dr = {.bufferOffset = rb.off + size * 3, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .imageExtent = {n->depth.width, n->depth.height, 1}};
    vkCmdCopyImageToBuffer(cb, n->depth.image, VK_IMAGE_LAYOUT_GENERAL, rb.buf, 1, &dr);
    renderer_flush();
    vk_readback_ready(size * 3 + dsize);
    dw[got] = n->depth.width, dh[got] = n->depth.height;
    if ((dp[got] = malloc(dsize))) {  // (as grey: 1 / distance, white at 6 near planes)
        const float *z = (const float *)((const uint8_t *)rb.ptr + size * 3), inf = cam_depth_inf(&n->vp, n->zo);
        for (uint64_t j = 0; j < dsize / 4; j++) memset(dp[got] + j * 4, (int)fminf(255, 255 * 6 * fabsf(z[j] - inf)), 4), dp[got][j * 4 + 3] = 255;
    }
    for (int i = 0; i < 3; i++)
        if ((px[got][i] = malloc(size))) memcpy(px[got][i], (uint8_t *)rb.ptr + size * (uint64_t)i, size);
    if (++got < count) return;
    const char *dir = getenv("LARECOMP_S2NFG_DUMP_DIR");
    if (!dir || !*dir) dir = "s2nfgdump";
    mkdir(dir, 0770);
    for (int k = 0; k < count; k++) {
        char path[600];
        snprintf(path, sizeof path, "%s/shot-%02d-depth.png", dir, k);
        if (dp[k]) vk_save_png(path, dp[k], dw[k], dh[k]), free(dp[k]), dp[k] = NULL;
        for (int i = 0; i < 3; i++) {
            uint8_t *p = px[k][i];
            if (!p) continue;
            for (uint64_t j = 0; j < size; j += 4) {
                if (i == 2 && n->color.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
                    uint32_t v;
                    memcpy(&v, p + j, 4);
                    p[j] = (uint8_t)(v >> 2), p[j + 1] = (uint8_t)(v >> 12), p[j + 2] = (uint8_t)(v >> 22);
                }
                if (n->swz && !i) { uint8_t v = p[j]; p[j] = p[j + 2], p[j + 2] = v; }
                p[j + 3] = 255;
            }
            snprintf(path, sizeof path, "%s/shot-%02d-%s.png", dir, k, i == 2 ? "scene" : i ? "gen" : "game");
            vk_save_png(path, p, w, h);
            free(p), px[k][i] = NULL;
        }
    }
}

static int generate(TexBackend *game, TexBackend **gen, uint64_t *hold_ns, uint64_t vsync_ns) {
    double dt = interval_ns();
    Rec *n = &S.rec[S.cur], *o = &S.rec[S.cur ^ 1];
    n->ok = false;
    S.no_room = 0;
    if (!n->cap) return none(NG_NOREC);  // (no 3D scene this frame: a menu, a movie, a load)
    if (!game || !game->image || game->aspect != VK_IMAGE_ASPECT_COLOR_BIT || game->samples > 1 || !game->width || !game->height)
        return none(NG_NOREC);
    VkCommandBuffer cb = vk_cmd();
    vk_gp_note(cb, "s2nfg: the picture's copy");
    // (the HUD is known apart when the scene's own copy fits the finished picture)
    const bool had = n->sep;
    n->sep = n->sep && !S.dump_left && n->color.width == game->width && n->color.height == game->height &&
             (game->format == VK_FORMAT_R8G8B8A8_UNORM || game->format == VK_FORMAT_B8G8R8A8_UNORM);
    if (had && !n->sep) S.sep_skip = 60;  // (not one remade image after the other: tried again in a second)
    if (!n->sep && !copy_picture(cb, game, n)) return none(NG_SIZE);
    n->ok = true;
    if (S.dump_left > 0) { dump(cb, n); S.generating = 0; return 0; }
    if (!o->ok) return none(NG_NOPREV);
    if (o->color.width != n->color.width || o->color.height != n->color.height || o->swz != n->swz || o->sep != n->sep || o->zo != n->zo || o->yup != n->yup)
        return none(NG_SIZE);
    if (!dt) return none(NG_PACE);
    // (one image a refresh: 30 fps on 60 Hz leaves room for one more, 45 doesn't; device.c asks for a faster refresh)
    if (vsync_ns && dt / (double)vsync_ns < 1.9) { S.no_room = 1; return none(NG_ROOM); }
    // The two frames of one camera that moved: 8 m or 35 degrees in a frame is another place or another camera
    if (cam_cut(&n->view, &o->view, 8, 0.6)) return none(NG_CUT);
    bool after = vk_nfg_after();
    CamM4 g;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double a = n->vp.m[i][j], b = o->vp.m[i][j];
            g.m[i][j] = after ? a + 0.5 * (a - b) : 0.5 * (a + b);
        }
    static float strength, move, diff;
    static int guard = -1, dbg;
    if (guard < 0) {
        strength = envf("LARECOMP_S2NFG_STRENGTH", 1), move = envf("LARECOMP_S2NFG_HUD_MOVE", 2), diff = envf("LARECOMP_S2NFG_HUD_DIFF", 0.02f);
        dbg = (int)envf("LARECOMP_S2NFG_DEBUG", 0), guard = envf("LARECOMP_S2NFG_GUARD", 1) != 0;
    }
    NfgPc pc = {.wsz = {(int32_t)S.ww, (int32_t)S.wh}, .fsz = {(int32_t)game->width, (int32_t)game->height}, .yup = n->yup, .swz = n->swz,
                .dbg = dbg, .guard = guard, .prior = after ? 0 : 0.5f, .strength = strength, .hudmove = move, .huddiff = diff,
                .zinf = cam_depth_inf(&n->vp, n->zo), .zo = n->zo, .sep = n->sep};
    if (!cam_reproj(&n->vp, &g, n->zo, pc.r0) || !cam_reproj(&o->vp, &g, o->zo, pc.r1) || !cam_reproj(&n->vp, &o->vp, n->zo, pc.rnp))
        return none(NG_CUT);
    if (!image_for(&S.out, game->width, game->height, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return none(NG_SIZE);
    P.pc = pc, P.n = n, P.o = o, P.full = n->sep ? game : &n->color, P.on = true;
    if (!after) vk_nfg_record();
    *gen = &S.out;
    *hold_ns = (uint64_t)(dt / 2);
    if (!S.generating) {
        static int nlog;
        if (nlog++ < 20) LOG("[s2nfg] generating (game frame interval %.1f ms, screen %.1f ms)\n", dt / 1e6, vsync_ns / 1e6);
    }
    S.generating = 1;
    S.gens++;
    return 1;
}

// The generated frame's GPU work. In extrapolation it is recorded after the game's own frame was presented (device.c), so
// that frame waits for none of it; in interpolation the generated frame is shown first, and vk_nfg_frame records it
void vk_nfg_record(void) {
    if (!P.on) return;
    P.on = false;
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    const NfgPc pc = P.pc;
    Rec *n = P.n, *o = P.o;
    VkBuffer a = S.a, b = S.b;
    if (!S.cleared) {  // (the HUD mask starts empty; the result: a residual of zero)
        vkCmdFillBuffer(cb, S.a, 0, VK_WHOLE_SIZE, 0);
        vkCmdFillBuffer(cb, S.b, 0, VK_WHOLE_SIZE, 0x80808080u);
        vkCmdFillBuffer(cb, S.k, 0, VK_WHOLE_SIZE, 0);  // (no gain yet)
        S.cleared = true;
    }
    bool npu = false;
#ifdef __ANDROID__
    npu = npu_ready();
    if (npu) {
        a = S.na.buf, b = S.nb.buf;
        if (!S.npu_cleared) vkCmdFillBuffer(cb, a, 0, VK_WHOLE_SIZE, 0), S.npu_cleared = true;
    }
#endif
    vk_full_barrier(cb);
    vk_gp_note(cb, "s2nfg: the alignment");
    if (n->sep) pass(cb, S.gain, &pc, n, o, P.full, a, b, 8, 8);
    if (npu || !n->sep) pass(cb, S.pre, &pc, n, o, P.full, a, b, S.ww, S.wh);  // (else nothing reads what it makes)
#ifdef __ANDROID__
    if (npu) {
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                               .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
        npu_run();       // (B's bytes are written before the submission that reads them: visible to it)
        cb = vk_cmd();
    }
#endif
    vk_gp_note(cb, "s2nfg: the generated frame");
    pass(cb, S.comp, &pc, n, o, P.full, a, b, S.out.width, S.out.height);
    shots(cb, n);
}

// For the game frame in `game`: the frame to show with it (gen[0], before or after it: vk_nfg_after) and how long after
// the first of the two the second is due (*hold_ns); 0 when none. Records into the frame's command buffer (vk_cmd).
int vk_nfg_frame(TexBackend *game, TexBackend **gen, uint64_t *hold_ns, uint64_t vsync_ns) {
    *hold_ns = 0;
    P.on = false;
    if (!vk_nfg_on() || !ready()) {
        image_free(&S.rec[0].color), image_free(&S.rec[1].color), image_free(&S.out);  // (some 25 MB at 1080p)
        image_free(&S.rec[0].depth), image_free(&S.rec[1].depth);
        S.generating = 0, S.rec[0].ok = S.rec[1].ok = S.rec[0].cap = S.rec[1].cap = false;
        return 0;
    }
    int ng = generate(game, gen, hold_ns, vsync_ns);
    S.cur ^= 1;
    S.rec[S.cur].cap = S.rec[S.cur].sep = false;  // (the older record: the next frame's now)
    if (++S.logged % 1800 == 0) {
        LOG("[s2nfg] %llu generated; game frames without one: no scene %llu, first %llu, size %llu, cut %llu, unsteady %llu, no room %llu\n",
            (unsigned long long)S.gens, (unsigned long long)S.none[NG_NOREC], (unsigned long long)S.none[NG_NOPREV],
            (unsigned long long)S.none[NG_SIZE], (unsigned long long)S.none[NG_CUT], (unsigned long long)S.none[NG_PACE],
            (unsigned long long)S.none[NG_ROOM]);
#ifdef __ANDROID__
        if (atomic_load(&S.npu) == 2 && S.gens) LOG("[s2nfg] NPU: %.2f ms a generated frame, after %.2f ms waiting for the GPU\n",
                                                    S.npu_ms / (double)S.gens, S.wait_ms / (double)S.gens);
#endif
    }
    return ng;
}

int vk_nfg_status(const char **why) {
    if (g_vk.hdr_active && g_settings.lsfg && g_settings.fg_engine == FG_S2NFG) {
        if (why) *why = "disabled while HDR output is active";
        return -1;
    }
    bool on = vk_nfg_on();
    if (why) *why = S.state < 0 ? S.reason : !on ? "off" : S.generating ? "generating" : S.no_room ? "no room" : "on, waiting for the game's 3D scene";
    return S.state < 0 ? -1 : !on ? 0 : S.generating ? 1 : S.no_room ? 3 : 2;
}

int vk_framegen_status(const char **why) {
    extern int vk_fg_status(const char **why);
    return vk_nfg_on() || g_settings.fg_engine == FG_S2NFG ? vk_nfg_status(why) : vk_fg_status(why);
}
