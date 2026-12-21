// Rendering without VK_KHR_dynamic_rendering (older Vulkan 1.1/1.2 drivers, and ARM Mali r49+ where
// vkCmdBeginRendering triggers Scudo mmap/munmap churn in the driver): the renderer begins every pass
// with a VkRenderingInfo, which becomes a classic render pass here - a VkRenderPass made from the
// attachments' formats, samples, load / store operations and layouts, and a VkFramebuffer from their views,
// both kept for reuse (what yuzu, Citra and Ryujinx do throughout).
// Pipelines are made against a render pass compatible with their attachments' formats (vk_rp_compat). Every render
// pass has the same self-dependency, so any two with the same formats and samples stay compatible.
// Default on Mali r49+ (device.c); LARECOMP_NO_DYNAMIC_RENDERING=1/0 overrides.
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"

#define RP_INIT_CAP 1024       // (power of two; grows on > 50% load)
#define FB_MAX 8192            // (a power of two: open addressing)
#define FB_VIEWS 9             // 8 colors and a depth / stencil
#define VSET_MAX 8192          // (a power of two) views some framebuffer holds, and how many

typedef struct {
    uint32_t ncolor;
    VkFormat color[8], ds;
    VkSampleCountFlagBits samples;
    uint32_t load[FB_VIEWS], store[FB_VIEWS], sload, sstore;  // (index 8: depth; VkAttachmentLoadOp / StoreOp)
    VkImageLayout layout[FB_VIEWS];
    uint8_t depth, stencil;  // the depth / stencil attachment's aspects in use
    uint8_t inputs;          // (LARECOMP_FEEDBACK_INPUT_ATT) the game's passes: colour attachments declared as input attachments too
    uint8_t pad[1];          // explicit zero tail padding for exact byte-wise key comparisons/hashing
} RpKey;

typedef struct { RpKey k; VkRenderPass rp; uint8_t used; } RpEnt;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static RpEnt *rps;
static uint32_t rp_cap;
static int nrps;

typedef struct { VkRenderPass rp; VkImageView v[FB_VIEWS]; uint32_t w, h; VkFramebuffer fb; uint8_t state; } FbEnt;  // state 1 live, 2 gone
static FbEnt fbs[FB_MAX];
static int fb_live, fb_used;  // (used: live and gone - the probes' length)
static struct { VkImageView v; uint32_t n; } vset[VSET_MAX];
static struct { VkFramebuffer fb; uint64_t seq; } *late;  // framebuffers to destroy once the GPU is past them
static _Atomic int nlate;
static int cap_late;
static int late_scan_cursor;
static bool vset_full;  // (a view didn't fit: a gone view's framebuffers are looked for in the whole table)
static __thread bool begun;  // (this thread's vk_begin_rendering began a render pass)

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull; }

// LARECOMP_FEEDBACK_INPUT_ATT=1 (experimental, off by default): fragment shaders that read a colour target their own
// render pass writes read it as an input attachment (subpassLoad) in the same subpass after a BY_REGION barrier.
// Classic render passes only (no dynamic rendering).
bool vk_feedback_input_att(void) {
    static _Atomic int env = -1;
    int enabled = atomic_load_explicit(&env, memory_order_acquire);
    if (enabled < 0) {
        const char *e = getenv("LARECOMP_FEEDBACK_INPUT_ATT");
        int selected = e && *e && atoi(e) != 0;
        int expected = -1;
        atomic_compare_exchange_strong_explicit(&env, &expected, selected,
                                                memory_order_acq_rel, memory_order_acquire);
        enabled = atomic_load_explicit(&env, memory_order_acquire);
    }
    if (!enabled || g_vk.dyn_render) return false;
    static _Atomic bool logged;
    if (!atomic_exchange_explicit(&logged, true, memory_order_relaxed))
        LOG("[vk] colour targets a pass writes are read as input attachments where a draw would end the pass (LARECOMP_FEEDBACK_INPUT_ATT)\n");
    return true;
}

static VkRenderPass make_rp(const RpKey *k) {
    VkAttachmentDescription a[FB_VIEWS];
    VkAttachmentReference cr[8], ir[8], dr = {VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
    const bool input_att = k->inputs && vk_feedback_input_att();
    uint32_t n = 0;
    for (uint32_t i = 0; i < k->ncolor; i++) {
        cr[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
        if (k->color[i] == VK_FORMAT_UNDEFINED) continue;
        a[n] = (VkAttachmentDescription){.format = k->color[i], .samples = k->samples, .loadOp = k->load[i],
                                         .storeOp = k->store[i], .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                         .initialLayout = k->layout[i], .finalLayout = k->layout[i]};
        cr[i] = (VkAttachmentReference){n++, k->layout[i]};
    }
    for (uint32_t i = 0; i < k->ncolor; i++) {
        ir[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
        if (input_att && cr[i].attachment != VK_ATTACHMENT_UNUSED) {
            if (k->layout[i] == VK_IMAGE_LAYOUT_GENERAL) ir[i] = cr[i];
            else {
                static int logged;
                if (logged++ < 4) LOG("[vk] input attachments: colour %u is in layout %d, not GENERAL: not an input attachment\n", i, (int)k->layout[i]);
            }
        }
    }
    if (k->ds != VK_FORMAT_UNDEFINED) {
        a[n] = (VkAttachmentDescription){.format = k->ds, .samples = k->samples,
                                         .loadOp = k->depth ? k->load[8] : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                         .storeOp = k->depth ? k->store[8] : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                         .stencilLoadOp = k->stencil ? k->sload : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                         .stencilStoreOp = k->stencil ? k->sstore : VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                         .initialLayout = k->layout[8], .finalLayout = k->layout[8]};
        dr = (VkAttachmentReference){n++, k->layout[8]};
    }
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = k->ncolor,
                               .pColorAttachments = cr, .pDepthStencilAttachment = &dr};
    if (input_att) sp.inputAttachmentCount = k->ncolor, sp.pInputAttachments = ir;
    // (a barrier inside the pass needs one: the attachments' writes to the fragment work after them, per region)
    const VkPipelineStageFlags fb_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                           VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkSubpassDependency dep = {.srcSubpass = 0, .dstSubpass = 0, .srcStageMask = fb_stages, .dstStageMask = fb_stages,
                               .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                               .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT};
    if (input_att) dep.dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    VkRenderPassCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = n, .pAttachments = a,
                                 .subpassCount = 1, .pSubpasses = &sp, .dependencyCount = 1, .pDependencies = &dep};
    VkRenderPass rp = VK_NULL_HANDLE;
    VkResult r = vkCreateRenderPass(g_vk.dev, &ci, NULL, &rp);
    if (r != VK_SUCCESS) LOG("[vk] render pass (%u colors, depth/stencil %d) failed: %d\n", k->ncolor, k->ds, r);
    return rp;
}

static uint32_t rp_hash(const RpKey *k) {
    _Static_assert(sizeof(RpKey) % 4 == 0, "RpKey must be a multiple of 4 bytes");
    _Static_assert(offsetof(RpKey, pad) + sizeof(((RpKey *)0)->pad) == sizeof(RpKey),
                   "RpKey must have no implicit tail padding");
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t *p = (const uint8_t *)k;
    for (size_t i = 0; i < sizeof *k; i += 4) {
        uint32_t w;
        memcpy(&w, p + i, 4);
        h = mix(h, w);
    }
    return (uint32_t)(h ^ (h >> 32));
}

static bool rp_grow(void) {  // (lock held)
    uint32_t old_cap = rp_cap;
    uint32_t ncap = old_cap ? old_cap * 2u : RP_INIT_CAP;
    if (ncap < old_cap) return false;
    RpEnt *ntab = calloc(ncap, sizeof *ntab);
    if (!ntab) return false;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < old_cap; i++) {
        if (!rps[i].used) continue;
        uint32_t s = rp_hash(&rps[i].k) & mask;
        while (ntab[s].used) s = (s + 1u) & mask;
        memcpy(&ntab[s].k, &rps[i].k, sizeof ntab[s].k);
        ntab[s].rp = rps[i].rp;
        ntab[s].used = 1;
    }
    free(rps);
    rps = ntab;
    rp_cap = ncap;
    if (old_cap > 0)
        LOG("[vk] render passes (no dynamic rendering): grew table %u -> %u (%d entries)\n", old_cap, ncap, nrps);
    return true;
}

static VkRenderPass get_rp(const RpKey *k) {  // (lock held)
    if (!rps && !rp_grow()) return VK_NULL_HANDLE;
    uint32_t s0 = rp_hash(k);
    uint32_t mask = rp_cap - 1u;
    uint32_t free_slot = ~0u;
    for (uint32_t i = 0; i < rp_cap; i++) {
        uint32_t s = (s0 + i) & mask;
        if (!rps[s].used) { free_slot = s; break; }
        if (!memcmp(&rps[s].k, k, sizeof *k)) return rps[s].rp;
    }
    if (((uint64_t)(uint32_t)nrps + 1ull) * 2ull > rp_cap) {
        if (rp_grow()) {
            mask = rp_cap - 1u;
            free_slot = s0 & mask;
            while (rps[free_slot].used) free_slot = (free_slot + 1u) & mask;
        }
    }
    if (free_slot == ~0u || (uint32_t)nrps + 1u >= rp_cap) {
        static _Atomic bool full_logged;
        if (!atomic_exchange_explicit(&full_logged, true, memory_order_relaxed))
            LOG("[vk] render passes (no dynamic rendering): table full at %d entries, dropping pass\n", nrps);
        return VK_NULL_HANDLE;
    }
    VkRenderPass rp = make_rp(k);
    if (!rp) return VK_NULL_HANDLE;
    memcpy(&rps[free_slot].k, k, sizeof *k);
    rps[free_slot].rp = rp;
    rps[free_slot].used = 1;
    nrps++;
    static int logged;
    if (logged < 8) {
        logged++;
        LOG("[vk] render passes (no dynamic rendering): %d\n", nrps);
    }
    return rp;
}

VkRenderPass vk_rp_compat(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples) {
    return vk_rp_compat_ex(ncolor, colors, depth, stencil, samples, false);
}
VkRenderPass vk_rp_compat_ex(uint32_t ncolor, const VkFormat *colors, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples,
                             bool inputs) {
    if (g_vk.dyn_render) return VK_NULL_HANDLE;
    RpKey k;
    memset(&k, 0, sizeof k);  // (padding too: keys compare as bytes)
    k.inputs = inputs && vk_feedback_input_att();
    k.ncolor = ncolor > 8 ? 8 : ncolor;
    for (uint32_t i = 0; i < k.ncolor; i++) k.color[i] = colors ? colors[i] : VK_FORMAT_UNDEFINED;
    k.ds = depth != VK_FORMAT_UNDEFINED ? depth : stencil;
    k.depth = depth != VK_FORMAT_UNDEFINED, k.stencil = stencil != VK_FORMAT_UNDEFINED;
    k.samples = samples ? samples : VK_SAMPLE_COUNT_1_BIT;
    for (int i = 0; i < FB_VIEWS; i++) k.load[i] = VK_ATTACHMENT_LOAD_OP_LOAD, k.store[i] = VK_ATTACHMENT_STORE_OP_STORE, k.layout[i] = VK_IMAGE_LAYOUT_GENERAL;
    k.sload = VK_ATTACHMENT_LOAD_OP_LOAD, k.sstore = VK_ATTACHMENT_STORE_OP_STORE;
    pthread_mutex_lock(&lock);
    VkRenderPass rp = get_rp(&k);
    pthread_mutex_unlock(&lock);
    return rp;
}

// ---- framebuffers
static uint32_t vset_slot(VkImageView v) {
    uint32_t h = (uint32_t)(mix(0xcbf29ce484222325ull, (uint64_t)(uintptr_t)v) >> 17);
    for (uint32_t i = 0; i < VSET_MAX; i++) {
        uint32_t s = (h + i) & (VSET_MAX - 1);
        if (vset[s].v == v || !vset[s].v) return s;
    }
    return ~0u;
}

static void destroy_late(VkFramebuffer fb) {  // (lock held) once the work submitted so far is done
    int n = atomic_load_explicit(&nlate, memory_order_relaxed);
    if (n == cap_late) {
        if (cap_late > INT_MAX / 2) return;
        int ncap = cap_late ? cap_late * 2 : 256;
        if ((size_t)ncap > SIZE_MAX / sizeof *late) {
            static _Atomic bool overflow_log;
            if (!atomic_exchange_explicit(&overflow_log, true, memory_order_relaxed))
                LOG("[vk] framebuffers (no dynamic rendering): deferred destroy queue size overflow\\n");
            return;
        }
        void *nl = realloc(late, (size_t)ncap * sizeof *late);
        if (!nl) {
            static _Atomic bool oom_log;
            if (!atomic_exchange_explicit(&oom_log, true, memory_order_relaxed))
                LOG("[vk] framebuffers (no dynamic rendering): deferred destroy queue OOM\n");
            return;
        }
        late = nl;
        cap_late = ncap;
    }
    late[n].fb = fb;
    late[n].seq = vk_pending_seq();
    atomic_store_explicit(&nlate, n + 1, memory_order_release);
}

static void drop_all(void) {  // (lock held) the table full: every framebuffer goes, once the GPU is past it
    for (int i = 0; i < FB_MAX; i++)
        if (fbs[i].state == 1) destroy_late(fbs[i].fb);
    memset(fbs, 0, sizeof fbs);
    memset(vset, 0, sizeof vset);
    vset_full = false;
    fb_live = fb_used = 0;
    LOG("[vk] framebuffers (no dynamic rendering): table full, made again\n");
}

static VkFramebuffer get_fb(VkRenderPass rp, const VkImageView *v, uint32_t nv, uint32_t w, uint32_t h, bool *made) {  // (lock held)
    *made = false;
    FbEnt want;
    memset(&want, 0, sizeof want);
    want.rp = rp, want.w = w, want.h = h;
    memcpy(want.v, v, nv * sizeof *v);
    uint64_t hh = mix(mix(0xcbf29ce484222325ull, (uint64_t)(uintptr_t)rp), ((uint64_t)w << 32) | h);
    for (uint32_t i = 0; i < nv; i++) hh = mix(hh, (uint64_t)(uintptr_t)v[i]);
    uint32_t s0 = (uint32_t)(hh >> 20), free_slot = ~0u;
    for (uint32_t i = 0; i < FB_MAX; i++) {
        FbEnt *e = &fbs[(s0 + i) & (FB_MAX - 1)];
        if (!e->state) { if (free_slot == ~0u) free_slot = (s0 + i) & (FB_MAX - 1); break; }
        if (e->state == 2) { if (free_slot == ~0u) free_slot = (s0 + i) & (FB_MAX - 1); continue; }
        if (e->rp == rp && e->w == w && e->h == h && !memcmp(e->v, want.v, sizeof want.v)) return e->fb;
    }
    if (fb_used >= FB_MAX * 3 / 4) { drop_all(); free_slot = s0 & (FB_MAX - 1); }
    VkFramebufferCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = nv,
                                  .pAttachments = v, .width = w, .height = h, .layers = 1};
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkResult r = vkCreateFramebuffer(g_vk.dev, &ci, NULL, &fb);
    if (r != VK_SUCCESS) {
        LOG("[vk] framebuffer %ux%u (%u views) failed: %d\n", w, h, nv, r);
        return VK_NULL_HANDLE;
    }
    *made = true;
    FbEnt *e = &fbs[free_slot];
    if (!e->state) fb_used++;
    *e = want;
    e->fb = fb, e->state = 1;
    fb_live++;
    for (uint32_t i = 0; i < nv; i++) {
        uint32_t s = vset_slot(v[i]);
        if (s == ~0u) { vset_full = true; continue; }
        vset[s].v = v[i];
        vset[s].n++;
    }
    return fb;
}

// A view is gone (textures.c vk_collect_dead: the GPU is past its last use, and so past every framebuffer holding it)
void vk_rp_forget_view(VkImageView v) {
    if (g_vk.dyn_render || !v) return;
    VkFramebuffer ready[FB_MAX];
    int nready = 0;
    pthread_mutex_lock(&lock);
    uint32_t s = vset_slot(v);
    if (vset_full || (s != ~0u && vset[s].v == v && vset[s].n)) {
        for (int i = 0; i < FB_MAX; i++) {
            FbEnt *e = &fbs[i];
            if (e->state != 1) continue;
            bool has = false;
            for (int j = 0; j < FB_VIEWS && !has; j++) has = e->v[j] == v;
            if (!has) continue;
            ready[nready++] = e->fb;
            for (int j = 0; j < FB_VIEWS; j++) {  // (the other views' counts)
                if (!e->v[j] || e->v[j] == v) continue;
                uint32_t o = vset_slot(e->v[j]);
                if (o != ~0u && vset[o].v == e->v[j] && vset[o].n) vset[o].n--;
            }
            e->state = 2;
            fb_live--;
        }
        if (s != ~0u && vset[s].v == v) vset[s].n = 0;  // (the slot stays taken: other views' probes run through it)
    }
    pthread_mutex_unlock(&lock);

    // The caller has already established that the GPU is past every framebuffer holding this view.
    for (int i = 0; i < nready; i++)
        vkDestroyFramebuffer(g_vk.dev, ready[i], NULL);
}

// The framebuffers dropped with a full table, destroyed once the GPU is past them (textures.c vk_collect_dead)
void vk_rp_collect(uint64_t done) {
    if (g_vk.dyn_render || !atomic_load_explicit(&nlate, memory_order_acquire)) return;
    enum { LATE_SCAN_BUDGET = 256, LATE_DESTROY_BUDGET = 64 };
    VkFramebuffer ready[LATE_DESTROY_BUDGET];
    int nready = 0;
    pthread_mutex_lock(&lock);
    int n = atomic_load_explicit(&nlate, memory_order_relaxed);
    int scan_limit = n < LATE_SCAN_BUDGET ? n : LATE_SCAN_BUDGET;
    for (int scanned = 0; scanned < scan_limit && n > 0 && nready < LATE_DESTROY_BUDGET; scanned++) {
        if (late_scan_cursor >= n) late_scan_cursor = 0;
        if (late[late_scan_cursor].seq <= done) {
            ready[nready++] = late[late_scan_cursor].fb;
            late[late_scan_cursor] = late[--n];
            if (late_scan_cursor >= n) late_scan_cursor = 0;
        } else {
            late_scan_cursor++;
            if (late_scan_cursor >= n) late_scan_cursor = 0;
        }
    }
    atomic_store_explicit(&nlate, n, memory_order_release);
    pthread_mutex_unlock(&lock);

    for (int i = 0; i < nready; i++)
        vkDestroyFramebuffer(g_vk.dev, ready[i], NULL);
}

// ---- the last passes begun (vk.h vk_pass_ring_dump): a crash inside the driver's begin names only the driver's own
// frames. Maleoon's 920C crashed there on entering the world whatever the depth format (#240), the 920 after its
// driver said "info.imageViews[0] = null" (#301): which attachments, which slots without a view, after which feedback.
typedef struct {
    uint64_t no;  // (this thread's pass count)
    VkFormat color[8], ds;
    uint32_t w, h, x, y, layers, samples, dup_null;
    uint8_t ncolor, view[8], load[8], store[8], dview, sview, dload, sload, sstore, dstore, dyn, state;  // state 1: in the begin
    uint8_t fbnew;      // (render passes: its framebuffer made for it, not found made)
    uint64_t fb, rp;    // (render passes: the handles)
    int8_t nfb, ninpl;
} PassRec;
static __thread PassRec ring[8];
static __thread uint64_t ring_no;
static __thread struct { uint32_t dup_null; int8_t nfb, ninpl; bool set; } ring_next;
static _Atomic int ring_on = -1;

static bool pass_ring_on(void) {
    int enabled = atomic_load_explicit(&ring_on, memory_order_acquire);
    if (enabled < 0) {
        const char *e = getenv("LARECOMP_PASS_RING");
        // (on by default for Maleoon, and for Mali on render passes: the G52 crashed in vkCmdBeginRenderPass after the map,
        // "accessing 0x28" like the Maleoon's, #707)
        int selected = e && *e ? atoi(e) != 0 : g_vk.props.vendorID == 0x19e5 || (g_vk.props.vendorID == 0x13b5 && !g_vk.dyn_render);
        int expected = -1;
        bool published = atomic_compare_exchange_strong_explicit(&ring_on, &expected, selected,
                                                                  memory_order_acq_rel, memory_order_acquire);
        enabled = atomic_load_explicit(&ring_on, memory_order_acquire);
        if (published && enabled)
            LOG("[vk] pass ring on: a crash report names the last 8 passes each thread began\n");
    }
    return enabled > 0;
}

void vk_pass_ring_note(uint32_t dup_null, int nfeedback, int ninplace) {
    if (!pass_ring_on()) return;
    ring_next.dup_null = dup_null, ring_next.nfb = (int8_t)nfeedback, ring_next.ninpl = (int8_t)ninplace, ring_next.set = true;
}

static void ring_describe(const PassRec *r, char *s, size_t n) {
    static const char lo[] = "LCD", so[] = "SD";  // (VkAttachmentLoadOp 0-2: load, clear, don't care; StoreOp 0-1)
#define OPC(t, v) ((v) < sizeof t - 1 ? t[v] : '?')
    size_t k = (size_t)snprintf(s, n, "#%llu %s %ux%u at %u,%u layers %u samples %u, %u colors:", (unsigned long long)r->no,
                                r->dyn ? "dynamic" : "render pass", r->w, r->h, r->x, r->y, r->layers, r->samples, r->ncolor);
    for (uint32_t i = 0; i < r->ncolor && i < 8 && k < n; i++)
        k += (size_t)(r->view[i] ? snprintf(s + k, n - k, " %u:fmt %d %c%c", i, (int)r->color[i], OPC(lo, r->load[i]), OPC(so, r->store[i]))
                                 : snprintf(s + k, n - k, " %u:NO VIEW (fmt %d)", i, (int)r->color[i]));
    if (k < n) k += (size_t)snprintf(s + k, n - k, "; depth %s fmt %d %c%c, stencil %s %c%c", r->dview ? "view" : "-", (int)r->ds,
                                     OPC(lo, r->dload), OPC(so, r->dstore), r->sview ? "view" : "-", OPC(lo, r->sload), OPC(so, r->sstore));
    if (k < n && !r->dyn && r->fb)
        k += (size_t)snprintf(s + k, n - k, "; framebuffer %#llx (%s) render pass %#llx", (unsigned long long)r->fb,
                              r->fbnew ? "new" : "kept", (unsigned long long)r->rp);
    if (k < n && r->nfb >= 0)
        snprintf(s + k, n - k, "; same image twice, unbound %#x; feedback copies %d, in place %d", r->dup_null, r->nfb, r->ninpl);
#undef OPC
}

static PassRec *ring_record(const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format, VkSampleCountFlagBits samples) {
    PassRec *r = &ring[ring_no & 7];
    memset(r, 0, sizeof *r);
    r->no = ++ring_no;
    r->dyn = g_vk.dyn_render;
    r->w = ri->renderArea.extent.width, r->h = ri->renderArea.extent.height;
    r->x = (uint32_t)ri->renderArea.offset.x, r->y = (uint32_t)ri->renderArea.offset.y;
    r->layers = ri->layerCount, r->samples = samples;
    r->ncolor = (uint8_t)(ri->colorAttachmentCount > 8 ? 8 : ri->colorAttachmentCount);
    uint32_t noview = 0;
    for (uint32_t i = 0; i < r->ncolor; i++) {
        const VkRenderingAttachmentInfo *a = &ri->pColorAttachments[i];
        r->color[i] = colors ? colors[i] : VK_FORMAT_UNDEFINED;
        r->view[i] = a->imageView != VK_NULL_HANDLE;
        r->load[i] = (uint8_t)a->loadOp, r->store[i] = (uint8_t)a->storeOp;
        if (!r->view[i]) noview |= 1u << i;
    }
    r->ds = ds_format;
    if (ri->pDepthAttachment) r->dview = ri->pDepthAttachment->imageView != VK_NULL_HANDLE, r->dload = (uint8_t)ri->pDepthAttachment->loadOp,
                              r->dstore = (uint8_t)ri->pDepthAttachment->storeOp;
    if (ri->pStencilAttachment) r->sview = ri->pStencilAttachment->imageView != VK_NULL_HANDLE,
                                r->sload = (uint8_t)ri->pStencilAttachment->loadOp, r->sstore = (uint8_t)ri->pStencilAttachment->storeOp;
    r->nfb = ring_next.set ? ring_next.nfb : -1;
    r->ninpl = ring_next.ninpl, r->dup_null = ring_next.dup_null;
    ring_next.set = false;
    r->state = 1;
    // (a color slot without a view - Vulkan allows it - logged: the first passes with slot 0 so, and a few others)
    static int nlog0, nlog;
    if (noview && ((noview & 1) ? nlog0++ < 8 : nlog++ < 8)) {
        char d[512];
        ring_describe(r, d, sizeof d);
        LOG("[vk] pass ring: color slots %#x without a view: %s\n", noview, d);
    }
    return r;
}

void vk_pass_ring_dump(void) {
    if (ring_on <= 0 || !ring_no) return;
    LOG("[vk] the last passes this thread began (%s), the oldest first:\n", g_vk.dyn_render ? "dynamic rendering" : "render passes");
    for (uint64_t i = ring_no > 8 ? ring_no - 8 : 0; i < ring_no; i++) {
        char d[512];
        const PassRec *r = &ring[i & 7];
        ring_describe(r, d, sizeof d);
        LOG("  %s%s\n", d, r->state == 1 ? " <- BEING BEGUN (in the driver)" : r->state == 3 ? " (not begun)" : "");
    }
}

// ---- begin / end
bool vk_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                        VkSampleCountFlagBits samples) {
    return vk_begin_rendering_ex(cb, ri, colors, ds_format, samples, false);
}
bool vk_begin_rendering_ex(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *colors, VkFormat ds_format,
                           VkSampleCountFlagBits samples, bool inputs) {
    PassRec *rec = pass_ring_on() ? ring_record(ri, colors, ds_format, samples) : NULL;
    if (g_vk.dyn_render) {
        vkCmdBeginRendering(cb, ri);
        if (rec) rec->state = 2;
        return true;
    }
    RpKey k;
    memset(&k, 0, sizeof k);
    k.inputs = inputs && vk_feedback_input_att();
    k.ncolor = ri->colorAttachmentCount > 8 ? 8 : ri->colorAttachmentCount;
    k.samples = samples ? samples : VK_SAMPLE_COUNT_1_BIT;
    VkImageView views[FB_VIEWS];
    VkClearValue clears[FB_VIEWS];
    uint32_t nv = 0;
    for (uint32_t i = 0; i < k.ncolor; i++) {
        const VkRenderingAttachmentInfo *a = &ri->pColorAttachments[i];
        if (!a->imageView || !colors || colors[i] == VK_FORMAT_UNDEFINED) continue;  // (unused slot)
        k.color[i] = colors[i];
        k.load[i] = a->loadOp, k.store[i] = a->storeOp, k.layout[i] = a->imageLayout;
        clears[nv] = a->clearValue;
        views[nv++] = a->imageView;
    }
    const VkRenderingAttachmentInfo *d = ri->pDepthAttachment && ri->pDepthAttachment->imageView ? ri->pDepthAttachment : NULL;
    const VkRenderingAttachmentInfo *s = ri->pStencilAttachment && ri->pStencilAttachment->imageView ? ri->pStencilAttachment : NULL;
    if ((d || s) && ds_format != VK_FORMAT_UNDEFINED) {
        const VkRenderingAttachmentInfo *a = d ? d : s;
        k.ds = ds_format, k.depth = d != NULL, k.stencil = s != NULL;
        if (d) k.load[8] = d->loadOp, k.store[8] = d->storeOp;
        if (s) k.sload = s->loadOp, k.sstore = s->storeOp;
        k.layout[8] = a->imageLayout;
        clears[nv] = a->clearValue;
        if (s) clears[nv].depthStencil.stencil = s->clearValue.depthStencil.stencil;
        views[nv++] = a->imageView;
    }
    uint32_t w = ri->renderArea.offset.x + ri->renderArea.extent.width, h = ri->renderArea.offset.y + ri->renderArea.extent.height;
    pthread_mutex_lock(&lock);
    VkRenderPass rp = get_rp(&k);
    bool made = false;
    VkFramebuffer fb = rp ? get_fb(rp, views, nv, w, h, &made) : VK_NULL_HANDLE;
    pthread_mutex_unlock(&lock);
    begun = fb != VK_NULL_HANDLE;
    if (!fb) {
        if (rec) rec->state = 3;
        return false;
    }
    if (rec) rec->fb = (uint64_t)(uintptr_t)fb, rec->rp = (uint64_t)(uintptr_t)rp, rec->fbnew = made;
    VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb,
                                .renderArea = ri->renderArea, .clearValueCount = nv, .pClearValues = clears};
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    if (rec) rec->state = 2;
    return true;
}

bool vk_rendering_active(void) { return g_vk.dyn_render || begun; }

void vk_end_rendering(VkCommandBuffer cb) {
    if (g_vk.dyn_render) vkCmdEndRendering(cb);
    else if (begun) vkCmdEndRenderPass(cb);
    begun = false;
}
