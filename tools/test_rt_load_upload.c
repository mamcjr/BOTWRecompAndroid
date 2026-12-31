// Regression test for write-back render targets first drawn into with LOAD_OP_LOAD (#296 / #438).
// Replays recorded upload/main command buffers against byte-backed mock images and validates Vulkan hazards.
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../runtime/nvn/formats.c"
#include "../runtime/nvn/tegra.c"
#ifndef TEXTURES_C
#define TEXTURES_C "../runtime/nvn/vulkan/textures.c"
#endif
#ifndef EXEC_C
#define EXEC_C "../runtime/nvn/vulkan/exec.c"
#endif
#include TEXTURES_C
#include EXEC_C

// ---- external runtime stubs
VkG g_vk = {.sync2 = true, .dyn_render = true, .eds = true, .eds2 = true};
Settings g_settings;
bool g_benchmark = false, g_widescreen = false;
#ifdef __ANDROID__
_Atomic uint64_t g_bench_perf[BP_COUNT];
#endif
int g_present_interval = 1, g_debug_ab_pause = 0, g_pass_layer = 0;
uint32_t g_tex_active_gen = 0;
uint64_t g_tex_drain_ns = 0, g_tex_drains = 0, g_guest_lo = 0, g_guest_limit = 0, maxwell_gmem_base = 0;
uint64_t g_tex_stat_init = 0, g_tex_stat_reinit = 0, g_tex_stat_reused = 0, g_tex_stat_fin_owner = 0, g_tex_stat_fin_copy = 0, g_tex_stat_reg = 0;
__thread uint64_t g_blocked_ns = 0;
uint64_t kernel_blocked_ns(void) { return g_blocked_ns; }
void *g_guest_base = NULL;
NvnTexture *g_pass_t0 = NULL;
TexBackend *g_dump_sampled = NULL;
static uint64_t s_frame_counter = 1;
static bool mock_turnip = false, mock_pt_enabled = true;
static uint8_t mock_dirty[4096];

void rt_fatal_trace(void) { abort(); }
void rt_fatal_message(const char *fmt, ...) { (void)fmt; abort(); }
void vk_device_fault_report(void) {}
#if defined(__ANDROID__) && !defined(LARECOMP_LINK_PACKS)
bool vk_shader_pack_init(void) { return false; }
void vk_shader_pack_flush(void) {}
ShaderPack *vk_shader_pack_global(void) { return NULL; }
bool vk_shader_pack_allow_loose_fallback(void) { return true; }
bool shader_pack_has(ShaderPack *p, uint8_t kind, uint64_t h1, uint64_t h2) { (void)p; (void)kind; (void)h1; (void)h2; return false; }
bool shader_pack_peek_smeta(ShaderPack *p, uint64_t h1, uint64_t h2, uint8_t want_stage,
                            uint32_t *out_mask, uint64_t *out_spv_hash) {
    (void)p; (void)h1; (void)h2; (void)want_stage; (void)out_mask; (void)out_spv_hash; return false;
}
uint8_t *shader_pack_load(ShaderPack *p, uint8_t kind, uint64_t key_h1, uint64_t key_h2,
                          size_t *out_size, uint32_t *out_aux32, uint64_t *out_aux64) {
    (void)p; (void)kind; (void)key_h1; (void)key_h2; (void)out_size; (void)out_aux32; (void)out_aux64; return NULL;
}
bool shader_pack_store(ShaderPack *p, uint8_t kind, uint8_t stage, uint64_t key_h1, uint64_t key_h2,
                       uint32_t aux_u32, uint64_t aux_u64, const void *payload, size_t payload_size, bool overwrite) {
    (void)p; (void)kind; (void)stage; (void)key_h1; (void)key_h2; (void)aux_u32; (void)aux_u64; (void)payload; (void)payload_size; (void)overwrite;
    return false;
}
void shader_pack_get_stats(ShaderPack *p, ShaderPackStats *out) { (void)p; if (out) memset(out, 0, sizeof *out); }
bool vk_pipe_manifest_init(const PipeManifestEnv *env) { (void)env; return false; }
PipeManifest *vk_pipe_manifest_global(void) { return NULL; }
void vk_pipe_manifest_record_live(uint64_t vs_spv_hash, uint64_t fs_spv_hash, uint32_t vs_nwords,
                                  uint32_t fs_nwords, const void *baked, uint32_t baked_size) {
    (void)vs_spv_hash; (void)fs_spv_hash; (void)vs_nwords; (void)fs_nwords; (void)baked; (void)baked_size;
}
void vk_pipe_manifest_flush(void) {}
uint32_t pipe_manifest_count(PipeManifest *m) { (void)m; return 0; }
uint32_t pipe_manifest_count_uncompiled(PipeManifest *m, bool pcache_empty) { (void)m; (void)pcache_empty; return 0; }
void vk_precompile_stop_and_drain(void) {}
#endif
WdMark vk_wd_enter(uint32_t stage, uint64_t arg) { (void)stage, (void)arg; return (WdMark){0}; }
void vk_wd_leave(WdMark m) { (void)m; }
void vk_fp_thread(const char *name) { (void)name; }
int vk_wd_job_slot(const char *name) { (void)name; return -1; }
void vk_wd_job_begin(int s, void *fn) { (void)s, (void)fn; }
void vk_wd_job_end(int s) { (void)s; }
void vk_wd_job_note(int s, uint64_t what) { (void)s, (void)what; }
uint32_t maxwell_screen_linear_mask(const uint8_t *blob, size_t max_size) { (void)blob, (void)max_size; return 0; }
bool vk_driver_is_qualcomm(void) { return false; }
bool vk_driver_is_panvk(void) { return false; }
bool vk_driver_is_radv(void) { return false; }
bool vk_driver_is_turnip(void) { return mock_turnip; }
static uint32_t mock_mali_calls = 0;
bool vk_driver_is_mali(void) { mock_mali_calls++; return g_vk.props.vendorID == 0x13B5; }
int vk_driver_arm_major(void) { return g_vk.props.vendorID == 0x13B5 ? 49 : 0; }
bool vk_turnip_path_on(int s) { (void)s; return mock_turnip; }
bool vk_turnip_heap_on(int s) { (void)s; return false; }
bool vk_async_on(void) { return false; }
void vk_async_drain(void) {}
uint64_t vk_async_frame_work_ns(void) { return 0; }
uint64_t vk_async_frame_cpu_ns(void) { return 0; }
void vk_queue_lock(bool lock) { (void)lock; }
bool vk_feedback_input_att(void) { return false; }
bool s2_scene_wanted(void) { return false; }
void s2_scene_draw(const void *cbuf, uint64_t size, int slot, NvnTexture *depth, float vw, float vh) { (void)cbuf, (void)size, (void)slot, (void)depth, (void)vw, (void)vh; }
bool s2_scene_done(void) { return false; }
bool vk_nfg_on(void) { return false; }
bool vk_nfg_capture(void) { return false; }
void vk_nfg_scene(TexBackend *b) { (void)b; }
TexBackend *vk_nsr_upscale(TexBackend *in, uint32_t ow, uint32_t oh) { (void)in, (void)ow, (void)oh; return NULL; }
void vk_timing_trace_counter(const VkTimingCounter *s) { (void)s; }
void vk_timing_trace_wait(int k, uint64_t ns) { (void)k, (void)ns; }
void vk_timing_trace_query_failure(VkResult r, uint32_t n, uint64_t seq) { (void)r, (void)n, (void)seq; }
bool vk_timing_trace_on(void) { return false; }
void vk_timing_trace_submission(uint64_t ns, bool p) { (void)ns, (void)p; }
void vk_rp_collect(uint64_t seq) { (void)seq; }
void vk_rp_forget_view(VkImageView v) { (void)v; }
uint64_t vk_frame_counter(void) { return s_frame_counter; }
uint64_t renderer_present_count(void) { return s_frame_counter; }
int vk_between_fps(void) { return 30; }
int fps_mode_now(void) { return 0; }
static bool s_mock_fp_on = true;
static int s_mock_fp_target = 30;
bool framepace_on(void) { return s_mock_fp_on; }
int framepace_target(void) { return s_mock_fp_target; }
void benchmark_frame(double a, double b, double c, double d, double e) { (void)a, (void)b, (void)c, (void)d, (void)e; }
void vk_save_png(const char *p, const uint8_t *r, uint32_t w, uint32_t h) { (void)p, (void)r, (void)w, (void)h; }
void vk_memfd_probe(void) {}
const float *vk_shot_crop(void) { return NULL; }
uint64_t nvn_watch_texaddr(void) { return 0; }
bool widescreen_in_menu(void) { return false; }
bool widescreen_ui_centred(void) { return false; }
float widescreen_factor(void) { return 1.0f; }
float widescreen_hud_top(float x, float y) { (void)x, (void)y; return 0.0f; }
float widescreen_hud_anchor(float x, float y) { (void)x, (void)y; return 0.0f; }
float widescreen_hud_anchor_text(float x, float y) { (void)x, (void)y; return 0.0f; }
float widescreen_hud_shift(float x, float y) { (void)x, (void)y; return 0.0f; }
float widescreen_hud_shift_text(float x, float y) { (void)x, (void)y; return 0.0f; }
bool widescreen_narrow_vert_plus(void) { return false; }
bool widescreen_portrait(float shape) { (void)shape; return false; }
bool widescreen_ui_rebase(float *m, float to) { (void)m, (void)to; return false; }
void widescreen_map_seen(void) {}
bool widescreen_map_open(float wide) { (void)wide; return false; }
bool widescreen_cropped(void) { return false; }
void widescreen_band_seen(void) {}
void widescreen_backdrop_seen(uint64_t h) { (void)h; }
void widescreen_scene_ubo(const float *u, uint64_t s) { (void)u, (void)s; }
float widescreen_effect_stretch(uint64_t h) { (void)h; return 1.0f; }
bool framepace_in_menu(void) { return false; }
uint64_t framepace_period_ns(void) { return 33333333ull; }
int framepace_env_target_fps(void) { return -1; }
bool framepace_is_between_mode(void) { return false; }
bool framepace_wants_120hz(void) { return false; }
bool framepace_in_event(void) { return false; }
bool settings_eff_late_input_latch(void) { return false; }
bool settings_eff_no_game_fxaa(void) { return false; }
bool settings_eff_sgsr_edge_aa(void) { return false; }
float settings_eff_sgsr_sharpness(void) { return 2.0f; }
int settings_eff_aniso_override(void) { return 0; }
int settings_eff_shadow_scale(void) { return 1; }
float settings_eff_ssao_scale(void) { return 1.0f; }
bool settings_eff_lod_bias_ultra(void) { return false; }
float settings_eff_hdr_paper_white(void) { return 203.0f; }
bool settings_eff_hdr_paper_white_auto(void) { return false; }
float settings_eff_hdr_peak_nits(void) { return 1000.0f; }
bool vk_mali_40fps_pacer_env_on(void) { return false; }
const char *game_level_name(void) { return "MainField"; }
int texpatch_identify(const NvnTexture *t) { (void)t; return -1; }
uint32_t texpatch_generation(void) { return 0; }
void texpatch_apply(int id, uint32_t lv, uint8_t *b, uint32_t w, uint32_t h, uint32_t r) { (void)id, (void)lv, (void)b, (void)w, (void)h, (void)r; }
void astc_decode_ldr(const uint8_t *b, uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, bool sr, uint8_t *o) { (void)b, (void)w, (void)h, (void)bw, (void)bh, (void)sr, (void)o; }
void bc1_to_astc(const uint8_t *b, uint8_t *a, uint64_t n) { (void)b, (void)a, (void)n; }
void bc3_to_astc(const uint8_t *b, uint8_t *a, uint64_t n) { (void)b, (void)a, (void)n; }
void bc5_unorm_to_astc_la(const uint8_t *b, uint8_t *a, uint64_t n) { (void)b, (void)a, (void)n; }
const unsigned char *smaa_area_tex(void) { return NULL; }
const unsigned char *smaa_search_tex(void) { return NULL; }
uint64_t device_integer(int id) { (void)id; return 128; }
uint64_t nvn_linear_rt_pitch(uint64_t row_bytes) { return (row_bytes + 127ull) & ~127ull; }
uint32_t nvn_window_origin(void) { return 0; }
uint32_t nvn_depth_mode(void) { return 0; }
void nvn_sync_set_seq(uint64_t g, uint64_t s) { (void)g, (void)s; }
void plat_write_tracking_enable(uint64_t l, uint64_t h) { (void)l, (void)h; }
bool plat_reset_guest(uint64_t l, uint64_t h) { (void)l, (void)h; return true; }
uint64_t kernel_heap_size(void) { return 1ull << 30; }
void vk_frame_suspend(void) {}
void vk_frame_resume(void) {}
VkRenderPass vk_rp_compat(uint32_t n, const VkFormat *c, VkFormat d, VkFormat s, VkSampleCountFlagBits sm) { (void)n, (void)c, (void)d, (void)s, (void)sm; return VK_NULL_HANDLE; }
VkRenderPass vk_rp_compat_ex(uint32_t n, const VkFormat *c, VkFormat d, VkFormat s, VkSampleCountFlagBits sm, uint8_t rm) { (void)n, (void)c, (void)d, (void)s, (void)sm, (void)rm; return VK_NULL_HANDLE; }
VkRenderPass vk_rp_compat_ex2(uint32_t n, const VkFormat *c, VkFormat d, VkFormat s, VkSampleCountFlagBits sm, uint8_t rm, bool inp) { (void)inp; return vk_rp_compat_ex(n, c, d, s, sm, rm); }
void vk_rp_roaa_merge_stats(uint64_t *m1, uint64_t *m2m, uint64_t *m2u) { if (m1) *m1 = 0; if (m2m) *m2m = 0; if (m2u) *m2u = 0; }
void vk_shaders_init(void) {}
uint32_t *vk_glsl_to_spirv(const char *s, int stg, const char *n, size_t *nw) { (void)s, (void)stg, (void)n, (void)nw; return NULL; }
uint32_t *vk_glsl_to_spirv_ex(const char *s, int stg, const char *n, size_t *nw, uint64_t *oh) { (void)s, (void)stg, (void)n, (void)nw, (void)oh; return NULL; }
static bool s_mock_spv_hit = false;
static uint64_t s_mock_spv_miss_hash = 0;
bool vk_spirv_has_cached(uint64_t h) {
    return h != 0 && s_mock_spv_hit && h != s_mock_spv_miss_hash;
}
uint32_t *vk_spirv_load_cached(uint64_t h, size_t *nw) {
    if (!s_mock_spv_hit || h == s_mock_spv_miss_hash) { if (nw) *nw = 0; return NULL; }
    uint32_t *w = calloc(4, sizeof(uint32_t));
    if (w) w[0] = 0x07230203u;
    if (nw) *nw = 4;
    return w;
}
void vk_shader_cache_ensure_dirs(void) {}
const uint8_t *maxwell_dbg_code = NULL;
const uint8_t *maxwell_dbg_vs = NULL;
VkShaderModule vk_module(const uint32_t *spv, size_t n) {
    (void)spv, (void)n;
    return s_mock_spv_hit ? (VkShaderModule)(uintptr_t)0x7777 : VK_NULL_HANDLE;
}
int vk_reflect(const uint32_t *spv, size_t n, VkBindingInfo *o, int m) { (void)spv, (void)n, (void)o, (void)m; return 0; }
static _Atomic uint32_t s_set_layout_id;
VkDescriptorSetLayout vk_set_layout(const VkBindingInfo *b, int n, uint32_t s, VkShaderStageFlags stg) {
    (void)b, (void)n, (void)s, (void)stg;
    return (VkDescriptorSetLayout)(uintptr_t)(0x70000u + atomic_fetch_add_explicit(&s_set_layout_id, 1, memory_order_relaxed) + 1u);
}
void maxwell_free(ShaderInfo *s) { free(s); }
ShaderInfo *maxwell_translate(const uint8_t *c, size_t m, int s, const ShaderKey *k) { (void)c, (void)m, (void)s, (void)k; return NULL; }
ShaderInfo *maxwell_translate_bounded(const uint8_t *c, size_t m, size_t cz, int s, const ShaderKey *k) {
    (void)c, (void)m, (void)cz, (void)s, (void)k;
    if (!s_mock_spv_hit) return NULL;
    ShaderInfo *si = calloc(1, sizeof *si);
    if (si) snprintf(si->error, sizeof si->error, "mock");
    return si;
}
uint64_t maxwell_gmem_size = 0;
unsigned maxwell_gmem_miss_stages = ~0u;
bool maxwell_no_int64 = false, maxwell_gmem_map_all = false, maxwell_gmem_miss_log = false, maxwell_brx_window = true;
bool maxwell_static_stacks = true, maxwell_structured = true, maxwell_struct_skips = true, maxwell_no_switch = false;
bool maxwell_no_local_struct = false, maxwell_native_half = true, maxwell_fast_minmax = true, maxwell_cb_window = false;
bool maxwell_cb1_opaque = false, maxwell_finite_position = false;
void maxwell_trim_outputs(ShaderInfo *vs, uint32_t keep) { (void)vs, (void)keep; }
int g_game_version = 0x190;
volatile int g_debug_frame_request = 0;
VkShaderModule vk_builtin_shader(const char *name) { (void)name; return VK_NULL_HANDLE; }
static _Atomic uint64_t s_mock_now_ns = 1000000ull, s_mock_now_step = 0;
uint64_t plat_now_ns(void) { return atomic_fetch_add_explicit(&s_mock_now_ns, atomic_load_explicit(&s_mock_now_step, memory_order_relaxed), memory_order_relaxed); }
uint64_t SDL_GetTicksNS(void) { return 0; }
void SDL_DelayPrecise(uint64_t ns) { (void)ns; }
int SDL_GetNumLogicalCPUCores(void) { return 4; }
bool SDL_GetWindowSizeInPixels(SDL_Window *w, int *pw, int *ph) { (void)w; if (pw) *pw = 1280; if (ph) *ph = 720; return true; }
const char *paths_cache_dir(void) { return "/tmp"; }
const char *rt_data_root(void) { return "/tmp"; }
bool framepace_on_title(void) { return false; }
void widescreen_minimap_seen(void) {}
void widescreen_talk_seen(void) {}
const Settings *settings_get(void) { return &g_settings; }
int64_t plat_avail_ram_mb(void) { return 8192; }
int64_t plat_total_ram_mb(void) { return 12288; }
void plat_frame_work_gpu(uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)a, (void)b, (void)c, (void)d; }
int plat_cpu_affinity_mode(void) { return 0; }
uint32_t plat_cpu_affinity_epoch(void) { return 0; }
uint64_t plat_cpu_all_cores_mask(void) { return 0xffull; }
bool plat_worker_thread_pin(void) { return false; }
void plat_thread_unpin(void) {}
void kernel_affinity_tick(void) {}

static uint64_t mock_wt_dirty_gen = 1;
static uint8_t mock_hot[sizeof mock_dirty];
static void guest_mark_dirty(const void *p, size_t size) {
    uint64_t a = (uint64_t)(uintptr_t)p;
    if (!size || a < HEAP_BASE) return;
    bool hit = false;
    for (uint64_t pg = (a - HEAP_BASE) >> 12; pg <= (a - HEAP_BASE + size - 1) >> 12 && pg < sizeof mock_dirty; pg++) {
        mock_dirty[pg] = 1;
        hit = true;
    }
    if (hit) {
        mock_wt_dirty_gen++;
        if (!mock_wt_dirty_gen) mock_wt_dirty_gen = 1;
    }
}
static void guest_write(void *dst, const void *src, size_t n) { memcpy(dst, src, n); guest_mark_dirty(dst, n); }
uint64_t plat_wt_dirty_gen(void) {
    return !mock_pt_enabled ? 0 : (mock_wt_dirty_gen ? mock_wt_dirty_gen : 1);
}
bool plat_wt_range_has_hot(uint64_t lo, uint64_t size) {
    if (!mock_pt_enabled) return true;
    if (!size || lo < HEAP_BASE) return false;
    for (uint64_t pg = (lo - HEAP_BASE) >> 12; pg < (lo - HEAP_BASE + size + 4095ull) >> 12 && pg < sizeof mock_dirty; pg++)
        if (mock_hot[pg] || mock_dirty[pg]) return true;
    return false;
}
int plat_wt_page_state(uint64_t addr) {
    if (!mock_pt_enabled || addr < HEAP_BASE) return -1;
    uint64_t pg = (addr - HEAP_BASE) >> 12;
    if (pg >= sizeof mock_dirty) return -1;
    return (mock_hot[pg] || mock_dirty[pg]) ? 2 : 1;
}
int plat_written_pages(uint64_t lo, uint64_t size, uint64_t *pages, int max, uint64_t *gen) {
    if (gen) *gen = 4096;
    if (!mock_pt_enabled || lo < HEAP_BASE || !size) return -1;
    int n = 0;
    for (uint64_t pg = (lo - HEAP_BASE) >> 12; pg < (lo - HEAP_BASE + size + 4095ull) >> 12 && pg < sizeof mock_dirty; pg++) {
        if (mock_dirty[pg] || mock_hot[pg]) {
            if (n < max) pages[n] = HEAP_BASE + (pg << 12);
            n++;
            mock_dirty[pg] = mock_hot[pg] ? 1 : 0;
        }
    }
    return n;
}

// ---- byte-backed mock Vulkan GPU & hazard validator
typedef struct {
    VkImage handle; uint32_t w, h, bpb; uint8_t *px; VkImageLayout layout;
    VkPipelineStageFlags2 pending_write_stage, visible_dst_stage, pending_read_stage;
    VkAccessFlags2 pending_write_access, visible_dst_access;
} MockImg;
typedef struct { VkBuffer handle; uint64_t size; uint8_t *ptr; } MockBuf;
typedef struct { VkImageView handle; MockImg *img; } MockView;
enum { MOP_CLR = 1, MOP_B2I, MOP_COPY, MOP_PASS, MOP_DRAW, MOP_SMP, MOP_END, MOP_I2B, MOP_BAR };
typedef struct {
    int op; MockImg *img, *dst_img, *att[8], *bar_img; MockBuf *buf; VkBufferImageCopy bic; VkImageCopy ic;
    uint32_t rw, rh, ncol, row0, nrows; VkAttachmentLoadOp lop[8]; uint16_t val16, *smp16;
    bool has_mem, has_img; VkImageLayout bo, bn;
    VkPipelineStageFlags2 mss, mds, iss, ids; VkAccessFlags2 msa, mda, isa, ida;
} MockOp;
typedef struct { VkCommandBuffer handle; MockOp ops[512]; int nops; } MockCb;

static MockImg m_imgs[128]; static MockBuf m_bufs[512]; static MockView m_views[256]; static MockCb m_cbs[64];
static int n_imgs, n_bufs, n_views, n_cbs, stat_b2i, stat_in_up, stat_in_main, stat_bar, stat_up_bar, stat_sc_bar, stat_dispatch, stat_cbuf, cbuf_bars[8], mock_hazards;
#ifdef __ANDROID__
static bool mock_no_bc = false;
#endif
static int stat_views_created, stat_views_destroyed, stat_copies, stat_blits;
static MockCb *act_cb; static MockImg *act_att0; static VkAttachmentLoadOp last_lop[8], last_lop_d, last_lop_s;
static VkAttachmentStoreOp last_sop[8], last_sop_d, last_sop_s;
static MockImg *find_img(VkImage im) { for (int i = 0; i < n_imgs; i++) if (m_imgs[i].handle == im) return &m_imgs[i]; return NULL; }
static MockBuf *find_buf(VkBuffer b) { for (int i = 0; i < n_bufs; i++) if (m_bufs[i].handle == b) return &m_bufs[i]; return NULL; }
static MockCb *find_cb(VkCommandBuffer c) { for (int i = 0; i < n_cbs; i++) if (m_cbs[i].handle == c) return &m_cbs[i]; return NULL; }

VkResult vmaCreateImage(VmaAllocator a, const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *ai, VkImage *im, VmaAllocation *m, VmaAllocationInfo *in) {
    (void)a, (void)ai, (void)in;
    MockImg *x = &m_imgs[n_imgs++]; memset(x, 0, sizeof *x);
    x->w = ci->extent.width; x->h = ci->extent.height; x->bpb = ci->format == VK_FORMAT_R16_UNORM ? 2 : 8;
    x->layout = ci->initialLayout; x->px = calloc((size_t)x->w * x->h, x->bpb); memset(x->px, 0xDD, (size_t)x->w * x->h * x->bpb);
    x->handle = (VkImage)(uintptr_t)(0x10000 + n_imgs); *im = x->handle; *m = (VmaAllocation)x; return VK_SUCCESS;
}
void vmaDestroyImage(VmaAllocator a, VkImage im, VmaAllocation m) { (void)a, (void)im, (void)m; }
VkResult vmaCreateBuffer(VmaAllocator a, const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai, VkBuffer *b, VmaAllocation *m, VmaAllocationInfo *in) {
    (void)a, (void)ai;
    MockBuf *x = &m_bufs[n_bufs++]; x->size = bi->size; x->ptr = calloc(1, (size_t)bi->size);
    x->handle = (VkBuffer)(uintptr_t)(0x20000 + n_bufs); *b = x->handle; *m = (VmaAllocation)x;
    if (in) { memset(in, 0, sizeof *in); in->pMappedData = x->ptr; }
    return VK_SUCCESS;
}
void vmaDestroyBuffer(VmaAllocator a, VkBuffer b, VmaAllocation m) { (void)a, (void)b, (void)m; }
VkResult vmaInvalidateAllocation(VmaAllocator a, VmaAllocation m, VkDeviceSize o, VkDeviceSize s) { (void)a, (void)m, (void)o, (void)s; return VK_SUCCESS; }
VkResult vmaFlushAllocations(VmaAllocator a, uint32_t n, const VmaAllocation *m, const VkDeviceSize *o, const VkDeviceSize *s) { (void)a, (void)n, (void)m, (void)o, (void)s; return VK_SUCCESS; }
void vmaGetHeapBudgets(VmaAllocator a, VmaBudget *b) { (void)a; memset(b, 0, sizeof *b); }
void vmaGetMemoryProperties(VmaAllocator a, const VkPhysicalDeviceMemoryProperties **p) { (void)a; static VkPhysicalDeviceMemoryProperties mp; *p = &mp; }
void vmaGetMemoryTypeProperties(VmaAllocator a, uint32_t i, VkMemoryPropertyFlags *f) { (void)a, (void)i; *f = 0; }
void vmaGetAllocationInfo(VmaAllocator a, VmaAllocation m, VmaAllocationInfo *in) { (void)a, (void)m; if (in) memset(in, 0, sizeof *in); }

bool vk_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *c, VkFormat ds, VkSampleCountFlagBits sm) {
    (void)c, (void)ds, (void)sm; MockCb *mc = find_cb(cb);
    MockOp op = {.op = MOP_PASS, .rw = ri->renderArea.extent.width, .rh = ri->renderArea.extent.height, .ncol = ri->colorAttachmentCount};
    for (uint32_t i = 0; i < 8; i++) last_sop[i] = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    last_lop_d = last_lop_s = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    last_sop_d = last_sop_s = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    for (uint32_t i = 0; i < ri->colorAttachmentCount && i < 8; i++) {
        MockImg *im = NULL;
        for (int k = 0; k < n_views && k < 256; k++) if (m_views[k].handle == ri->pColorAttachments[i].imageView) im = m_views[k].img;
        op.att[i] = im;
        op.lop[i] = last_lop[i] = ri->pColorAttachments[i].loadOp;
        last_sop[i] = ri->pColorAttachments[i].storeOp;
    }
    if (ri->pDepthAttachment) {
        last_lop_d = ri->pDepthAttachment->loadOp;
        last_sop_d = ri->pDepthAttachment->storeOp;
    }
    if (ri->pStencilAttachment) {
        last_lop_s = ri->pStencilAttachment->loadOp;
        last_sop_s = ri->pStencilAttachment->storeOp;
    }
    mc->ops[mc->nops++] = op; act_cb = mc; act_att0 = op.att[0] ? op.att[0] : op.att[1];
    return true;
}
bool vk_begin_rendering_ex(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *c, VkFormat ds, VkSampleCountFlagBits sm, uint8_t rm) {
    (void)rm;
    return vk_begin_rendering(cb, ri, c, ds, sm);
}
bool vk_begin_rendering_ex2(VkCommandBuffer cb, const VkRenderingInfo *ri, const VkFormat *c, VkFormat ds, VkSampleCountFlagBits sm, uint8_t rm, bool inp) {
    (void)inp;
    return vk_begin_rendering_ex(cb, ri, c, ds, sm, rm);
}
void vk_next_subpass(VkCommandBuffer cb) { (void)cb; }
void vk_pass_ring_note(uint32_t dup_null, int nfeedback, int ninplace) { (void)dup_null, (void)nfeedback, (void)ninplace; }
void vk_gpu_floor_beat(void) {}
void vk_end_rendering(VkCommandBuffer cb) { MockCb *mc = find_cb(cb); mc->ops[mc->nops++] = (MockOp){.op = MOP_END}; act_cb = NULL; act_att0 = NULL; }
bool vk_rendering_active(void) { return act_cb != NULL; }
static void sim_draw_rows(uint32_t r0, uint32_t n, uint16_t v) { act_cb->ops[act_cb->nops++] = (MockOp){.op = MOP_DRAW, .img = act_att0, .row0 = r0, .nrows = n, .val16 = v}; }
static void sim_sample(NvnTexture *t, uint32_t x, uint32_t y, uint16_t *out) {
    MockImg *im = t && t->backend ? find_img(((TexBackend *)t->backend)->image) : NULL; MockCb *cb = find_cb(vk_cmd());
    if (!im || !cb) { mock_hazards++; return; }
    cb->ops[cb->nops++] = (MockOp){.op = MOP_SMP, .img = im, .row0 = y, .nrows = x, .smp16 = out};
}

static VKAPI_ATTR VkResult VKAPI_CALL mc_cpool(VkDevice d, const VkCommandPoolCreateInfo *c, const VkAllocationCallbacks *a, VkCommandPool *p) { (void)d, (void)c, (void)a; *p = (VkCommandPool)1; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL mr_cpool(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f) { (void)d, (void)p, (void)f; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL ma_cbs(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *cbs) {
    (void)d; for (uint32_t i = 0; i < ai->commandBufferCount; i++) { MockCb *c = &m_cbs[n_cbs++]; memset(c, 0, sizeof *c); c->handle = (VkCommandBuffer)(uintptr_t)(0x40000 + n_cbs); cbs[i] = c->handle; }
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL mb_cb(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) { (void)bi; find_cb(cb)->nops = 0; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL me_cb(VkCommandBuffer cb) { (void)cb; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL mr_dpool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) { (void)d, (void)p, (void)f; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL mc_qpool(VkDevice d, const VkQueryPoolCreateInfo *q, const VkAllocationCallbacks *a, VkQueryPool *p) { (void)d, (void)q, (void)a; *p = VK_NULL_HANDLE; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL md_fence(VkDevice d, VkFence f, const VkAllocationCallbacks *a) { (void)d, (void)f, (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL mc_fence(VkDevice d, const VkFenceCreateInfo *f, const VkAllocationCallbacks *a, VkFence *o) { (void)d, (void)f, (void)a; *o = VK_NULL_HANDLE; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL m_rfences(VkDevice d, uint32_t n, const VkFence *f) { (void)d, (void)n, (void)f; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL m_wfences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 a, uint64_t t) { (void)d, (void)n, (void)f, (void)a, (void)t; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL m_wsems(VkDevice d, const VkSemaphoreWaitInfo *w, uint64_t t) { (void)d, (void)w, (void)t; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL m_gsem(VkDevice d, VkSemaphore s, uint64_t *v) { (void)d, (void)s; *v = submit_seq; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL m_fprops(VkPhysicalDevice pd, VkFormat f, VkFormatProperties *p) {
    (void)pd; memset(p, 0, sizeof *p);
#ifdef __ANDROID__
    if (mock_no_bc && is_bc(f)) return;
    if (vk_format_is_astc_ldr(f)) {
        p->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                   VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                   VK_FORMAT_FEATURE_BLIT_SRC_BIT;
        return;
    }
#endif
    p->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                               VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                               VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if (f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_S8_UINT)
        p->optimalTilingFeatures |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else
        p->optimalTilingFeatures |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
}
static VKAPI_ATTR VkResult VKAPI_CALL mc_view(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *v) {
    (void)d, (void)a;
    uint32_t id = (uint32_t)(n_views++);
    MockView *mv = &m_views[id & 255u];
    mv->img = find_img(ci->image);
    mv->handle = (VkImageView)(uintptr_t)(0x50000 + id + 1u);
    *v = mv->handle;
    stat_views_created++;
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL md_view(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) {
    (void)d, (void)v, (void)a;
    stat_views_destroyed++;
}
static VKAPI_ATTR void VKAPI_CALL m_clr_col(VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearColorValue *cv, uint32_t n, const VkImageSubresourceRange *r) {
    (void)cv, (void)n, (void)r; if (act_cb || l != VK_IMAGE_LAYOUT_GENERAL) mock_hazards++;
    MockCb *c = find_cb(cb); c->ops[c->nops++] = (MockOp){.op = MOP_CLR, .img = find_img(im)};
}
static VKAPI_ATTR void VKAPI_CALL m_clr_ds(VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r) { (void)cb, (void)im, (void)l, (void)v, (void)n, (void)r; }
static VKAPI_ATTR void VKAPI_CALL m_b2i(VkCommandBuffer cb, VkBuffer b, VkImage im, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) {
    if (act_cb || l != VK_IMAGE_LAYOUT_GENERAL) mock_hazards++; MockCb *c = find_cb(cb);
    for (uint32_t k = 0; k < n; k++) {
        c->ops[c->nops++] = (MockOp){.op = MOP_B2I, .buf = find_buf(b), .img = find_img(im), .bic = r[k]};
        if (!r[k].imageSubresource.mipLevel) { stat_b2i++; if (cb == subs[cur_sub].upload) stat_in_up++; else stat_in_main++; }
    }
}
static VKAPI_ATTR void VKAPI_CALL m_i2b(VkCommandBuffer cb, VkImage im, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r) {
    if (act_cb || l != VK_IMAGE_LAYOUT_GENERAL) mock_hazards++; MockCb *c = find_cb(cb);
    for (uint32_t k = 0; k < n; k++) c->ops[c->nops++] = (MockOp){.op = MOP_I2B, .img = find_img(im), .buf = find_buf(b), .bic = r[k]};
}
static VKAPI_ATTR void VKAPI_CALL m_copy_img(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) {
    if (act_cb || sl != VK_IMAGE_LAYOUT_GENERAL || dl != VK_IMAGE_LAYOUT_GENERAL) mock_hazards++; MockCb *c = find_cb(cb);
    stat_copies++;
    for (uint32_t k = 0; k < n; k++) c->ops[c->nops++] = (MockOp){.op = MOP_COPY, .img = find_img(s), .dst_img = find_img(d), .ic = r[k]};
}
static VKAPI_ATTR void VKAPI_CALL m_bar2(VkCommandBuffer cb, const VkDependencyInfo *di) {
    stat_bar++; if (cb == subs[cur_sub].upload) stat_up_bar++;
    MockCb *c = find_cb(cb); MockOp op = {.op = MOP_BAR};
    if (di && di->memoryBarrierCount) {
        const VkMemoryBarrier2 *mb = &di->pMemoryBarriers[0];
        op.has_mem = true; op.mss = mb->srcStageMask; op.mds = mb->dstStageMask; op.msa = mb->srcAccessMask; op.mda = mb->dstAccessMask;
    }
    if (di && di->imageMemoryBarrierCount) {
        const VkImageMemoryBarrier2 *ib = &di->pImageMemoryBarriers[0];
        op.has_img = true; op.bar_img = find_img(ib->image); op.bo = ib->oldLayout; op.bn = ib->newLayout;
        op.iss = ib->srcStageMask; op.ids = ib->dstStageMask; op.isa = ib->srcAccessMask; op.ida = ib->dstAccessMask;
        if (ib->oldLayout != VK_IMAGE_LAYOUT_UNDEFINED && cb == subs[cur_sub].main) stat_sc_bar++;
    }
    c->ops[c->nops++] = op;
}
static bool stg_cov(VkPipelineStageFlags2 m, VkPipelineStageFlags2 n) {
    if (m & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) return true;
    if ((m & VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT) && (n & (VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT))) return true;
    return (m & n) == n;
}
static bool acc_cov(VkAccessFlags2 m, VkAccessFlags2 n) {
    if (m & VK_ACCESS_2_MEMORY_READ_BIT) m |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
    if (m & VK_ACCESS_2_MEMORY_WRITE_BIT) m |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    return (m & n) == n;
}
static void bar_apply(MockImg *im, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    if (im->pending_read_stage && stg_cov(ss, im->pending_read_stage)) im->pending_read_stage = 0;
    if (im->pending_write_access && stg_cov(ss, im->pending_write_stage) && acc_cov(sa, im->pending_write_access)) {
        im->pending_write_stage = im->pending_write_access = im->visible_dst_stage = im->visible_dst_access = 0;
    }
    im->visible_dst_stage |= ds; im->visible_dst_access |= da;
}
static void chk_r(const MockImg *im, VkPipelineStageFlags2 s, VkAccessFlags2 a) {
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL || im->pending_write_access || !stg_cov(im->visible_dst_stage, s) || !acc_cov(im->visible_dst_access, a)) mock_hazards++;
}
static void chk_w(const MockImg *im, VkPipelineStageFlags2 s, VkAccessFlags2 a) {
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL || im->pending_write_access || im->pending_read_stage || !stg_cov(im->visible_dst_stage, s) || !acc_cov(im->visible_dst_access, a)) mock_hazards++;
}
static VKAPI_ATTR VkResult VKAPI_CALL m_submit2(VkQueue q, uint32_t nsub, const VkSubmitInfo2 *subs2, VkFence f) {
    (void)q, (void)f;
    for (uint32_t s = 0; s < nsub; s++)
        for (uint32_t b = 0; b < subs2[s].commandBufferInfoCount; b++) {
            MockCb *cb = find_cb(subs2[s].pCommandBufferInfos[b].commandBuffer);
            for (int k = 0; cb && k < cb->nops; k++) {
                MockOp *o = &cb->ops[k];
                if (o->op == MOP_BAR) {
                    if (o->has_img && o->bar_img) {
                        if (o->bar_img->layout != o->bo) mock_hazards++;
                        o->bar_img->layout = o->bn;
                        if (!o->iss && o->ids) {
                            o->bar_img->pending_write_stage = o->bar_img->pending_write_access = o->bar_img->pending_read_stage = 0;
                            o->bar_img->visible_dst_stage = o->ids; o->bar_img->visible_dst_access = o->ida;
                        } else bar_apply(o->bar_img, o->iss, o->isa, o->ids, o->ida);
                    }
                    if (o->has_mem) for (int m = 0; m < n_imgs; m++) bar_apply(&m_imgs[m], o->mss, o->msa, o->mds, o->mda);
                } else if (o->op == MOP_CLR && o->img) {
                    chk_w(o->img, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                    memset(o->img->px, 0, (size_t)o->img->w * o->img->h * o->img->bpb);
                    o->img->pending_write_stage |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; o->img->pending_write_access |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
                } else if (o->op == MOP_B2I && o->img && o->buf && !o->bic.imageSubresource.mipLevel) {
                    chk_w(o->img, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                    uint32_t w = o->bic.imageExtent.width, h = o->bic.imageExtent.height, bpb = o->img->bpb, rl = o->bic.bufferRowLength ? o->bic.bufferRowLength : w;
                    if ((uint64_t)o->bic.bufferOffset + (uint64_t)h * rl * bpb <= o->buf->size &&
                        o->bic.imageOffset.x + (int32_t)w <= (int32_t)o->img->w &&
                        o->bic.imageOffset.y + (int32_t)h <= (int32_t)o->img->h)
                        for (uint32_t y = 0; y < h; y++) memcpy(o->img->px + ((size_t)(o->bic.imageOffset.y + y) * o->img->w + o->bic.imageOffset.x) * bpb, o->buf->ptr + o->bic.bufferOffset + (size_t)y * rl * bpb, (size_t)w * bpb);
                    o->img->pending_write_stage |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; o->img->pending_write_access |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
                } else if (o->op == MOP_COPY && o->img && o->dst_img && !o->ic.srcSubresource.mipLevel) {
                    chk_r(o->img, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                    chk_w(o->dst_img, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                    for (uint32_t y = 0; y < o->ic.extent.height; y++) memcpy(o->dst_img->px + ((size_t)(o->ic.dstOffset.y + y) * o->dst_img->w + o->ic.dstOffset.x) * o->img->bpb, o->img->px + ((size_t)(o->ic.srcOffset.y + y) * o->img->w + o->ic.srcOffset.x) * o->img->bpb, (size_t)o->ic.extent.width * o->img->bpb);
                    o->img->pending_read_stage |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; o->dst_img->pending_write_stage |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; o->dst_img->pending_write_access |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
                } else if (o->op == MOP_SMP && o->img) {
                    chk_r(o->img, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
                    if (o->smp16) memcpy(o->smp16, o->img->px + ((size_t)o->row0 * o->img->w + o->nrows) * o->img->bpb, 2);
                    o->img->pending_read_stage |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                } else if (o->op == MOP_PASS) {
                    for (uint32_t i = 0; i < o->ncol && i < 8; i++) {
                        MockImg *im = o->att[i]; if (!im) continue;
                        if (o->lop[i] == VK_ATTACHMENT_LOAD_OP_LOAD) { chk_r(im, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT); im->pending_read_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT; continue; }
                        if (o->lop[i] != VK_ATTACHMENT_LOAD_OP_CLEAR) continue;
                        chk_w(im, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                        for (uint32_t y = 0; y < (o->rh < im->h ? o->rh : im->h); y++) memset(im->px + (size_t)y * im->w * im->bpb, 0, (size_t)(o->rw < im->w ? o->rw : im->w) * im->bpb);
                        im->pending_write_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT; im->pending_write_access |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                    }
                } else if (o->op == MOP_DRAW && o->img) {
                    for (uint32_t y = o->row0; y < o->row0 + o->nrows && y < o->img->h; y++)
                        for (uint32_t x = 0; x < o->img->w; x++) memcpy(o->img->px + ((size_t)y * o->img->w + x) * o->img->bpb, &o->val16, 2);
                    o->img->pending_write_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT; o->img->pending_write_access |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                } else if (o->op == MOP_I2B && o->img && o->buf) {
                    chk_r(o->img, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                    uint32_t w = o->bic.imageExtent.width, h = o->bic.imageExtent.height, bpb = o->img->bpb, rl = o->bic.bufferRowLength ? o->bic.bufferRowLength : w;
                    for (uint32_t y = 0; y < h; y++) memcpy(o->buf->ptr + o->bic.bufferOffset + (size_t)y * rl * bpb, o->img->px + ((size_t)(o->bic.imageOffset.y + y) * o->img->w + o->bic.imageOffset.x) * bpb, (size_t)w * bpb);
                    o->img->pending_read_stage |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
                }
            }
        }
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL n_vp(VkCommandBuffer c, uint32_t f, uint32_t n, const VkViewport *v) { (void)c, (void)f, (void)n, (void)v; }
static VKAPI_ATTR void VKAPI_CALL n_sc(VkCommandBuffer c, uint32_t f, uint32_t n, const VkRect2D *r) { (void)c, (void)f, (void)n, (void)r; }
static VKAPI_ATTR void VKAPI_CALL n_cbuf(VkCommandBuffer c, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) { (void)c, (void)s, (void)d, (void)n, (void)r; cbuf_bars[stat_cbuf++ & 7] = stat_bar; }
static VKAPI_ATTR void VKAPI_CALL n_blit(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f) { (void)c, (void)s, (void)sl, (void)d, (void)dl, (void)n, (void)r, (void)f; stat_blits++; }
static VKAPI_ATTR void VKAPI_CALL n_res(VkCommandBuffer c, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r) { (void)c, (void)s, (void)sl, (void)d, (void)dl, (void)n, (void)r; }
static VKAPI_ATTR void VKAPI_CALL n_pipe(VkCommandBuffer c, VkPipelineBindPoint p, VkPipeline pi) { (void)c, (void)p, (void)pi; }
static int s_sets_calls;
static uint32_t s_sets_first[16], s_sets_count[16], s_sets_ndyn[16];
static VkDescriptorSet s_sets_bound[16][2];
static VKAPI_ATTR void VKAPI_CALL n_sets(VkCommandBuffer c, VkPipelineBindPoint p, VkPipelineLayout l, uint32_t f, uint32_t nc, const VkDescriptorSet *s, uint32_t nd, const uint32_t *d) {
    (void)c, (void)p, (void)l, (void)d;
    int idx = s_sets_calls++;
    if (idx < 16) {
        s_sets_first[idx] = f;
        s_sets_count[idx] = nc;
        s_sets_ndyn[idx] = nd;
        for (uint32_t i = 0; i < nc && i < 2; i++) s_sets_bound[idx][i] = s[i];
    }
}
static VKAPI_ATTR void VKAPI_CALL n_push(VkCommandBuffer c, VkPipelineLayout l, VkShaderStageFlags s, uint32_t o, uint32_t z, const void *v) { (void)c, (void)l, (void)s, (void)o, (void)z, (void)v; }
static VKAPI_ATTR void VKAPI_CALL n_draw(VkCommandBuffer c, uint32_t v, uint32_t i, uint32_t fv, uint32_t fi) { (void)c, (void)v, (void)i, (void)fv, (void)fi; }
static VKAPI_ATTR void VKAPI_CALL n_dispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) { (void)c, (void)x, (void)y, (void)z; stat_dispatch++; }
static int stat_dispatch_indirect;
static VkBuffer last_di_buf;
static VkDeviceSize last_di_off;
static VKAPI_ATTR void VKAPI_CALL n_dispatch_indirect(VkCommandBuffer c, VkBuffer b, VkDeviceSize o) {
    (void)c;
    stat_dispatch++;
    stat_dispatch_indirect++;
    last_di_buf = b;
    last_di_off = o;
}
static VKAPI_ATTR void VKAPI_CALL n_cat(VkCommandBuffer c, uint32_t na, const VkClearAttachment *ca, uint32_t nr, const VkClearRect *cr) { (void)c, (void)na, (void)ca, (void)nr, (void)cr; }
static VKAPI_ATTR void VKAPI_CALL n_rqp(VkCommandBuffer c, VkQueryPool q, uint32_t f, uint32_t n) { (void)c, (void)q, (void)f, (void)n; }
static VKAPI_ATTR void VKAPI_CALL n_ts2(VkCommandBuffer c, VkPipelineStageFlags2 s, VkQueryPool q, uint32_t n) { (void)c, (void)s, (void)q, (void)n; }
static VKAPI_ATTR VkResult VKAPI_CALL n_gqp(VkDevice d, VkQueryPool q, uint32_t f, uint32_t n, size_t s, void *p, VkDeviceSize st2, VkQueryResultFlags fl) { (void)d, (void)q, (void)f, (void)n, (void)s, (void)p, (void)st2, (void)fl; return VK_NOT_READY; }
static VKAPI_ATTR VkResult VKAPI_CALL n_cdp(VkDevice d, const VkDescriptorPoolCreateInfo *c, const VkAllocationCallbacks *a, VkDescriptorPool *p) { (void)d, (void)c, (void)a; *p = VK_NULL_HANDLE; return VK_SUCCESS; }
static _Atomic uint32_t s_ds_alloc_id;
static VKAPI_ATTR VkResult VKAPI_CALL n_ads(VkDevice d, const VkDescriptorSetAllocateInfo *c, VkDescriptorSet *s) {
    (void)d;
    for (uint32_t i = 0; i < c->descriptorSetCount; i++)
        s[i] = (VkDescriptorSet)(uintptr_t)(0x80000u + atomic_fetch_add_explicit(&s_ds_alloc_id, 1, memory_order_relaxed) + 1u);
    return VK_SUCCESS;
}
static int s_uds_calls;
static VKAPI_ATTR void VKAPI_CALL n_uds(VkDevice d, uint32_t wc, const VkWriteDescriptorSet *w, uint32_t cc, const VkCopyDescriptorSet *c) {
    (void)d, (void)wc, (void)w, (void)cc, (void)c;
    s_uds_calls++;
}
static VKAPI_ATTR VkResult VKAPI_CALL n_dsl(VkDevice d, const VkDescriptorSetLayoutCreateInfo *c, const VkAllocationCallbacks *a, VkDescriptorSetLayout *l) { (void)d, (void)c, (void)a; *l = (VkDescriptorSetLayout)(uintptr_t)0x71001; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL n_pl(VkDevice d, const VkPipelineLayoutCreateInfo *c, const VkAllocationCallbacks *a, VkPipelineLayout *l) {
    (void)d, (void)c, (void)a;
    static uint32_t pl_id;
    *l = (VkPipelineLayout)(uintptr_t)(0x60000u + (++pl_id));
    return VK_SUCCESS;
}
static _Atomic int s_gp_calls, s_dp_calls;
static _Atomic bool s_gp_fail_cache_only, s_gp_stray_on_fail;
static _Atomic uint32_t s_gp_last_flags;
static VkResult s_gp_result = VK_SUCCESS;  // (the vertex binding and out-of-memory checks: what a build returns)
static struct { uint32_t na, nb, nd; VkVertexInputAttributeDescription va[32]; VkVertexInputBindingDescription vb[17];
                VkVertexInputBindingDivisorDescriptionEXT vd[17]; } s_gp_vi;
static bool s_gp_keep_vi;
static VKAPI_ATTR VkResult VKAPI_CALL n_gp(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *c, const VkAllocationCallbacks *a, VkPipeline *p) {
    (void)d, (void)pc, (void)a;
    atomic_fetch_add_explicit(&s_gp_calls, 1, memory_order_relaxed);
    if (n && c) atomic_store_explicit(&s_gp_last_flags, (uint32_t)c[0].flags, memory_order_relaxed);
    if (n && c && (c[0].flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) &&
        atomic_load_explicit(&s_gp_fail_cache_only, memory_order_relaxed)) {
        if (p) p[0] = atomic_load_explicit(&s_gp_stray_on_fail, memory_order_relaxed) ? (VkPipeline)(uintptr_t)0xBAD1 : VK_NULL_HANDLE;
        return VK_PIPELINE_COMPILE_REQUIRED;
    }
    if (s_gp_keep_vi && n && c && c[0].pVertexInputState) {
        const VkPipelineVertexInputStateCreateInfo *v = c[0].pVertexInputState;
        memset(&s_gp_vi, 0, sizeof s_gp_vi);
        s_gp_vi.na = v->vertexAttributeDescriptionCount, s_gp_vi.nb = v->vertexBindingDescriptionCount;
        memcpy(s_gp_vi.va, v->pVertexAttributeDescriptions, s_gp_vi.na * sizeof s_gp_vi.va[0]);
        memcpy(s_gp_vi.vb, v->pVertexBindingDescriptions, s_gp_vi.nb * sizeof s_gp_vi.vb[0]);
        const VkPipelineVertexInputDivisorStateCreateInfoEXT *dv = v->pNext;
        if (dv) s_gp_vi.nd = dv->vertexBindingDivisorCount, memcpy(s_gp_vi.vd, dv->pVertexBindingDivisors, s_gp_vi.nd * sizeof s_gp_vi.vd[0]);
    }
    if (s_gp_result != VK_SUCCESS) {
        if (n && p) p[0] = VK_NULL_HANDLE;
        return s_gp_result;
    }
    if (n && p) p[0] = (VkPipeline)(uintptr_t)0x600D;
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL n_dp(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    (void)d, (void)a;
    if (p != VK_NULL_HANDLE) atomic_fetch_add_explicit(&s_dp_calls, 1, memory_order_relaxed);
}
static VKAPI_ATTR VkResult VKAPI_CALL n_csm(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) { (void)d, (void)ci, (void)a; *m = (VkShaderModule)(uintptr_t)0x7778; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL n_cp(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *c, const VkAllocationCallbacks *a, VkPipeline *p) { (void)d, (void)pc, (void)c, (void)a; for (uint32_t i = 0; i < n; i++) p[i] = (VkPipeline)(uintptr_t)0x600E; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL n_dsmp(VkDevice d, VkSampler s, const VkAllocationCallbacks *a) { (void)d, (void)s, (void)a; }
static VKAPI_ATTR void VKAPI_CALL n_dsm(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { (void)d, (void)m, (void)a; }
static VKAPI_ATTR void VKAPI_CALL n_dpl(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) { (void)d, (void)l, (void)a; }
static VKAPI_ATTR void VKAPI_CALL n_ddsl(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) { (void)d, (void)l, (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL n_csmp(VkDevice d, const VkSamplerCreateInfo *c, const VkAllocationCallbacks *a, VkSampler *s) { (void)d, (void)c, (void)a; *s = VK_NULL_HANDLE; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL n_mp(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties *m) { (void)p; memset(m, 0, sizeof *m); }
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL n_gpa(VkDevice d, const char *n) { (void)d, (void)n; return NULL; }
static VKAPI_ATTR VkResult VKAPI_CALL n_am(VkDevice d, const VkMemoryAllocateInfo *a, const VkAllocationCallbacks *c, VkDeviceMemory *m) { (void)d, (void)a, (void)c; *m = VK_NULL_HANDLE; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL n_fm(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *c) { (void)d, (void)m, (void)c; }
static VKAPI_ATTR VkResult VKAPI_CALL n_bbm(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d, (void)b, (void)m, (void)o; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL n_crbuf(VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *c, VkBuffer *b) { (void)d, (void)ci, (void)c; *b = VK_NULL_HANDLE; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL n_dbuf(VkDevice d, VkBuffer b, const VkAllocationCallbacks *c) { (void)d, (void)b, (void)c; }
static VKAPI_ATTR void VKAPI_CALL n_db(VkCommandBuffer c, float k, float cl, float s) { (void)c, (void)k, (void)cl, (void)s; }
static VKAPI_ATTR void VKAPI_CALL n_bc(VkCommandBuffer c, const float b[4]) { (void)c, (void)b; }
static VKAPI_ATTR void VKAPI_CALL n_scm(VkCommandBuffer c, VkStencilFaceFlags f, uint32_t m) { (void)c, (void)f, (void)m; }
static VKAPI_ATTR void VKAPI_CALL n_bib(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t) { (void)c, (void)b, (void)o, (void)t; }
static int s_bvb_calls;
static uint32_t s_bvb_first[16], s_bvb_count[16];
static VKAPI_ATTR void VKAPI_CALL n_bvb(VkCommandBuffer c, uint32_t f, uint32_t n, const VkBuffer *b, const VkDeviceSize *o) {
    (void)c, (void)b, (void)o;
    int idx = s_bvb_calls++;
    if (idx < 16) { s_bvb_first[idx] = f; s_bvb_count[idx] = n; }
}
static VKAPI_ATTR void VKAPI_CALL n_di(VkCommandBuffer c, uint32_t ic, uint32_t nc, uint32_t fi, int32_t vo, uint32_t fn) { (void)c, (void)ic, (void)nc, (void)fi, (void)vo, (void)fn; }
static VKAPI_ATTR void VKAPI_CALL n_cm(VkCommandBuffer c, VkCullModeFlags m) { (void)c, (void)m; }
static VKAPI_ATTR void VKAPI_CALL n_ff(VkCommandBuffer c, VkFrontFace f) { (void)c, (void)f; }
static VKAPI_ATTR void VKAPI_CALL n_pt(VkCommandBuffer c, VkPrimitiveTopology t) { (void)c, (void)t; }
static VKAPI_ATTR void VKAPI_CALL n_b32(VkCommandBuffer c, VkBool32 e) { (void)c, (void)e; }
static VKAPI_ATTR void VKAPI_CALL n_dco(VkCommandBuffer c, VkCompareOp o) { (void)c, (void)o; }
static VKAPI_ATTR void VKAPI_CALL n_sop(VkCommandBuffer c, VkStencilFaceFlags f, VkStencilOp a, VkStencilOp b, VkStencilOp d, VkCompareOp o) { (void)c, (void)f, (void)a, (void)b, (void)d, (void)o; }
static VKAPI_ATTR void VKAPI_CALL n_svi(VkCommandBuffer c, uint32_t nb, const VkVertexInputBindingDescription2EXT *b, uint32_t na, const VkVertexInputAttributeDescription2EXT *a) { (void)c, (void)nb, (void)b, (void)na, (void)a; }
static VKAPI_ATTR void VKAPI_CALL n_vrs(VkCommandBuffer c, const VkExtent2D *fs, const VkFragmentShadingRateCombinerOpKHR op[2]) { (void)c, (void)fs, (void)op; }
static VKAPI_ATTR VkResult VKAPI_CALL n_pep(VkDevice d, const VkPipelineInfoKHR *p, uint32_t *n, VkPipelineExecutablePropertiesKHR *o) { (void)d, (void)p, (void)o; if (n) *n = 0; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL n_pes(VkDevice d, const VkPipelineExecutableInfoKHR *p, uint32_t *n, VkPipelineExecutableStatisticKHR *o) { (void)d, (void)p, (void)o; if (n) *n = 0; return VK_SUCCESS; }

PFN_vkCreateDescriptorPool vkCreateDescriptorPool = n_cdp; PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets = n_ads;
PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets = n_uds; PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout = n_dsl;
PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout = n_ddsl; PFN_vkCreateShaderModule vkCreateShaderModule = n_csm; PFN_vkDestroyShaderModule vkDestroyShaderModule = n_dsm;
PFN_vkCreatePipelineLayout vkCreatePipelineLayout = n_pl; PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout = n_dpl;
PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines = n_gp; PFN_vkCreateComputePipelines vkCreateComputePipelines = n_cp;
PFN_vkDestroyPipeline vkDestroyPipeline = n_dp; PFN_vkCreateSampler vkCreateSampler = n_csmp; PFN_vkDestroySampler vkDestroySampler = n_dsmp;
PFN_vkCreateCommandPool vkCreateCommandPool = mc_cpool; PFN_vkResetCommandPool vkResetCommandPool = mr_cpool;
PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = ma_cbs; PFN_vkBeginCommandBuffer vkBeginCommandBuffer = mb_cb;
PFN_vkEndCommandBuffer vkEndCommandBuffer = me_cb; PFN_vkResetDescriptorPool vkResetDescriptorPool = mr_dpool;
PFN_vkCreateQueryPool vkCreateQueryPool = mc_qpool; PFN_vkDestroyFence vkDestroyFence = md_fence;
PFN_vkCreateFence vkCreateFence = mc_fence; PFN_vkResetFences vkResetFences = m_rfences;
PFN_vkWaitForFences vkWaitForFences = m_wfences; PFN_vkWaitSemaphores vkWaitSemaphores = m_wsems;
PFN_vkGetSemaphoreCounterValue vkGetSemaphoreCounterValue = m_gsem; PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties = m_fprops;
PFN_vkCreateImageView vkCreateImageView = mc_view; PFN_vkDestroyImageView vkDestroyImageView = md_view;
PFN_vkCmdClearColorImage vkCmdClearColorImage = m_clr_col; PFN_vkCmdClearDepthStencilImage vkCmdClearDepthStencilImage = m_clr_ds;
PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage = m_b2i; PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer = m_i2b;
PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2 = m_bar2; PFN_vkQueueSubmit2 vkQueueSubmit2 = m_submit2;
PFN_vkCmdSetViewport vkCmdSetViewport = n_vp; PFN_vkCmdSetScissor vkCmdSetScissor = n_sc;
PFN_vkCmdCopyBuffer vkCmdCopyBuffer = n_cbuf; PFN_vkCmdCopyImage vkCmdCopyImage = m_copy_img;
PFN_vkCmdBlitImage vkCmdBlitImage = n_blit; PFN_vkCmdResolveImage vkCmdResolveImage = n_res;
PFN_vkCmdBindPipeline vkCmdBindPipeline = n_pipe; PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets = n_sets;
PFN_vkCmdPushConstants vkCmdPushConstants = n_push; PFN_vkCmdDraw vkCmdDraw = n_draw;
PFN_vkCmdDispatch vkCmdDispatch = n_dispatch;
PFN_vkCmdDispatchIndirect vkCmdDispatchIndirect = n_dispatch_indirect;
PFN_vkCmdClearAttachments vkCmdClearAttachments = n_cat; PFN_vkCmdResetQueryPool vkCmdResetQueryPool = n_rqp;
PFN_vkCmdWriteTimestamp2 vkCmdWriteTimestamp2 = n_ts2; PFN_vkGetQueryPoolResults vkGetQueryPoolResults = n_gqp;
PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties = n_mp;
PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = n_gpa; PFN_vkAllocateMemory vkAllocateMemory = n_am;
PFN_vkFreeMemory vkFreeMemory = n_fm; PFN_vkBindBufferMemory vkBindBufferMemory = n_bbm;
PFN_vkCreateBuffer vkCreateBuffer = n_crbuf; PFN_vkDestroyBuffer vkDestroyBuffer = n_dbuf;
PFN_vkCmdSetDepthBias vkCmdSetDepthBias = n_db; PFN_vkCmdSetBlendConstants vkCmdSetBlendConstants = n_bc;
PFN_vkCmdSetStencilCompareMask vkCmdSetStencilCompareMask = n_scm;
PFN_vkCmdSetStencilWriteMask vkCmdSetStencilWriteMask = n_scm;
PFN_vkCmdSetStencilReference vkCmdSetStencilReference = n_scm;
PFN_vkCmdBindIndexBuffer vkCmdBindIndexBuffer = n_bib; PFN_vkCmdBindVertexBuffers vkCmdBindVertexBuffers = n_bvb;
PFN_vkCmdDrawIndexed vkCmdDrawIndexed = n_di; PFN_vkCmdSetCullMode vkCmdSetCullMode = n_cm;
PFN_vkCmdSetFrontFace vkCmdSetFrontFace = n_ff; PFN_vkCmdSetPrimitiveTopology vkCmdSetPrimitiveTopology = n_pt;
PFN_vkCmdSetDepthTestEnable vkCmdSetDepthTestEnable = n_b32; PFN_vkCmdSetDepthWriteEnable vkCmdSetDepthWriteEnable = n_b32;
PFN_vkCmdSetDepthCompareOp vkCmdSetDepthCompareOp = n_dco; PFN_vkCmdSetStencilTestEnable vkCmdSetStencilTestEnable = n_b32;
PFN_vkCmdSetStencilOp vkCmdSetStencilOp = n_sop; PFN_vkCmdSetDepthBiasEnable vkCmdSetDepthBiasEnable = n_b32;
PFN_vkCmdSetPrimitiveRestartEnable vkCmdSetPrimitiveRestartEnable = n_b32;
PFN_vkCmdSetVertexInputEXT vkCmdSetVertexInputEXT = n_svi;
PFN_vkCmdSetFragmentShadingRateKHR vkCmdSetFragmentShadingRateKHR = n_vrs;
PFN_vkGetPipelineExecutablePropertiesKHR vkGetPipelineExecutablePropertiesKHR = n_pep;
PFN_vkGetPipelineExecutableStatisticsKHR vkGetPipelineExecutableStatisticsKHR = n_pes;

// ---- guest texture & test helpers
static uint8_t *guest_mem; static size_t guest_off; static NvnPool g_pool;
static uint8_t *alloc_guest(size_t n) {
    size_t al = (n + 4095ull) & ~4095ull; assert(guest_off + al <= (8u << 20));
    uint8_t *p = guest_mem + guest_off; guest_off += al; memset(p, 0, al); return p;
}
static NvnTexture make_tex(uint32_t fmt, uint32_t w, uint32_t h, uint32_t flags, uint16_t fill16) {
    const FormatInfo *fi = nvn_format_info(fmt);
    NvnTexture t = {.target = 1, .format = fmt, .flags = flags, .width = w, .height = h, .depth = 1, .levels = 1, .samples = 1,
                    .layout = {.width = w, .height = h, .depth = 1, .layers = 1, .levels = 1, .fmt = fi}};
    tegra_layout_init(&t.layout);
    size_t sz = tegra_total_size(&t.layout); uint8_t *mem = alloc_guest(sz);
    t.pool = &g_pool; t.pool_offset = (uint64_t)(size_t)(mem - guest_mem); t.addr = (uint64_t)(uintptr_t)mem;
    LevelLayout l = tegra_level(&t.layout, 0);
    if (flags & 0x40) {
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) memcpy(mem + ((size_t)y * l.wb + x) * fi->bpb, &fill16, 2);
    } else {
        uint8_t *lin = calloc((size_t)w * h, fi->bpb);
        for (uint32_t i = 0; i < w * h; i++) memcpy(lin + (size_t)i * fi->bpb, &fill16, 2);
        tegra_swizzle(lin, mem, l.wb, l.hb, 1, fi->bpb, l.block_height_log2, 0); free(lin);
    }
    guest_mark_dirty(mem, sz); return t;
}
static void write_texel(const NvnTexture *t, uint32_t x, uint32_t y, uint16_t val) {
    const FormatInfo *fi = t->layout.fmt; uint8_t *mem = (uint8_t *)(uintptr_t)t->addr; LevelLayout l = tegra_level(&t->layout, 0);
    if (t->flags & 0x40) { guest_write(mem + ((size_t)y * l.wb + x) * fi->bpb, &val, 2); return; }
    uint8_t *lin = calloc((size_t)l.wb * l.hb, fi->bpb), *swz = calloc(1, tegra_total_size(&t->layout));
    tegra_deswizzle(mem, lin, l.wb, l.hb, 1, fi->bpb, l.block_height_log2, 0);
    memcpy(lin + ((size_t)y * l.wb + x) * fi->bpb, &val, 2);
    tegra_swizzle(lin, swz, l.wb, l.hb, 1, fi->bpb, l.block_height_log2, 0);
    for (size_t i = 0; i < tegra_total_size(&t->layout); i++) if (swz[i] != mem[i]) guest_write(mem + i, &swz[i], 1);
    free(swz); free(lin);
}
static uint16_t read_texel0(const NvnTexture *t, uint32_t x, uint32_t y) {
    const FormatInfo *fi = t->layout.fmt; const uint8_t *mem = (const uint8_t *)(uintptr_t)t->addr; LevelLayout l = tegra_level(&t->layout, 0);
    uint16_t v = 0;
    if (t->flags & 0x40) { memcpy(&v, mem + ((size_t)y * l.wb + x) * fi->bpb, 2); return v; }
    uint8_t *lin = calloc((size_t)t->width * t->height, fi->bpb);
    tegra_deswizzle(mem, lin, l.wb, l.hb, 1, fi->bpb, l.block_height_log2, 0);
    memcpy(&v, lin + ((size_t)y * t->width + x) * fi->bpb, 2); free(lin); return v;
}
static void reset_pass(NvnTexture *c0, NvnTexture *c1, uint32_t chmask, const CmdRec *rec) {
    memset(&st, 0, sizeof st); st.rt.ncolor = c1 ? 2 : 1; st.rt.color[0] = c0; st.rt.color[1] = c1; st.channel_mask = chmask;
    st.scissor[0][2] = c0->width; st.scissor[0][3] = c0->height; st.rt_dirty = true; g_cur_rec = rec; memset(last_lop, 0, sizeof last_lop);
}
static int failures;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", name); failures += !ok; }

typedef struct {
    uint8_t buf[64];
    _Atomic bool stop;
} SeqStressCtx;

static void *seqlock_writer_fn(void *arg) {
    SeqStressCtx *ctx = (SeqStressCtx *)arg;
    for (int i = 0; i < 4000; i++) {
        cbwin_write_begin();
        memset(ctx->buf, (i & 1) ? 0xA1 : 0xB2, sizeof ctx->buf);
        cbwin_write_end();
    }
    atomic_store_explicit(&ctx->stop, true, memory_order_release);
    return NULL;
}

#ifdef __ANDROID__
static NvnTexture make_bc_tex(uint32_t fmt, uint32_t w, uint32_t h, uint32_t flags, uint32_t target, uint32_t samples) {
    const FormatInfo *fi = nvn_format_info(fmt);
    return (NvnTexture){.target = target, .format = fmt, .flags = flags, .width = w, .height = h,
                        .depth = 1, .levels = 1, .samples = samples,
                        .layout = {.width = w, .height = h, .depth = 1, .layers = 1, .levels = 1, .fmt = fi}};
}

static bool run_bc_astc_cfg_fork(const char *ext_v, const char *bc1_v, const char *bc3_v, const char *bc5_v,
                                 bool exp1, bool exp3, bool exp5) {
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        if (ext_v) setenv("LARECOMP_BC_ASTC_EXT", ext_v, 1); else unsetenv("LARECOMP_BC_ASTC_EXT");
        if (bc1_v) setenv("LARECOMP_BC1_ASTC", bc1_v, 1); else unsetenv("LARECOMP_BC1_ASTC");
        if (bc3_v) setenv("LARECOMP_BC3_ASTC", bc3_v, 1); else unsetenv("LARECOMP_BC3_ASTC");
        if (bc5_v) setenv("LARECOMP_BC5_ASTC", bc5_v, 1); else unsetenv("LARECOMP_BC5_ASTC");
        mock_no_bc = true;
        bool b1 = false, b3 = false, b5 = false;
        bc_astc_cfg(&b1, &b3, &b5);
        _exit((b1 == exp1 && b3 == exp3 && b5 == exp5) ? 0 : 1);
    }
    int st_w = 0;
    return waitpid(pid, &st_w, 0) == pid && WIFEXITED(st_w) && WEXITSTATUS(st_w) == 0;
}
#endif

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setenv("LARECOMP_TEX_DISCARD", "1", 1); setenv("LARECOMP_WRITEBACK_MAX", "262144", 1);
#ifdef MAP_FIXED_NOREPLACE
    guest_mem = mmap((void *)(uintptr_t)(HEAP_BASE + (1u << 20)), 8u << 20, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
#else
    guest_mem = MAP_FAILED;
#endif
    if (guest_mem == MAP_FAILED)
        guest_mem = mmap((void *)(uintptr_t)(HEAP_BASE + (1u << 20)), 8u << 20, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(guest_mem != MAP_FAILED && (uintptr_t)guest_mem >= HEAP_BASE &&
           (uintptr_t)guest_mem - HEAP_BASE + (8u << 20) <= HEAP_MAX &&
           (((uintptr_t)guest_mem - HEAP_BASE + (8u << 20)) >> 12) <= sizeof mock_dirty);
    maxwell_gmem_base = HEAP_BASE; g_pool = (NvnPool){.storage = (uint64_t)(uintptr_t)guest_mem, .size = 8u << 20};

    // 1. Core #296: 64x64 linear R16G16B16A16_UNORM write-back RT drawn along 3 rows with LOAD_OP_LOAD.
    stat_b2i = 0; NvnTexture t1 = make_tex(0x2a, 64, 64, 0x40, 0x24cb);
    reset_pass(&t1, NULL, 0xF, NULL); begin_pass(); sim_draw_rows(0, 3, 0x24cd); vk_end_pass(); renderer_flush();
    int nz = 0; for (uint32_t y = 0; y < 64; y++) for (uint32_t x = 0; x < 64; x++) if (read_texel0(&t1, x, y)) nz++;
    check("#296 partial LOAD_OP_LOAD writeback preserves untouched CPU texels",
          last_lop[0] == VK_ATTACHMENT_LOAD_OP_LOAD && stat_b2i == 1 && read_texel0(&t1, 10, 1) == 0x24cd && read_texel0(&t1, 10, 40) == 0x24cb && nz == 4096);

    // 2. Whole-target CMD_CLEAR_COLOR -> LOAD_OP_CLEAR skips initial upload; partial MRT clear uploads larger RT.
    _Alignas(CmdRec) uint8_t cbuf[sizeof(CmdRec) + 16 + sizeof(CmdRec)] = {0};
    CmdRec *clr = (CmdRec *)cbuf; clr->op = CMD_CLEAR_COLOR; clr->size = (uint32_t)(sizeof(CmdRec) + 16); clr->x[2] = 0xF;
    stat_b2i = 0; NvnTexture t2 = make_tex(0x2a, 64, 64, 0x40, 0x24cb);
    reset_pass(&t2, NULL, 0xF, clr); begin_pass(); sim_draw_rows(0, 3, 0x24cd); vk_end_pass(); renderer_flush();
    check("whole-target LOAD_OP_CLEAR skips upload", last_lop[0] == VK_ATTACHMENT_LOAD_OP_CLEAR && !stat_b2i && read_texel0(&t2, 10, 40) == 0);
    NvnTexture t3a = make_tex(0x2a, 128, 128, 0x40, 0x24cb), t3b = make_tex(0x2a, 64, 64, 0x40, 0x24cb); renderer_mark_gpu_owned(&t3b);
    stat_b2i = 0; reset_pass(&t3a, &t3b, 0xFF, clr); begin_pass(); vk_end_pass(); renderer_flush();
    check("partial-area MRT clear still uploads larger write-back attachment", last_lop[0] == VK_ATTACHMENT_LOAD_OP_CLEAR && stat_b2i == 1 && read_texel0(&t3a, 100, 100) == 0x24cb);

    // 3. Already gpu_owned target adds 0 uploads and 0 extra pass barriers; duplicate slot + tex_discard skip on RT.
    stat_b2i = stat_bar = stat_up_bar = 0; write_texel(&t1, 10, 40, 0x1111);
    reset_pass(&t1, NULL, 0xF, NULL); begin_pass(); vk_end_pass(); int pb = stat_bar, ub = stat_up_bar; renderer_flush();
    check("gpu_owned target skips re-upload and extra barriers", !stat_b2i && !ub && pb == 3 && read_texel0(&t1, 10, 40) == 0x24cb);
    stat_b2i = 0; NvnTexture t5d = make_tex(0x2a, 64, 64, 0x40, 0x24cb), t5b = make_tex(0x2a, 128, 128, 0x0, 0x24cb);
    reset_pass(&t5d, &t5d, 0xF0, NULL); begin_pass(); sim_draw_rows(0, 2, 0x24cd); vk_end_pass(); renderer_flush();
    reset_pass(&t5b, NULL, 0xF, NULL); begin_pass(); sim_draw_rows(0, 2, 0x24cd); vk_end_pass(); renderer_flush();
    check("duplicate slot uploads once and tex_discard skips RT guest pages",
          stat_b2i == 2 && !((TexBackend *)t5b.backend)->discarded && read_texel0(&t5d, 5, 40) == 0x24cb && read_texel0(&t5b, 64, 64) == 0x24cb);

    // 4. Intra-submission uploaded=1 && !gpu_owned CPU write -> s->main upload preserves V1 for prior draws and V2 for pass & open-pass resolve_feedback.
    for (int pt = 1; pt >= 0; pt--) {
        mock_pt_enabled = pt != 0; memset(mock_dirty, 0, sizeof mock_dirty); s_frame_counter = 300 + (uint64_t)pt * 10;
        NvnTexture t = make_tex(0x2a, 64, 64, 0x40, 0x1111); uint16_t v1_seen = 0;
        stat_b2i = stat_in_up = stat_in_main = stat_sc_bar = 0;
        vk_tex(&t, false); sim_sample(&t, 10, 40, &v1_seen); write_texel(&t, 10, 40, 0x2222);
        reset_pass(&t, NULL, 0xF, NULL); begin_pass(); sim_draw_rows(0, 2, 0x3333); vk_end_pass(); renderer_flush();
        check(pt ? "intra-submission s->main upload (page tracking on)" : "intra-submission s->main upload (page tracking off)",
              v1_seen == 0x1111 && stat_in_up == 1 && stat_in_main == 1 && stat_sc_bar == 2 && read_texel0(&t, 10, 40) == 0x2222);
    }
    mock_pt_enabled = true;

    // 5. Stagger-skipped frame bypass + unchanged uploaded=1 -> gpu_owned zero-overhead.
    s_frame_counter = 400;
    NvnTexture ts = make_tex(0x06, 64, 64, 0x0, 0x1111); vk_tex(&ts, false); renderer_flush();
    while (((++s_frame_counter + ((uintptr_t)ts.backend >> 6)) & 7) == 0) {}
    write_texel(&ts, 1, 0, 0x5555); reset_pass(&ts, NULL, 0xF, NULL); begin_pass(); sim_draw_rows(63, 1, 0x6666); vk_end_pass(); renderer_flush();
    check("stagger-skipped CPU mutation syncs before gpu_owned", read_texel0(&ts, 1, 0) == 0x5555 && read_texel0(&ts, 0, 0) == 0x1111 && read_texel0(&ts, 0, 63) == 0x6666);
    NvnTexture tu = make_tex(0x2a, 64, 64, 0x40, 0x24cb); vk_tex(&tu, false); renderer_flush();
    stat_b2i = stat_up_bar = stat_sc_bar = 0; reset_pass(&tu, NULL, 0xF, NULL); begin_pass(); vk_end_pass(); renderer_flush();
    check("unchanged uploaded=1 -> gpu_owned adds 0 uploads and 0 barriers", !stat_b2i && !stat_up_bar && !stat_sc_bar && ((TexBackend *)tu.backend)->gpu_owned);

    // 6. Open-pass resolve_feedback + Turnip in-place feedback + destroy pointer cleanup.
    s_frame_counter = 500;
    NvnTexture tp = make_tex(0x2a, 64, 64, 0x40, 0x7777), tr = make_tex(0x2a, 64, 64, 0x40, 0x1111);
    vk_tex(&tr, false); renderer_flush();
    reset_pass(&tp, NULL, 0xF, NULL); begin_pass(); sim_draw_rows(0, 1, 0x7778); assert(in_pass);
    write_texel(&tr, 10, 40, 0x2222);
    NvnTexEntry ents[2] = {[1] = {.tex = &tr}}; NvnDescPool dpool = {.count = 2, .entries = ents};
    ShaderInfo vs = {.stage = STAGE_VERTEX}, fs = {.stage = STAGE_FRAGMENT, .ntex = 1, .tex = {[0] = {.handle_offset = 0x20, .type = TEXTYPE_2D}}};
    Prog pr = {.vi = &vs, .fi = &fs, .fs_out_mask = 0xF};
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull; nfeedback = stat_in_main = stat_sc_bar = 0;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; begin_pass(); sim_draw_rows(0, 2, 0x3333); vk_end_pass(); renderer_flush();
    MockImg *sn0 = nfeedback == 1 && feedback_snap[0] ? find_img(feedback_snap[0]->image) : NULL; uint16_t s_texel = 0;
    if (sn0) memcpy(&s_texel, sn0->px + ((size_t)40 * sn0->w + 10) * sn0->bpb, 2);
    check("open-pass resolve_feedback ends P0 before s->main copy and snapshots V2", stat_in_main == 1 && stat_sc_bar == 2 && s_texel == 0x2222);

    // Sample an attachment without writing it in the draw immediately after a clear.
    CmdRec *clear_end = (CmdRec *)(cbuf + clr->size);
    clear_end->op = CMD_END;
    const int clear_widths[] = {64, 32, 0};
    for (int i = 0; i < 3; i++) {
        reset_pass(&tr, NULL, 0xF, NULL);
        st.tpool = &dpool;
        st.tex[1][0] = 0x100001ull;
        st.scissor[0][2] = clear_widths[i];
        exec_list((uintptr_t)clr, 0);
        uint64_t before = stat_feedback_copies;
        { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 0); };
        bool copied = nfeedback == 1 && !in_pass && stat_feedback_copies == before + 1;
        if (i == 0)
            check("loadOp clear followed by read-only sampling takes feedback path",
                  last_lop[0] == VK_ATTACHMENT_LOAD_OP_CLEAR && copied);
        else if (i == 1)
            check("scissored explicit clear followed by read-only sampling takes feedback path",
                  last_lop[0] == VK_ATTACHMENT_LOAD_OP_LOAD && copied);
        else
            check("empty clear leaves read-only sampling in pass", in_pass && !nfeedback && stat_feedback_copies == before);
        renderer_flush();
    }

    backend_texture_destroyed(&tr); tr = make_tex(0x2a, 64, 64, 0x40, 0x1111); vk_tex(&tr, false); renderer_flush();
    mock_turnip = true; g_inplace_copy = -1; stat_inplace_breaks = 0; write_texel(&tr, 10, 40, 0x4444);
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; snapshots_mark_fb_dirty(&tr); begin_pass(); ninplace = 0; sim_draw_rows(0, 2, 0x3333);
    pass_written |= 1; st.rt_dirty = false; { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_ip = !stat_inplace_breaks && !st.rt_dirty && read_texel0(&tr, 10, 40) == 0x4444;
    mock_turnip = false; g_inplace_copy = -1; backend_texture_destroyed(&tr); tr = make_tex(0x2a, 64, 64, 0x40, 0x5555);
    vk_tex(&tr, false); renderer_flush(); uint64_t fb0 = stat_feedback_copies;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; begin_pass(); vk_end_pass(); renderer_flush();
    check("Turnip in-place feedback keeps snap_ok & destroy clears dead snapshot pointers", ok_ip && stat_feedback_copies == fb0 + 1);

    // 6b. Mali (vendorID 0x13B5) in-place feedback on Automatic (-1, #549 / 9f46f29) and on "On",
    // mid-pass break tracking, empty/non-empty env precedence, and non-Turnip/non-Mali negative control.
    g_vk.props.vendorID = 0x13B5; mock_turnip = false; g_settings.inplace_reads = -1; g_inplace_copy = -1;
    unsetenv("LARECOMP_FEEDBACK_INPLACE"); unsetenv("LARECOMP_FEEDBACK_COPY");
    backend_texture_destroyed(&tr); tr = make_tex(0x2a, 64, 64, 0x40, 0x1111); vk_tex(&tr, false); renderer_flush();
    stat_inplace_breaks = 0; uint64_t fb_mali0 = stat_feedback_copies;

    // Mali Automatic (-1) reads in place since #549 (exec.c: vk_driver_is_mali && setting != 0).
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_mali_auto_copy = g_inplace_copy == 0 && stat_feedback_copies == fb_mali0;

    // Explicit Settings "On" (inplace_reads = 1) enables in-place reads on Mali + mid-pass break on barrier.
    snapshots_invalidate(&tr);
    g_settings.inplace_reads = 1; g_inplace_copy = -1;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; snapshots_mark_fb_dirty(&tr); begin_pass(); ninplace = 0; sim_draw_rows(0, 2, 0x3333);
    pass_written |= 1; st.rt_dirty = false; { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); };
    bool ok_same_pass = !g_inplace_copy && !stat_inplace_breaks && !st.rt_dirty;
    snapshots_flush_fb_dirty("barrier");
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); };
    bool ok_mali_break = stat_inplace_breaks == 1 && st.rt_dirty && stat_feedback_copies == fb_mali0;
    vk_end_pass(); renderer_flush();

    snapshots_invalidate(&tr);
    g_settings.inplace_reads = 0; g_inplace_copy = -1;  // explicit setting=0 forces copies on Mali
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_set_off = g_inplace_copy == 1 && stat_feedback_copies == fb_mali0 + 1;

    setenv("LARECOMP_FEEDBACK_INPLACE", "1", 1); g_inplace_copy = -1;  // LARECOMP_FEEDBACK_INPLACE=1 overrides setting=0
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_fi_on = g_inplace_copy == 0 && stat_feedback_copies == fb_mali0 + 1;

    snapshots_invalidate(&tr);
    setenv("LARECOMP_FEEDBACK_INPLACE", "0", 1); g_settings.inplace_reads = 1; g_inplace_copy = -1;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_fi_off = g_inplace_copy == 1 && stat_feedback_copies == fb_mali0 + 2;

    // LARECOMP_FEEDBACK_COPY=1 takes precedence over LARECOMP_FEEDBACK_INPLACE=1 and settings=1.
    snapshots_invalidate(&tr);
    setenv("LARECOMP_FEEDBACK_COPY", "1", 1); setenv("LARECOMP_FEEDBACK_INPLACE", "1", 1);
    g_settings.inplace_reads = 1; g_inplace_copy = -1;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_fb_copy_prec = g_inplace_copy == 1 && stat_feedback_copies == fb_mali0 + 3;
    unsetenv("LARECOMP_FEEDBACK_COPY"); unsetenv("LARECOMP_FEEDBACK_INPLACE");

    // Non-Turnip, non-Mali GPU (vendorID 0x5143) even with settings=1 keeps feedback copies.
    snapshots_invalidate(&tr);
    g_vk.props.vendorID = 0x5143; g_settings.inplace_reads = 1; g_inplace_copy = -1;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_non_mali_off = g_inplace_copy == 1 && stat_feedback_copies == fb_mali0 + 4;

    // Empty LARECOMP_FEEDBACK_INPLACE="" does not block settings (-1 and 1 both in place on Mali).
    snapshots_invalidate(&tr);
    g_vk.props.vendorID = 0x13B5; setenv("LARECOMP_FEEDBACK_INPLACE", "", 1);
    g_settings.inplace_reads = -1; g_inplace_copy = -1;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_empty_auto = g_inplace_copy == 0 && stat_feedback_copies == fb_mali0 + 4;
    g_settings.inplace_reads = 1; g_inplace_copy = -1;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_empty_on = g_inplace_copy == 0 && stat_feedback_copies == fb_mali0 + 4;
    unsetenv("LARECOMP_FEEDBACK_INPLACE");

    // AB("copy") == 1 forces feedback copy on Mali even when g_inplace_copy == 0.
    snapshots_invalidate(&tr);
    g_vk.props.vendorID = 0x13B5; g_settings.inplace_reads = 1; g_inplace_copy = -1;
    setenv("LARECOMP_AB", "1:copy", 1); ab_n = -1; s_frame_counter = 1;
    reset_pass(&tr, NULL, 0xF, NULL); st.tpool = &dpool; st.tex[1][0] = 0x100001ull;
    { Prog *rf_p_ = &pr; resolve_feedback(&rf_p_, 1); }; vk_end_pass(); renderer_flush();
    bool ok_ab_copy = g_inplace_copy == 0 && stat_feedback_copies == fb_mali0 + 5;
    unsetenv("LARECOMP_AB"); ab_n = -1; s_frame_counter = 500;

    check("Mali (0x13B5) in-place feedback on Automatic and On, pass-break, and env/setting matrix",
          ok_mali_auto_copy && ok_same_pass && ok_mali_break && ok_set_off && ok_fi_on && ok_fi_off &&
          ok_fb_copy_prec && ok_non_mali_off && ok_empty_auto && ok_empty_on && ok_ab_copy);
    g_vk.props.vendorID = 0; g_settings.inplace_reads = 0; g_inplace_copy = -1;

    // 7. tex_discarded_bytes accounting stays accurate across re-upload and destroy_image.
    tex_discarded_bytes = 0; uint64_t disc = 0;
    NvnTexture td1 = make_tex(0x2a, 128, 128, 0x0, 0x1234), td2 = make_tex(0x2a, 128, 128, 0x0, 0x5678);
    vk_tex(&td1, false); renderer_flush(); vk_texture_guest_bytes(&disc);
    uint64_t d_after_up = disc;
    while (((++s_frame_counter + ((uintptr_t)td1.backend >> 6)) & 7) != 0) {}
    write_texel(&td1, 4, 4, 0x4242); vk_tex(&td1, false); renderer_flush(); vk_texture_guest_bytes(&disc);
    uint64_t d_after_reup = disc;
    vk_tex(&td2, false); renderer_flush(); uint64_t d_before_del = 0; vk_texture_guest_bytes(&d_before_del);
    backend_texture_destroyed(&td2); vk_texture_guest_bytes(&disc);
    backend_texture_destroyed(&td1);
    check("undiscard lowers tex_discarded_bytes on re-upload and destroy_image (0 drift)",
          d_after_up == 131072 && d_after_reup == 0 && d_before_del == 131072 && disc == 0);

    {
        // 8. Integration: compute dispatch chaining in gcopy_mode, cs_writes_image barrier deferral, and vk_submit_extra flush.
    gcopy_mode = false; dchain = false; dchain_after = false; dchain_env = -1;
    unsetenv("LARECOMP_VK_DISPATCH_CHAIN");
    renderer_flush();

    ShaderInfo si_plain = {.stage = STAGE_COMPUTE};
    ShaderInfo si_img = {.stage = STAGE_COMPUTE, .ntex = 1, .tex = {[0] = {.type = TEXTYPE_2D, .is_image = true}}};
    ShaderInfo si_gstore = {.stage = STAGE_COMPUTE, .uses_gmem_map = true, .uses_gmem_store = true};
    CsProg *cp_plain = calloc(1, sizeof *cp_plain);
    CsProg *cp_img = calloc(1, sizeof *cp_img);
    CsProg *cp_gstore = calloc(1, sizeof *cp_gstore);
    assert(cp_plain && cp_img && cp_gstore);
    cp_plain->si = cp_plain->p.vi = &si_plain;
    atomic_store(&cp_plain->p.state, 1);
    cp_img->si = cp_img->p.vi = &si_img;
    atomic_store(&cp_img->p.state, 1);
    cp_gstore->si = cp_gstore->p.vi = &si_gstore;
    atomic_store(&cp_gstore->p.state, 1);

    NvnProgram prog_plain = {.stages = {[5] = {.code_addr = 0x90000100ull}}};
    NvnProgram prog_img = {.stages = {[5] = {.code_addr = 0x90000200ull}}};
    NvnProgram prog_gstore = {.stages = {[5] = {.code_addr = 0x90000300ull}}};
    VkObjectEntry *e_plain = vk_object_slot(&compute_cache, prog_plain.stages[5].code_addr);
    VkObjectEntry *e_img = vk_object_slot(&compute_cache, prog_img.stages[5].code_addr);
    VkObjectEntry *e_gstore = vk_object_slot(&compute_cache, prog_gstore.stages[5].code_addr);
    e_plain->object = cp_plain;
    e_img->object = cp_img;
    e_gstore->object = cp_gstore;

    int bar0 = stat_bar, disp0 = stat_dispatch; uint64_t dc0 = stat_dchained;
    _Alignas(CmdRec) CmdRec dcmds[8];
    memset(dcmds, 0, sizeof dcmds);
    dcmds[0] = (CmdRec){.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&prog_img}};
    dcmds[1] = (CmdRec){.op = CMD_DISPATCH, .size = sizeof(CmdRec), .x = {1, 1, 1}};
    dcmds[2] = (CmdRec){.op = CMD_UPDATE_UNIFORM_BUFFER, .size = sizeof(CmdRec)};  // dchain_keeps, sz=0
    dcmds[3] = (CmdRec){.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&prog_plain}};
    dcmds[4] = (CmdRec){.op = CMD_DISPATCH, .size = sizeof(CmdRec), .x = {1, 1, 1}};
    dcmds[5] = (CmdRec){.op = CMD_BARRIER, .size = sizeof(CmdRec)};  // non-dchain_keeps: flushes dchain_after
    dcmds[6] = (CmdRec){.op = CMD_END, .size = sizeof(CmdRec)};
    exec_list((uint64_t)(uintptr_t)dcmds, 0);
    bool ok_dchain_seq = (stat_dispatch - disp0 == 2) && (stat_dchained - dc0 == 1) &&
                         (stat_bar - bar0 == 2) && !dchain && !dchain_after;

    // gcopy_mode storing dispatch chains with subsequent dispatch and arms dchain_after.
    gcopy_mode = true;
    int barg0 = stat_bar, dispg0 = stat_dispatch; uint64_t dcg0 = stat_dchained;
    dcmds[0].x[0] = (uint64_t)(uintptr_t)&prog_gstore;
    exec_list((uint64_t)(uintptr_t)dcmds, 0);
    bool ok_gcopy_chain = (stat_dispatch - dispg0 == 2) && (stat_dchained - dcg0 == 1) &&
                          (stat_bar - barg0 == 2) && !dchain && !dchain_after;
    gcopy_mode = false;

    // Non-dchain_keeps op when dchain == false && dchain_after == true (e.g. gfast_n > 0) must still flush barrier.
    _Alignas(CmdRec) CmdRec bar_end[2] = {
        {.op = CMD_BARRIER, .size = sizeof(CmdRec)},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    int bar1 = stat_bar;
    dchain = false; dchain_after = true;
    exec_list((uint64_t)(uintptr_t)bar_end, 0);
    bool ok_dchain_after_only = (stat_bar - bar1 == 1) && !dchain && !dchain_after;

    // vk_submit_extra flushes owed dchain_after before vkEndCommandBuffer.
    _Alignas(CmdRec) CmdRec tail_cmds[3] = {
        {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&prog_img}},
        {.op = CMD_DISPATCH, .size = sizeof(CmdRec), .x = {1, 1, 1}},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    int bar2 = stat_bar;
    exec_list((uint64_t)(uintptr_t)tail_cmds, 0);
    bool armed_before_sub = dchain && dchain_after && (stat_bar - bar2 == 1);
    vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE);
    bool ok_submit_flush = armed_before_sub && (stat_bar - bar2 == 2) && !dchain && !dchain_after;

    // LARECOMP_VK_DISPATCH_CHAIN=0 negative control: barriers before every dispatch and immediately after storing dispatch.
    setenv("LARECOMP_VK_DISPATCH_CHAIN", "0", 1); dchain_env = -1;
    int bar_off0 = stat_bar, disp_off0 = stat_dispatch; uint64_t dc_off0 = stat_dchained;
    dcmds[0].x[0] = (uint64_t)(uintptr_t)&prog_img;
    exec_list((uint64_t)(uintptr_t)dcmds, 0);
    bool ok_chain_off = (stat_dispatch - disp_off0 == 2) && (stat_dchained == dc_off0) &&
                        (stat_bar - bar_off0 == 3) && !dchain && !dchain_after;
    unsetenv("LARECOMP_VK_DISPATCH_CHAIN"); dchain_env = -1;

    // Plain read-only dispatches chained together + CMD_BARRIER -> 1 pre-dispatch barrier total, 0 barriers at CMD_BARRIER.
    _Alignas(CmdRec) CmdRec plain_cmds[6] = {
        {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&prog_plain}},
        {.op = CMD_DISPATCH, .size = sizeof(CmdRec), .x = {1, 1, 1}},
        {.op = CMD_DISPATCH, .size = sizeof(CmdRec), .x = {1, 1, 1}},
        {.op = CMD_BARRIER, .size = sizeof(CmdRec)},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    int bar_pl0 = stat_bar, disp_pl0 = stat_dispatch; uint64_t dc_pl0 = stat_dchained;
    exec_list((uint64_t)(uintptr_t)plain_cmds, 0);
    bool ok_plain_zero_bar = (stat_dispatch - disp_pl0 == 2) && (stat_dchained - dc_pl0 == 1) &&
                             (stat_bar - bar_pl0 == 1) && !dchain && !dchain_after;

    // !gcopy_mode fallback (m==0 -> gfast_handled==false) MUST arm dchain_after, and chained gfast_n>0 MUST flush
    // dchain_after BEFORE copy_buffer(gmem_buf -> gfast_buf), then copy back + barrier.
    gcopy_mode = false;
    g_vk.host_import = true;
    uint8_t *gf_guest = alloc_guest(4096);
    gmem_buf = (VkBuffer)(uintptr_t)0xCAFE0002ull;
    uint64_t need_gmem = (uint64_t)((uintptr_t)guest_mem - HEAP_BASE) + (8u << 20);
    gmem_size = need_gmem > kernel_heap_size() ? need_gmem : kernel_heap_size();
    memset(st.sbuf, 0, sizeof st.sbuf);
    _Alignas(CmdRec) CmdRec gstore_one[3] = {
        {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&prog_gstore}},
        {.op = CMD_DISPATCH, .size = sizeof(CmdRec), .x = {1, 1, 1}},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    int bar_gf0 = stat_bar; stat_cbuf = 0; uint64_t dc_gf0 = stat_dchained;
    exec_list((uint64_t)(uintptr_t)gstore_one, 0);
    bool ok_gstore_fallback = dchain && dchain_after && (stat_bar - bar_gf0 == 1);
    st.sbuf[5][0].addr = (uint64_t)(uintptr_t)gf_guest;
    st.sbuf[5][0].size = 4096;
    exec_list((uint64_t)(uintptr_t)gstore_one, 0);
    bool ok_gfast_pre_flush = (stat_dchained - dc_gf0 == 1) && stat_cbuf == 2 &&
                              cbuf_bars[0] == bar_gf0 + 2 && cbuf_bars[1] == bar_gf0 + 4 &&
                              stat_bar == bar_gf0 + 5 && !dchain_after;
    memset(st.sbuf, 0, sizeof st.sbuf);

    // CMD_DISPATCH_INDIRECT: breaks dchain, barriers before indirect GPU dispatch, and falls back to CPU read when gcopy_mode=1.
    dchain = true; dchain_after = true; dchain_cb = vk_cmd();
    uint32_t *ind_counts = (uint32_t *)alloc_guest(64);
    ind_counts[0] = 3; ind_counts[1] = 2; ind_counts[2] = 1;
    uint64_t ind_addr = (uint64_t)(uintptr_t)ind_counts;
    _Alignas(CmdRec) CmdRec di_cmds[3] = {
        {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&prog_img}},
        {.op = CMD_DISPATCH_INDIRECT, .size = sizeof(CmdRec), .x = {ind_addr}},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    int di0 = stat_dispatch_indirect, bar_di0 = stat_bar, disp_di0 = stat_dispatch;
    exec_list((uint64_t)(uintptr_t)di_cmds, 0);
    bool ok_di_gpu = stat_dispatch_indirect == di0 + 1 && !dchain &&
                     stat_bar >= bar_di0 + 1 && last_di_buf == gmem_buf &&
                     last_di_off == (VkDeviceSize)(ind_addr - HEAP_BASE);
    gcopy_mode = true;
    int di_cpu0 = stat_dispatch_indirect;
    exec_list((uint64_t)(uintptr_t)di_cmds, 0);
    bool ok_di_cpu_fb = stat_dispatch_indirect == di_cpu0 && stat_dispatch > disp_di0 + 1;
    gcopy_mode = false;

    e_plain->object = NULL; e_img->object = NULL; e_gstore->object = NULL;
    free(cp_plain); free(cp_img); free(cp_gstore);
    st.program = NULL;

    // vk_exec_reset() clears dchain*, gwin_mode, and gfast_win across reboots.
    dchain = true; dchain_after = true; dchain_cb = vk_cmd(); dchain_env = 1;
    gwin_mode = true; gfast_win = (VkDescriptorBufferInfo){gmem_buf, 0, 4096};
    gmem_buf = VK_NULL_HANDLE; gmem_size = 0; g_vk.host_import = false;
    vk_exec_reset();
    bool ok_reset = !dchain && !dchain_after && dchain_cb == VK_NULL_HANDLE && dchain_env == -1 &&
                    !gwin_mode && gfast_win.buffer == VK_NULL_HANDLE;

    check("dchain integration: dispatch chaining, gcopy_mode, chain=0, plain 0-bar, gfast pre-flush, indirect dispatch, and reset",
          ok_dchain_seq && ok_gcopy_chain && ok_dchain_after_only && ok_submit_flush &&
          ok_chain_off && ok_plain_zero_bar && ok_gstore_fallback && ok_gfast_pre_flush &&
          ok_di_gpu && ok_di_cpu_fb && ok_reset);
    }
    {
        // 9. Integration: cbwin_bind, g_cbwin_cache, cbpatch dedupe, #453 snapshot=0 paths, isolated seqlock, and flushes.
    g_vk.props.vendorID = 0x13B5;
    g_vk.props.limits.maxUniformBufferRange = 65536;
    g_vk.props.limits.minUniformBufferOffsetAlignment = 256;
    gcopy_mode = true; gmem_placed = false;
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);
    atomic_store_explicit(&cbwin_snap_env, -1, memory_order_relaxed);
    unsetenv("LARECOMP_CB_WINDOW");
    unsetenv("LARECOMP_CBWIN_SNAPSHOT");
    cbwin_base_reset(&g_cbwin_cache);
    cbpatch_dedupe_reset(&g_cbpatch_dedupe);

    uint8_t *ubo = alloc_guest(4096), *src_cpy = alloc_guest(256);
    uint64_t ubo_addr = (uint64_t)(uintptr_t)ubo;
    memset(ubo, 0x11, 4096);
    memset(src_cpy, 0x44, 256);
    vk_ubo_inline_mark(ubo_addr + 0x40, 16);

    VkDescriptorBufferInfo cbi1 = {0}, cbi2 = {0}, cbi3 = {0};
    assert(!cbwin_bind(0, 2, ubo_addr + 4, 256, &cbi1));  // unaligned address rejected
    memset(&cbw_patch, 0, sizeof cbw_patch);
    stat_cbwin = 0; uint64_t cbc0 = stat_cb_copied;
    bool ok_cb1 = cbwin_bind(0, 2, ubo_addr, 4096, &cbi1) && cbw_patch[0].m[0] == 3u && cbw_patch[0].m[1] == 4u &&
                  cbw_patch[0].m[2] == 1u && stat_cbwin == 1 && stat_cb_copied == cbc0 + 4096;
    // Simulate draw_() up_fix retry: zero m[0..3] with non-zero stale rows[], check 16B active prefix dedupe.
    cbw_patch[0].rows[10][0] = 0xDEADBEEFu;
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    uint32_t act_0 = cbpatch_active_bytes(&cbw_patch[0]);
    VkSpan sp_zero = {0};
    assert(act_0 == 16u && !cbpatch_lookup(&g_cbpatch_dedupe, 0, vk_pending_seq(), &cbw_patch[0], &act_0, &sp_zero));
    VkSpan sp_commit = vk_transient_copy(&cbw_patch[0], sizeof cbw_patch[0], 256);
    cbpatch_commit(&g_cbpatch_dedupe, 0, vk_pending_seq(), &cbw_patch[0], act_0, sp_commit);
    cbw_patch[0].rows[10][0] = 0xCAFEBABEu;
    assert(cbpatch_lookup(&g_cbpatch_dedupe, 0, vk_pending_seq(), &cbw_patch[0], &act_0, &sp_zero) && sp_zero.off == sp_commit.off);

    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_cb_hit = cbwin_bind(0, 2, ubo_addr, 4096, &cbi2) && cbi2.buffer == cbi1.buffer &&
                     cbi2.offset == cbi1.offset && stat_cb_copied == cbc0 + 4096;

    // CMD_UPDATE_UNIFORM_BUFFER inside [ubo_addr+0x40, ubo_addr+0x50) keeps base snapshot; outside invalidates it.
    _Alignas(CmdRec) uint8_t ubo_cmds[256];
    memset(ubo_cmds, 0, sizeof ubo_cmds);
    CmdRec *u_in = (CmdRec *)ubo_cmds;
    u_in->op = CMD_UPDATE_UNIFORM_BUFFER;
    u_in->size = (uint32_t)((sizeof(CmdRec) + 16u + 7u) & ~7u);
    u_in->x[0] = ubo_addr; u_in->x[2] = 0x40; u_in->x[3] = 16;
    memset(u_in->extra, 0x22, 16);
    CmdRec *u_end = (CmdRec *)(ubo_cmds + u_in->size);
    u_end->op = CMD_END; u_end->size = sizeof(CmdRec);
    exec_list((uint64_t)(uintptr_t)ubo_cmds, 0);

    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_cb_in = cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) && cbi3.buffer == cbi1.buffer &&
                    cbi3.offset == cbi1.offset && stat_cb_copied == cbc0 + 4096 && cbw_patch[0].rows[0][0] == 0x22222222u;

    memset(ubo_cmds, 0, sizeof ubo_cmds);
    CmdRec *u_out = (CmdRec *)ubo_cmds;
    u_out->op = CMD_UPDATE_UNIFORM_BUFFER;
    u_out->size = (uint32_t)((sizeof(CmdRec) + 16u + 7u) & ~7u);
    u_out->x[0] = ubo_addr; u_out->x[2] = 0x100; u_out->x[3] = 16;
    memset(u_out->extra, 0x33, 16);
    u_end = (CmdRec *)(ubo_cmds + u_out->size);
    u_end->op = CMD_END; u_end->size = sizeof(CmdRec);
    exec_list((uint64_t)(uintptr_t)ubo_cmds, 0);

    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_cb_out = cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) && stat_cb_copied == cbc0 + 8192;

    // CMD_COPY_BUFFER_TO_BUFFER flushes g_cbwin_cache via guest_copy_flush(); seqlock write window bypasses & drops it.
    memset(ubo_cmds, 0, sizeof ubo_cmds);
    CmdRec *b2b = (CmdRec *)ubo_cmds;
    b2b->op = CMD_COPY_BUFFER_TO_BUFFER;
    b2b->size = sizeof(CmdRec);
    b2b->x[0] = (uint64_t)(uintptr_t)src_cpy; b2b->x[1] = ubo_addr + 0x40; b2b->x[2] = 64;
    u_end = (CmdRec *)(ubo_cmds + b2b->size);
    u_end->op = CMD_END; u_end->size = sizeof(CmdRec);
    exec_list((uint64_t)(uintptr_t)ubo_cmds, 0);

    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_b2b = memcmp(ubo + 0x40, src_cpy, 64) == 0 && cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) &&
                  stat_cb_copied == cbc0 + 12288;
    // Active cbwin_write_begin/end seqlock window: reader sees !can_cache (no stale cache insert), then end bumps cbwin_retire_gen.
    cbwin_write_begin();
    bool seqlock_can_cache = true;
    (void)cbwin_read_begin(&seqlock_can_cache);
    memset(ubo + 0x100, 0x55, 64);
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    VkDescriptorBufferInfo cbi_mid = {0}, cbi_post = {0};
    bool ok_mid_write = !seqlock_can_cache && cbwin_bind(0, 2, ubo_addr, 4096, &cbi_mid) &&
                        stat_cb_copied == cbc0 + 16384;
    cbwin_write_end();
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_post_copy = ok_mid_write && cbwin_bind(0, 2, ubo_addr, 4096, &cbi_post) &&
                        stat_cb_copied == cbc0 + 20480;
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_async_drop = ok_post_copy && cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) &&
                         cbi3.offset == cbi_post.offset && stat_cb_copied == cbc0 + 20480;

    // Upstream #453 compatibility: LARECOMP_CBWIN_SNAPSHOT=0 and AB("cbsnap")==1 fallback/placed behavior.
    setenv("LARECOMP_CBWIN_SNAPSHOT", "0", 1);
    atomic_store_explicit(&cbwin_snap_env, -1, memory_order_relaxed);
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_nosnap_gcopy = !cbwin_bind(0, 2, ubo_addr, 4096, &cbi3);
    VkBuffer saved_gbuf = gmem_buf;
    uint64_t saved_gsize = gmem_size;
    setenv("LARECOMP_CB_WINDOW", "1", 1);
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);
    gmem_placed = true;
    gmem_buf = (VkBuffer)(uintptr_t)0xCAFE0001ull;
    gmem_size = (uint64_t)(ubo_addr - HEAP_BASE) + 8192ull;
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_nosnap_placed = cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) &&
                            cbi3.buffer == gmem_buf && cbi3.offset == ubo_addr - HEAP_BASE && cbi3.range == 4096;
    unsetenv("LARECOMP_CBWIN_SNAPSHOT");
    atomic_store_explicit(&cbwin_snap_env, -1, memory_order_relaxed);

    // AB("cbsnap") == 1 disables snapshots just like LARECOMP_CBWIN_SNAPSHOT=0.
    setenv("LARECOMP_AB", "1:cbsnap", 1); ab_n = -1;
    uint64_t saved_frame = s_frame_counter;
    s_frame_counter = 1;
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_ab_placed = cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) && cbi3.buffer == gmem_buf;
    gmem_placed = false; gmem_buf = saved_gbuf; gmem_size = saved_gsize;
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_ab_gcopy = !cbwin_bind(0, 2, ubo_addr, 4096, &cbi3);
    unsetenv("LARECOMP_AB"); ab_n = -1; s_frame_counter = saved_frame;

    // Non-Mali negative control (vendorID 0x5143) with LARECOMP_CB_WINDOW unset stays off.
    unsetenv("LARECOMP_CB_WINDOW");
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);
    g_vk.props.vendorID = 0x5143;
    bool ok_non_mali_off = !cbwin_wanted() && !cbwin_bind(0, 2, ubo_addr, 4096, &cbi3);

    // Turnip placed-heap short-circuit negative control (gmem_placed=true, gcopy_mode=false, unset LARECOMP_CB_WINDOW):
    // cbwin_wanted() must return false on !gmem_placed with 0 invocations of vk_driver_is_mali().
    g_vk.props.vendorID = 0x13B5;
    gmem_placed = true;
    atomic_store_explicit(&gcopy_mode, false, memory_order_relaxed);
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);
    uint32_t mali_calls0 = mock_mali_calls;
    bool ok_placed_shortcircuit = !cbwin_wanted() && (mock_mali_calls == mali_calls0);
    gmem_placed = false;
    atomic_store_explicit(&gcopy_mode, true, memory_order_relaxed);
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);

    // Real gcopy_retire() + wb_apply() integration: when cbwin_retire_armed is true, retiring writebacks copy into guest UBO,
    // bump cbwin_retire_gen (not gcopy_gen), and drop g_cbwin_cache so the next cbwin_bind() re-copies.
    uint8_t retire_src[64], mock_wb_buf[128];
    uint8_t *saved_wb_ptr = wb_ptr;
    memset(retire_src, 0x77, sizeof retire_src);
    memset(mock_wb_buf, 0x88, sizeof mock_wb_buf);
    memset(ubo + 0x180, 0x11, sizeof retire_src);
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    uint64_t ggen_before_retire = gcopy_gen;
    bool ok_retire_prime = cbwin_bind(0, 2, ubo_addr, 4096, &cbi3);
    uint64_t cb_pre_retire = stat_cb_copied;
    pthread_mutex_lock(&gc_lock);
    gc_nback = 0;
    append_writeback((GcBack){.src = retire_src, .addr = ubo_addr + 0x180, .len = sizeof retire_src, .seq = vk_pending_seq(), .shadow = NULL});
    pthread_mutex_unlock(&gc_lock);
    gcopy_retire(vk_pending_seq());
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_gc_drop = ok_retire_prime && gcopy_gen == ggen_before_retire &&
                      memcmp(ubo + 0x180, retire_src, sizeof retire_src) == 0 &&
                      cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) && stat_cb_copied == cb_pre_retire + 4096;
    wb_ptr = mock_wb_buf;
    pthread_mutex_lock(&wb_lock);
    wb_ent[0] = (WbEntry){.seq = vk_pending_seq(), .addr = ubo_addr + 0x1C0, .wb = 16, .hb = 1, .bpb = 4, .pitch = 64, .off = 0, .size = 64, .order = ++wb_order, .busy = true};
    pthread_mutex_unlock(&wb_lock);
    wb_apply(vk_pending_seq());
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_retire_drop = ok_gc_drop && gcopy_gen == ggen_before_retire &&
                          memcmp(ubo + 0x1C0, mock_wb_buf, 64) == 0 &&
                          cbwin_bind(0, 2, ubo_addr, 4096, &cbi3) && stat_cb_copied == cb_pre_retire + 8192;
    wb_ptr = saved_wb_ptr;

    // 2-thread pthread seqlock stress test: reader never observes torn bytes when cbwin_read_end_ok() returns true.
    SeqStressCtx sctx;
    memset(sctx.buf, 0xA1, sizeof sctx.buf);
    atomic_init(&sctx.stop, false);
    pthread_t sth;
    bool ok_th = pthread_create(&sth, NULL, seqlock_writer_fn, &sctx) == 0;
    uint32_t valid_reads = 0;
    bool ok_no_tear = ok_th;
    while (ok_th && (!atomic_load_explicit(&sctx.stop, memory_order_acquire) || valid_reads < 10)) {
        bool sc = false;
        uint64_t sg0 = cbwin_read_begin(&sc);
        uint8_t snap[64];
        memcpy(snap, sctx.buf, sizeof snap);
        if (cbwin_read_end_ok(sg0, sc)) {
            valid_reads++;
            uint8_t first = snap[0];
            if (first != 0xA1 && first != 0xB2) ok_no_tear = false;
            for (size_t b = 1; b < sizeof snap; b++)
                if (snap[b] != first) ok_no_tear = false;
        }
    }
    if (ok_th) pthread_join(sth, NULL);
    bool ok_seqlock_mt = ok_no_tear && valid_reads >= 10;

    // LARECOMP_CB_WINDOW=0 disables Mali default.
    setenv("LARECOMP_CB_WINDOW", "0", 1);
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    bool ok_cbwin_off = !cbwin_wanted() && !cbwin_bind(0, 2, ubo_addr, 4096, &cbi3);
    unsetenv("LARECOMP_CB_WINDOW");

    // vk_exec_reset() clears cbwin_env, cbwin_snap_env, cbwin_retire_armed, gmem_placed, and g_cbpatch_dedupe across reboots.
    atomic_store_explicit(&cbwin_env, 1, memory_order_relaxed);
    atomic_store_explicit(&cbwin_snap_env, 0, memory_order_relaxed);
    atomic_store_explicit(&cbwin_retire_armed, true, memory_order_relaxed);
    gmem_placed = true;
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
    uint32_t act_pre = cbpatch_active_bytes(&cbw_patch[0]);
    cbpatch_commit(&g_cbpatch_dedupe, 0, vk_pending_seq(), &cbw_patch[0], act_pre, sp_commit);
    vk_exec_reset();
    uint32_t act_post = 0; VkSpan sp_post = {0};
    bool ok_reset = atomic_load_explicit(&cbwin_env, memory_order_relaxed) == -2 &&
                    atomic_load_explicit(&cbwin_snap_env, memory_order_relaxed) == -1 &&
                    !atomic_load_explicit(&cbwin_retire_armed, memory_order_relaxed) &&
                    !gmem_placed &&
                    !cbpatch_lookup(&g_cbpatch_dedupe, 0, vk_pending_seq(), &cbw_patch[0], &act_post, &sp_post);

    // Non-cbwin copy-mode negative control: after reset (cbwin disarmed) on Qualcomm/unmatched vendor, gcopy_retire/wb_apply
    // leave gcopy_gen & cbwin_retire_gen unchanged and guest_copy() keeps 100% cache hits (0 extra bytes copied).
    g_vk.props.vendorID = 0x5143;
    gcopy_mode = true; gmem_placed = false;
    uint8_t *noncb_buf = alloc_guest(256);
    uint64_t noncb_addr = (uint64_t)(uintptr_t)noncb_buf;
    memset(noncb_buf, 0x3C, 256);
    uint64_t rgen0 = atomic_load_explicit(&cbwin_retire_gen, memory_order_relaxed);
    uint64_t ggen0 = gcopy_gen;
    VkSpan gc1 = guest_copy(noncb_addr, 256);
    uint64_t cb_noncb = stat_cb_copied;
    pthread_mutex_lock(&gc_lock);
    gc_nback = 0;
    append_writeback((GcBack){.src = retire_src, .addr = ubo_addr + 0x180, .len = sizeof retire_src, .seq = vk_pending_seq(), .shadow = NULL});
    pthread_mutex_unlock(&gc_lock);
    gcopy_retire(vk_pending_seq());
    wb_ptr = mock_wb_buf;
    pthread_mutex_lock(&wb_lock);
    wb_ent[0] = (WbEntry){.seq = vk_pending_seq(), .addr = ubo_addr + 0x1C0, .wb = 16, .hb = 1, .bpb = 4, .pitch = 64, .off = 0, .size = 64, .order = ++wb_order, .busy = true};
    pthread_mutex_unlock(&wb_lock);
    wb_apply(vk_pending_seq());
    wb_ptr = saved_wb_ptr;
    VkSpan gc2 = guest_copy(noncb_addr, 256);
    bool ok_non_cbwin_zero_churn = gc1.off == gc2.off && stat_cb_copied == cb_noncb && gcopy_gen == ggen0 &&
                                   atomic_load_explicit(&cbwin_retire_gen, memory_order_relaxed) == rgen0;

    g_vk.props.vendorID = 0;
    bool ok_cb_all = ok_cb1 && ok_cb_hit && ok_cb_in && ok_cb_out && ok_b2b && ok_async_drop &&
                     ok_nosnap_gcopy && ok_nosnap_placed && ok_ab_placed && ok_ab_gcopy &&
                     ok_non_mali_off && ok_placed_shortcircuit && ok_retire_drop && ok_seqlock_mt &&
                     ok_cbwin_off && ok_reset && ok_non_cbwin_zero_churn;
    if (!ok_cb_all)
        printf("  cbwin fail breakdown: cb1=%d hit=%d in=%d out=%d b2b=%d seqlock=%d(mid=%d) nosnap=(%d,%d) ab=(%d,%d) nonmali=%d short=%d retire=%d mt=%d off=%d rst=%d nochurn=%d\n",
               ok_cb1, ok_cb_hit, ok_cb_in, ok_cb_out, ok_b2b, ok_async_drop, ok_mid_write,
               ok_nosnap_gcopy, ok_nosnap_placed, ok_ab_placed, ok_ab_gcopy, ok_non_mali_off,
               ok_placed_shortcircuit, ok_retire_drop, ok_seqlock_mt, ok_cbwin_off, ok_reset, ok_non_cbwin_zero_churn);
    check("cbwin integration: base reuse, in/out updates, b2b/seqlock, retire, mt stress, #453, short-circuit, non-Mali off, zero non-cbwin churn, and reset", ok_cb_all);
    }

#ifdef __ANDROID__
    {
        bool saved_pcc = g_vk.pipe_cache_ctrl, saved_bench = g_benchmark, saved_steal = g_inline_steal,
             saved_exec_stats = g_vk.exec_stats;
        VkPipelineCache saved_pcache = g_vk.pcache;
        unsetenv("LARECOMP_INLINE_WARM_US");
        warm_budget_env_checked = false;
        warm_budget_env_override = false;
        g_vk.pipe_cache_ctrl = true;
        g_vk.exec_stats = false;
        g_vk.pcache = (VkPipelineCache)(uintptr_t)0xCAFE;
        g_benchmark = true;
        g_inline_steal = false;
        atomic_store_explicit(&s_mock_now_step, 50000ull, memory_order_relaxed);

        static uint8_t mock_shader_code[0x240];
        Prog mock_prog = {.vs = (VkShaderModule)(uintptr_t)0x11, .fs = (VkShaderModule)(uintptr_t)0x22,
                          .layout = (VkPipelineLayout)(uintptr_t)0x33,
                          .code = {(uint64_t)(uintptr_t)mock_shader_code, (uint64_t)(uintptr_t)mock_shader_code}};
        PipeKey base_key = {.prog = &mock_prog, .ncolor = 1, .color = {VK_FORMAT_R8G8B8A8_UNORM},
                            .samples = VK_SAMPLE_COUNT_1_BIT, .poly_fill = 1};

        // Case 1: direct cache_only probe miss with stray handle destroys handle and preserves state/counters/OOM fields.
        Pipe p_miss = {.k = base_key};
        atomic_init(&p_miss.state, 0);
        int comp0 = atomic_load(&stat_compiles), live0 = atomic_load(&live_gpipes);
        uint64_t bp_builds0 = atomic_load(&g_bench_perf[BP_BUILDS]);
        atomic_store_explicit(&s_gp_calls, 0, memory_order_relaxed);
        atomic_store_explicit(&s_dp_calls, 0, memory_order_relaxed);
        atomic_store_explicit(&s_gp_fail_cache_only, true, memory_order_relaxed);
        atomic_store_explicit(&s_gp_stray_on_fail, true, memory_order_relaxed);
        bool ok_miss_ret = !build_pipeline_ex(&p_miss, true);
        bool ok_miss_flags = (atomic_load(&s_gp_last_flags) & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
        bool ok_miss_clean = atomic_load(&s_gp_calls) == 1 && atomic_load(&s_dp_calls) == 1 &&
                             atomic_load(&p_miss.state) == 0 && p_miss.pipe == VK_NULL_HANDLE &&
                             atomic_load(&stat_compiles) == comp0 && atomic_load(&live_gpipes) == live0 &&
                             atomic_load(&g_bench_perf[BP_BUILDS]) == bp_builds0 &&
                             p_miss.retry_s == 0 && !atomic_load(&pipe_oom);

        // Case 2: schedule_pipeline_build cache hit runs synchronously and charges BP_BUILDS, BP_BUILD_NS, and account_build_wait().
        Pipe p_hit = {.k = base_key};
        atomic_init(&p_hit.state, 0);
        s_frame_counter = 200;
        uint64_t whits0 = atomic_load(&stat_warm_pipe_hits), wmiss0 = atomic_load(&stat_warm_pipe_misses);
        uint64_t bns0 = atomic_load(&g_bench_perf[BP_BUILD_NS]), wait0 = atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]);
        uint64_t sbw0 = stat_build_wait_ns, bbw0 = atomic_load(&boot_build_wait_ns), swaits0 = atomic_load(&stat_build_waits);
        atomic_store(&stat_build_wait_max_ns, 0);
        atomic_store_explicit(&s_gp_fail_cache_only, false, memory_order_relaxed);
        atomic_store_explicit(&s_gp_stray_on_fail, false, memory_order_relaxed);
        schedule_pipeline_build(&p_hit, false);
        uint64_t hit_dt_ns = stat_build_wait_ns - sbw0;
        bool ok_hit = atomic_load(&p_hit.state) == 1 && p_hit.pipe == (VkPipeline)(uintptr_t)0x600D &&
                      atomic_load(&stat_warm_pipe_hits) == whits0 + 1 &&
                      atomic_load(&stat_warm_pipe_misses) == wmiss0 &&
                      atomic_load(&stat_compiles) == comp0 + 1 &&
                      atomic_load(&live_gpipes) == live0 + 1 &&
                      atomic_load(&g_bench_perf[BP_BUILDS]) == bp_builds0 + 1 &&
                      atomic_load(&g_bench_perf[BP_BUILD_NS]) > bns0 &&
                      hit_dt_ns > 0 &&
                      (atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]) - wait0) == hit_dt_ns &&
                      (atomic_load(&boot_build_wait_ns) - bbw0) == hit_dt_ns &&
                      atomic_load(&stat_build_waits) == swaits0 + 1 &&
                      atomic_load(&stat_build_wait_max_ns) >= hit_dt_ns;

        // Case 3: schedule_pipeline_build cache-only miss records miss + account_build_wait() and falls back to worker cleanly.
        Pipe p_fb = {.k = base_key};
        atomic_init(&p_fb.state, 0);
        s_frame_counter = 201;
        uint64_t wait1 = atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]);
        uint64_t bp1 = atomic_load(&g_bench_perf[BP_BUILDS]);
        uint64_t sbw1 = stat_build_wait_ns, bbw1 = atomic_load(&boot_build_wait_ns), swaits1 = atomic_load(&stat_build_waits);
        atomic_store_explicit(&s_gp_fail_cache_only, true, memory_order_relaxed);
        schedule_pipeline_build(&p_fb, false);
        for (int w = 0; w < 1000 && atomic_load(&p_fb.state) == 0; w++) usleep(100);
        uint64_t fb_dt_ns = stat_build_wait_ns - sbw1;
        bool ok_fallback = atomic_load(&p_fb.state) == 1 && p_fb.pipe == (VkPipeline)(uintptr_t)0x600D &&
                           atomic_load(&stat_warm_pipe_misses) == wmiss0 + 1 &&
                           fb_dt_ns > 0 &&
                           (atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]) - wait1) == fb_dt_ns &&
                           (atomic_load(&boot_build_wait_ns) - bbw1) == fb_dt_ns &&
                           atomic_load(&stat_build_waits) == swaits1 + 1 &&
                           atomic_load(&g_bench_perf[BP_BUILDS]) == bp1 + 1;

        // Case 4: jobs_abort aborts inline schedule cleanly with state=2 and zero vkCreateGraphicsPipelines calls.
        Pipe p_ab = {.k = base_key};
        atomic_init(&p_ab.state, 0);
        s_frame_counter = 202;
        int gp_ab0 = atomic_load(&s_gp_calls);
        atomic_store_explicit(&jobs_abort, true, memory_order_release);
        schedule_pipeline_build(&p_ab, false);
        atomic_store_explicit(&jobs_abort, false, memory_order_release);
        bool ok_abort = atomic_load(&p_ab.state) == 2 && atomic_load(&s_gp_calls) == gp_ab0;

        // Case 5: !g_vk.dyn_render + null vk_rp_compat() leaves cache_only probe clean and sets OOM/retry on normal build.
        bool saved_dyn_render = g_vk.dyn_render;
        g_vk.dyn_render = false;
        atomic_store(&pipe_oom, 0);
        Pipe p_crp = {.k = base_key};
        atomic_init(&p_crp.state, 0);
        bool ok_crp_probe = !build_pipeline_ex(&p_crp, true) &&
                            atomic_load(&p_crp.state) == 0 && p_crp.retry_s == 0 && !atomic_load(&pipe_oom);
        bool ok_crp_fail = !build_pipeline_ex(&p_crp, false) &&
                           atomic_load(&p_crp.state) == 2 && p_crp.retry_s > 0 && atomic_load(&pipe_oom) == 1;
        atomic_store(&pipe_oom, 0);
        g_vk.dyn_render = saved_dyn_render;

        // Case 5b: vertex bindings without gaps (vb_compact, Maleoon): the streams 1, 4 and the zero one become 0, 1, 2 in
        // the attributes, the bindings and the divisors, as the draws bind them (vb_slot); as they are without it.
        {
            bool saved_dvi = g_vk.dyn_vi, saved_div = g_vk.divisor, saved_vbc = g_vk.vb_compact;
            g_vk.dyn_vi = false, g_vk.divisor = true, s_gp_keep_vi = true;
            PipeKey vk = base_key;
            vk.attr_mask = 0xF, vk.used_streams = 1u << 1 | 1u << 4 | 1u << ZERO_BINDING;
            vk.attr_bind[0] = 1, vk.attr_bind[1] = 4, vk.attr_bind[2] = ZERO_BINDING, vk.attr_bind[3] = 1;
            vk.stride[1] = 24, vk.stride[4] = 64, vk.divisor[4] = 3;
            static const uint32_t stride[3] = {24, 64, 0};
            bool ok_vb = true;
            for (int compact = 0; compact < 2; compact++) {
                g_vk.vb_compact = compact;
                const uint32_t want[3] = {compact ? 0 : 1, compact ? 1 : 4, compact ? 2 : ZERO_BINDING};
                Pipe p_vb = {.k = vk};
                atomic_init(&p_vb.state, 0);
                ok_vb &= build_pipeline_ex(&p_vb, false) && s_gp_vi.na == 4 && s_gp_vi.nb == 3 && s_gp_vi.nd == 1;
                ok_vb &= s_gp_vi.va[0].binding == want[0] && s_gp_vi.va[1].binding == want[1] &&
                         s_gp_vi.va[2].binding == want[2] && s_gp_vi.va[3].binding == want[0];
                for (int i = 0; i < 3; i++) ok_vb &= s_gp_vi.vb[i].binding == want[i] && s_gp_vi.vb[i].stride == stride[i];
                ok_vb &= s_gp_vi.vb[1].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE && s_gp_vi.vd[0].binding == want[1] && s_gp_vi.vd[0].divisor == 3;
                ok_vb &= vb_slot(vk.used_streams, 1) == want[0] && vb_slot(vk.used_streams, 4) == want[1] &&
                         vb_slot(vk.used_streams, ZERO_BINDING) == want[2];
            }
            g_vk.dyn_vi = saved_dvi, g_vk.divisor = saved_div, g_vk.vb_compact = saved_vbc, s_gp_keep_vi = false;
            printf("%s vertex bindings: without gaps for a driver that wants none, else as the game numbers them\n", ok_vb ? "ok  " : "FAIL");
            if (!ok_vb) failures++;

            // Out of host memory again and again (a pipeline the driver can't build): the unused ones are freed once, and it
            // is tried later and later. Out of device memory: freed each time, 5 s, as before. A success starts over.
            bool ok_oom = true;
            uint32_t saved_s = g_exec_s;
            g_exec_s = 100;
            Pipe p_o = {.k = base_key};
            atomic_init(&p_o.state, 0);
            static const uint32_t waits[10] = {5, 10, 20, 40, 80, 160, 320, 640, 640, 640};
            s_gp_result = VK_ERROR_OUT_OF_HOST_MEMORY;
            for (int i = 0; i < 10; i++) {
                atomic_store(&pipe_oom, 0);
                ok_oom &= !build_pipeline_ex(&p_o, false) && atomic_load(&p_o.state) == 2 && p_o.retry_s == 100 + waits[i] &&
                          atomic_load(&pipe_oom) == (i == 0);
            }
            s_gp_result = VK_SUCCESS;
            ok_oom &= build_pipeline_ex(&p_o, false) && atomic_load(&p_o.state) == 1 && p_o.oom_tries == 0;
            s_gp_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            for (int i = 0; i < 4; i++) {
                atomic_store(&pipe_oom, 0);
                ok_oom &= !build_pipeline_ex(&p_o, false) && p_o.retry_s == 105 && atomic_load(&pipe_oom) == 1;
            }
            s_gp_result = VK_ERROR_UNKNOWN;  // (not for lack of memory: for good)
            p_o.retry_s = 0;
            atomic_store(&pipe_oom, 0);
            ok_oom &= !build_pipeline_ex(&p_o, false) && atomic_load(&p_o.state) == 2 && p_o.retry_s == 0 && !atomic_load(&pipe_oom);
            s_gp_result = VK_SUCCESS;
            g_exec_s = saved_s;
            printf("%s out of memory: host again frees nothing and waits longer, device as before\n", ok_oom ? "ok  " : "FAIL");
            if (!ok_oom) failures++;
        }

        // Case 6: warm_inline_budget_refresh() tracks framepace_target() and falls back to 30 fps when !framepace_on().
        unsetenv("LARECOMP_INLINE_WARM_US");
        warm_budget_env_checked = false;
        warm_budget_env_override = false;
        s_mock_fp_on = true;
        s_mock_fp_target = 30; warm_inline_budget_refresh(300);
        bool ok_fp30 = warm_budget.limit_ns == 4000000ull;
        s_mock_fp_target = 45; warm_inline_budget_refresh(301);
        bool ok_fp45 = warm_budget.limit_ns == 3000000ull;
        s_mock_fp_target = 60; warm_inline_budget_refresh(302);
        bool ok_fp60 = warm_budget.limit_ns == 2000000ull;
        s_mock_fp_target = 0; warm_inline_budget_refresh(303);
        bool ok_fp0 = warm_budget.limit_ns == 2000000ull;
        s_mock_fp_on = false; s_mock_fp_target = 60; warm_inline_budget_refresh(304);
        bool ok_fpoff = warm_budget.limit_ns == 4000000ull;
        s_mock_fp_on = true; s_mock_fp_target = 30;

        // Case 7: flag-off (pipe_cache_ctrl=false) and exec_stats=true skip inline cache-only probe completely.
        Pipe p_off = {.k = base_key}, p_stats = {.k = base_key};
        atomic_init(&p_off.state, 0);
        atomic_init(&p_stats.state, 0);
        uint64_t wh_off0 = atomic_load(&stat_warm_pipe_hits), wm_off0 = atomic_load(&stat_warm_pipe_misses);
        g_vk.pipe_cache_ctrl = false;
        atomic_store_explicit(&s_gp_last_flags, 0, memory_order_relaxed);
        schedule_pipeline_build(&p_off, false);
        for (int w = 0; w < 1000 && atomic_load(&p_off.state) == 0; w++) usleep(100);
        bool ok_pcc_off = atomic_load(&p_off.state) == 1 &&
                          (atomic_load(&s_gp_last_flags) & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) == 0 &&
                          atomic_load(&stat_warm_pipe_hits) == wh_off0 &&
                          atomic_load(&stat_warm_pipe_misses) == wm_off0;
        g_vk.pipe_cache_ctrl = true;
        g_vk.exec_stats = true;
        atomic_store_explicit(&s_gp_last_flags, 0, memory_order_relaxed);
        schedule_pipeline_build(&p_stats, false);
        for (int w = 0; w < 1000 && atomic_load(&p_stats.state) == 0; w++) usleep(100);
        bool ok_exec_stats = atomic_load(&p_stats.state) == 1 &&
                             (atomic_load(&s_gp_last_flags) & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) == 0 &&
                             atomic_load(&stat_warm_pipe_hits) == wh_off0 &&
                             atomic_load(&stat_warm_pipe_misses) == wm_off0;

        // Case 8: get_program() inline warm hit & FS-missing probe miss both call account_build_wait() once (no double count).
        bool ok_prog_hit = false, ok_prog_miss = false;
        char old_cwd[512] = {0};
        char tmp_tmpl[] = "/data/local/tmp/rtlu_warm_XXXXXX";
        if (getcwd(old_cwd, sizeof old_cwd) && mkdtemp(tmp_tmpl)) {
            char cdir[600], sdir[600];
            snprintf(cdir, sizeof cdir, "%s/cache", tmp_tmpl);
            snprintf(sdir, sizeof sdir, "%s/cache/spirv", tmp_tmpl);
            if (mkdir(cdir, 0755) == 0 && mkdir(sdir, 0755) == 0 && chdir(tmp_tmpl) == 0) {
                static uint8_t prog_vs_code[0x240], prog_fs_hit[0x240], prog_fs_miss[0x240];
                memset(prog_vs_code, 0x11, sizeof prog_vs_code);
                memset(prog_fs_hit, 0x22, sizeof prog_fs_hit);
                memset(prog_fs_miss, 0x33, sizeof prog_fs_miss);
                ShaderKey vk_g = {0}, fk_g = {0};
                fk_g.glsl = true;
                uint64_t vh1 = 0, vh2 = 0, fh1 = 0, fh2 = 0;
                bool vk_ok = mw_stage_key(prog_vs_code, 0x200, 0, STAGE_VERTEX, &vk_g, current_trans_flags(STAGE_VERTEX),
                                          HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &vh1, &vh2);
                ShaderKey fk_store = fk_g;
                fk_store.vs_out_mask = 0x55u;
                bool fk_ok = mw_stage_key(prog_fs_hit, 0x200, 0, STAGE_FRAGMENT, &fk_store, current_trans_flags(STAGE_FRAGMENT),
                                          HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &fh1, &fh2);
                ShaderInfo vs_meta = {.stage = STAGE_VERTEX, .out_mask = 0x55u};
                ShaderInfo fs_meta = {.stage = STAGE_FRAGMENT, .out_mask = 0x1u};
                if (vk_ok && fk_ok &&
                    mw_meta_store("cache/spirv", vh1, vh2, STAGE_VERTEX, &vs_meta, 0xAAA1ull, false, 0) &&
                    mw_meta_store("cache/spirv", fh1, fh2, STAGE_FRAGMENT, &fs_meta, 0xBBB1ull, false, 1)) {
                    s_mock_spv_hit = true;
                    s_frame_counter = 205;
                    NvnProgram np_hit = {.stage_mask = 3,
                                         .stages = {[0] = {.code_addr = (uint64_t)(uintptr_t)prog_vs_code, .const_offset = 0x200},
                                                    [1] = {.code_addr = (uint64_t)(uintptr_t)prog_fs_hit, .const_offset = 0x200}}};
                    uint64_t sbw_p0 = stat_build_wait_ns, bbw_p0 = atomic_load(&boot_build_wait_ns);
                    uint64_t wait_p0 = atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]), sw_p0 = atomic_load(&stat_build_waits);
                    uint64_t bld_p0 = atomic_load(&g_bench_perf[BP_BUILDS]), wph_p0 = atomic_load(&stat_warm_prog_hits);
                    atomic_store(&stat_build_wait_max_ns, 0);
                    Prog *gp_hit = get_program(&np_hit, &vk_g, &fk_g, false);
                    uint64_t gp_hit_dt = stat_build_wait_ns - sbw_p0;
                    ok_prog_hit = gp_hit && atomic_load(&gp_hit->state) == 1 &&
                                  atomic_load(&stat_warm_prog_hits) == wph_p0 + 1 &&
                                  gp_hit_dt > 0 &&
                                  (atomic_load(&boot_build_wait_ns) - bbw_p0) == gp_hit_dt &&
                                  (atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]) - wait_p0) == gp_hit_dt &&
                                  atomic_load(&stat_build_waits) == sw_p0 + 1 &&
                                  atomic_load(&stat_build_wait_max_ns) >= gp_hit_dt &&
                                  atomic_load(&g_bench_perf[BP_BUILDS]) == bld_p0 + 1;
                    if (!ok_prog_hit)
                        printf("  [diag 8a] gp=%p state=%d wph=%llu->%llu dt=%llu bbw=%llu wait=%llu sw=%llu->%llu max=%llu bld=%llu->%llu\n",
                               (void *)gp_hit, gp_hit ? atomic_load(&gp_hit->state) : -1,
                               (unsigned long long)wph_p0, (unsigned long long)atomic_load(&stat_warm_prog_hits),
                               (unsigned long long)gp_hit_dt,
                               (unsigned long long)(atomic_load(&boot_build_wait_ns) - bbw_p0),
                               (unsigned long long)(atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]) - wait_p0),
                               (unsigned long long)sw_p0, (unsigned long long)atomic_load(&stat_build_waits),
                               (unsigned long long)atomic_load(&stat_build_wait_max_ns),
                               (unsigned long long)bld_p0, (unsigned long long)atomic_load(&g_bench_perf[BP_BUILDS]));

                    s_frame_counter = 206;
                    NvnProgram np_miss = {.stage_mask = 3,
                                          .stages = {[0] = {.code_addr = (uint64_t)(uintptr_t)prog_vs_code, .const_offset = 0x200},
                                                     [1] = {.code_addr = (uint64_t)(uintptr_t)prog_fs_miss, .const_offset = 0x200}}};
                    uint64_t sbw_p1 = stat_build_wait_ns, bbw_p1 = atomic_load(&boot_build_wait_ns);
                    uint64_t wait_p1 = atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]), sw_p1 = atomic_load(&stat_build_waits);
                    uint64_t mm_p1 = atomic_load(&stat_meta_misses), wph_p1 = atomic_load(&stat_warm_prog_hits);
                    Prog *gp_miss = get_program(&np_miss, &vk_g, &fk_g, false);
                    for (int w = 0; w < 1000 && gp_miss && atomic_load(&gp_miss->state) == 0; w++) usleep(100);
                    uint64_t gp_miss_dt = stat_build_wait_ns - sbw_p1;
                    ok_prog_miss = gp_miss && gp_miss_dt > 0 &&
                                   atomic_load(&stat_warm_prog_hits) == wph_p1 &&
                                   atomic_load(&stat_meta_misses) == mm_p1 + 1 &&
                                   (atomic_load(&boot_build_wait_ns) - bbw_p1) == gp_miss_dt &&
                                   (atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]) - wait_p1) == gp_miss_dt &&
                                   atomic_load(&stat_build_waits) == sw_p1 + 1;
                    if (!ok_prog_miss)
                        printf("  [diag 8b] gp=%p state=%d wph=%llu->%llu mm=%llu->%llu dt=%llu bbw=%llu wait=%llu sw=%llu->%llu\n",
                               (void *)gp_miss, gp_miss ? atomic_load(&gp_miss->state) : -1,
                               (unsigned long long)wph_p1, (unsigned long long)atomic_load(&stat_warm_prog_hits),
                               (unsigned long long)mm_p1, (unsigned long long)atomic_load(&stat_meta_misses),
                               (unsigned long long)gp_miss_dt,
                               (unsigned long long)(atomic_load(&boot_build_wait_ns) - bbw_p1),
                               (unsigned long long)(atomic_load(&g_bench_perf[BP_BUILD_WAIT_NS]) - wait_p1),
                               (unsigned long long)sw_p1, (unsigned long long)atomic_load(&stat_build_waits));
                    jobs_drain();

                    // Case 8c: urgent keep=true draw hits warm .smeta inline without bouncing to worker.
                    static uint8_t prog_fs_urg[0x240];
                    memset(prog_fs_urg, 0x23, sizeof prog_fs_urg);
                    uint64_t uh1 = 0, uh2 = 0;
                    bool uk_ok = mw_stage_key(prog_fs_urg, 0x200, 0, STAGE_FRAGMENT, &fk_store,
                                              current_trans_flags(STAGE_FRAGMENT), HEAP_BASE, HEAP_MAX,
                                              MW_META_BUILD_ID, &uh1, &uh2) &&
                                 mw_meta_store("cache/spirv", uh1, uh2, STAGE_FRAGMENT, &fs_meta, 0xCCC1ull, false, 1);
                    NvnProgram np_urg = {.stage_mask = 3,
                                         .stages = {[0] = {.code_addr = (uint64_t)(uintptr_t)prog_vs_code, .const_offset = 0x200},
                                                    [1] = {.code_addr = (uint64_t)(uintptr_t)prog_fs_urg, .const_offset = 0x200}}};
                    uint64_t wph_u0 = atomic_load(&stat_warm_prog_hits);
                    Prog *gp_urg = uk_ok ? get_program(&np_urg, &vk_g, &fk_g, true) : NULL;
                    bool ok_urg_meta = gp_urg && atomic_load(&gp_urg->state) == 1 &&
                                       atomic_load(&stat_warm_prog_hits) == wph_u0 + 1;

                    // Case 8d: cold keep pipeline miss triggers keep_lookahead_dispatch() onto upcoming draws.
                    static uint8_t prog_fs_la[0x240];
                    memset(prog_fs_la, 0x44, sizeof prog_fs_la);
                    NvnProgram np_la = {.stage_mask = 3,
                                        .stages = {[0] = {.code_addr = (uint64_t)(uintptr_t)prog_vs_code, .const_offset = 0x200},
                                                   [1] = {.code_addr = (uint64_t)(uintptr_t)prog_fs_la, .const_offset = 0x200}}};
                    ShaderKey vk_la, fk_la;
                    memset(&vk_la, 0, sizeof vk_la);
                    memset(&fk_la, 0, sizeof fk_la);
                    vk_la.glsl = fk_la.glsl = 1;
                    vk_la.flip_y = fk_la.flip_y = (nvn_window_origin() == 0);
                    vk_la.depth_minus_one = (nvn_depth_mode() == 0);
                    fk_la.no_ds_write = gmem_miss_log_on();
                    ShaderInfo *la_vi = calloc(1, sizeof(ShaderInfo)), *la_fi = calloc(1, sizeof(ShaderInfo));
                    la_vi->stage = STAGE_VERTEX; la_fi->stage = STAGE_FRAGMENT;
                    Prog *la_pr = get_program(&np_la, &vk_la, &fk_la, false);
                    jobs_drain();
                    la_pr->vi = la_vi; la_pr->fi = la_fi;
                    la_pr->layout = (VkPipelineLayout)(uintptr_t)0x61234;
                    atomic_fetch_add(&live_programs, 1);
                    la_pr->vs = (VkShaderModule)(uintptr_t)0x71234;
                    la_pr->fs = (VkShaderModule)(uintptr_t)0x71235;
                    atomic_store(&la_pr->state, 1);

                    CmdRec seq4[4] = {0};
                    seq4[0] = (CmdRec){.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec), .x = {4, 0, 3, 0}};
                    seq4[1] = (CmdRec){.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_la}};
                    seq4[2] = (CmdRec){.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec), .x = {4, 0, 3, 0}};
                    seq4[3] = (CmdRec){.op = CMD_END, .size = sizeof(CmdRec)};

                    const void *saved_rec = g_cur_rec;
                    RtState saved_rt = st.rt;
                    uint32_t saved_pnc = pass_ncolor;
                    VkFormat saved_pcol[8]; memcpy(saved_pcol, pass_color, sizeof saved_pcol);
                    VkFormat saved_pd = pass_depth, saved_ps = pass_stencil;
                    uint32_t saved_psamp = pass_samples;
                    uint32_t saved_chm = st.channel_mask;
                    uint8_t saved_cs0 = st.color_state[0];
                    int saved_na = st.nattrib;
                    memset(&st.rt, 0, sizeof st.rt);
                    st.rt.ncolor = 1; st.rt.depth = NULL;
                    pass_ncolor = 1; pass_color[0] = VK_FORMAT_R8G8B8A8_UNORM;
                    pass_depth = pass_stencil = VK_FORMAT_UNDEFINED; pass_samples = 1;
                    st.channel_mask = 0xFu; st.color_state[0] = 0; st.nattrib = 0;

                    g_vk.exec_stats = saved_exec_stats;
                    atomic_store(&s_gp_fail_cache_only, true);
                    Pipe p_cold_keep = {0};
                    p_cold_keep.k.prog = la_pr;
                    p_cold_keep.k.ncolor = 1; p_cold_keep.k.color[0] = VK_FORMAT_R8G8B8A8_UNORM;
                    g_cur_rec = &seq4[0];
                    size_t pc_before = pipe_cache.count;
                    schedule_pipeline_build(&p_cold_keep, true);
                    jobs_drain();
                    uint32_t la_cnt = g_keep_la_dispatched;
                    bool ok_la = ok_urg_meta && la_cnt == 1 && pipe_cache.count == pc_before + 1 &&
                                 atomic_load(&p_cold_keep.state) == 1;

                    atomic_store(&s_gp_fail_cache_only, false);
                    g_cur_rec = saved_rec;
                    st.rt = saved_rt;
                    pass_ncolor = saved_pnc; memcpy(pass_color, saved_pcol, sizeof pass_color);
                    pass_depth = saved_pd; pass_stencil = saved_ps; pass_samples = saved_psamp;
                    st.channel_mask = saved_chm; st.color_state[0] = saved_cs0; st.nattrib = saved_na;
                    if (!ok_la) printf("  [diag 8cd] urg=%d la_cnt=%u pc=%zu->%zu st=%d\n", ok_urg_meta, la_cnt, pc_before, pipe_cache.count, atomic_load(&p_cold_keep.state));
                    ok_prog_hit &= ok_la;

                    // Case 8e: MW_PERF_VSTRIM multi-FS pair keys hit inline on warm .spv and punt async on cold .spv miss.
                    {
                        static uint8_t vt_fs_full[0x240], vt_fs_depth[0x240], vt_fs_cold[0x240];
                        memset(vt_fs_full, 0x51, sizeof vt_fs_full);
                        memset(vt_fs_depth, 0x52, sizeof vt_fs_depth);
                        memset(vt_fs_cold, 0x53, sizeof vt_fs_cold);
                        ShaderKey vk_vt = vk_g, fk_vt = fk_g;
                        vk_vt.perf = fk_vt.perf = MW_PERF_IPA | MW_PERF_VSTRIM;
                        ShaderKey fk_vt_store = fk_vt;
                        fk_vt_store.vs_out_mask = 0x55u;
                        uint32_t vtf = current_trans_flags(STAGE_VERTEX), ftf = current_trans_flags(STAGE_FRAGMENT);
                        uint64_t vs_raw1 = 0, vs_raw2 = 0;
                        uint64_t fpre1 = 0, fpre2 = 0, dpre1 = 0, dpre2 = 0, cpre1 = 0, cpre2 = 0;
                        uint64_t pv1 = 0, pv2 = 0, pd1 = 0, pd2 = 0, pc1 = 0, pc2 = 0;
                        uint64_t ff1 = 0, ff2 = 0, fd1 = 0, fd2 = 0, fc1 = 0, fc2 = 0;
                        bool vt_ok =
                            mw_stage_key(prog_vs_code, 0x200, 0, STAGE_VERTEX, &vk_vt, vtf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &vs_raw1, &vs_raw2) &&
                            mw_stage_key(vt_fs_full, 0x200, 0, STAGE_FRAGMENT, &fk_vt, ftf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &fpre1, &fpre2) &&
                            mw_stage_key(vt_fs_depth, 0x200, 0, STAGE_FRAGMENT, &fk_vt, ftf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &dpre1, &dpre2) &&
                            mw_stage_key(vt_fs_cold, 0x200, 0, STAGE_FRAGMENT, &fk_vt, ftf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &cpre1, &cpre2) &&
                            mw_vstrim_pair_key(vs_raw1, vs_raw2, fpre1, fpre2, &pv1, &pv2) &&
                            mw_vstrim_pair_key(vs_raw1, vs_raw2, dpre1, dpre2, &pd1, &pd2) &&
                            mw_vstrim_pair_key(vs_raw1, vs_raw2, cpre1, cpre2, &pc1, &pc2) &&
                            pv1 != pd1 && pv1 != pc1 && pd1 != pc1 &&
                            mw_stage_key(vt_fs_full, 0x200, 0, STAGE_FRAGMENT, &fk_vt_store, ftf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &ff1, &ff2) &&
                            mw_stage_key(vt_fs_depth, 0x200, 0, STAGE_FRAGMENT, &fk_vt_store, ftf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &fd1, &fd2) &&
                            mw_stage_key(vt_fs_cold, 0x200, 0, STAGE_FRAGMENT, &fk_vt_store, ftf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &fc1, &fc2) &&
                            mw_meta_store("cache/spirv", pv1, pv2, STAGE_VERTEX, &vs_meta, 0xE101ull, false, 0) &&
                            mw_meta_store("cache/spirv", pd1, pd2, STAGE_VERTEX, &vs_meta, 0xE102ull, false, 0) &&
                            mw_meta_store("cache/spirv", pc1, pc2, STAGE_VERTEX, &vs_meta, 0xE103ull, false, 0) &&
                            mw_meta_store("cache/spirv", ff1, ff2, STAGE_FRAGMENT, &fs_meta, 0xE201ull, false, 1) &&
                            mw_meta_store("cache/spirv", fd1, fd2, STAGE_FRAGMENT, &fs_meta, 0xE202ull, false, 1) &&
                            mw_meta_store("cache/spirv", fc1, fc2, STAGE_FRAGMENT, &fs_meta, 0xE203ull, false, 1);

                        s_frame_counter = 207;
                        s_mock_spv_miss_hash = 0xE103ull;  // cold .spv miss on third pair
                        uint64_t wph_vt0 = atomic_load(&stat_warm_prog_hits);
                        uint64_t mm_vt0 = atomic_load(&stat_meta_misses);
                        NvnProgram np_vt1 = {.stage_mask = 3, .stages = {[0] = {.code_addr = (uint64_t)(uintptr_t)prog_vs_code, .const_offset = 0x200},
                                                                         [1] = {.code_addr = (uint64_t)(uintptr_t)vt_fs_full, .const_offset = 0x200}}};
                        NvnProgram np_vt2 = {.stage_mask = 3, .stages = {[0] = {.code_addr = (uint64_t)(uintptr_t)prog_vs_code, .const_offset = 0x200},
                                                                         [1] = {.code_addr = (uint64_t)(uintptr_t)vt_fs_depth, .const_offset = 0x200}}};
                        NvnProgram np_vt3 = {.stage_mask = 3, .stages = {[0] = {.code_addr = (uint64_t)(uintptr_t)prog_vs_code, .const_offset = 0x200},
                                                                         [1] = {.code_addr = (uint64_t)(uintptr_t)vt_fs_cold, .const_offset = 0x200}}};
                        Prog *p_vt1 = vt_ok ? get_program(&np_vt1, &vk_vt, &fk_vt, false) : NULL;
                        Prog *p_vt2 = vt_ok ? get_program(&np_vt2, &vk_vt, &fk_vt, false) : NULL;
                        Prog *p_vt3 = vt_ok ? get_program(&np_vt3, &vk_vt, &fk_vt, false) : NULL;
                        jobs_drain();
                        bool ok_vt = vt_ok &&
                                     p_vt1 && atomic_load(&p_vt1->state) == 1 &&
                                     p_vt2 && atomic_load(&p_vt2->state) == 1 &&
                                     p_vt3 && atomic_load(&p_vt3->state) == 2 &&  // punted to async mock translate_program
                                     atomic_load(&stat_warm_prog_hits) == wph_vt0 + 2 &&
                                     atomic_load(&stat_meta_misses) == mm_vt0 + 1;
                        if (!ok_vt)
                            printf("  [diag 8e] vt_ok=%d st=(%d,%d,%d) wph=%llu->%llu mm=%llu->%llu\n", vt_ok,
                                   p_vt1 ? atomic_load(&p_vt1->state) : -1, p_vt2 ? atomic_load(&p_vt2->state) : -1,
                                   p_vt3 ? atomic_load(&p_vt3->state) : -1,
                                   (unsigned long long)wph_vt0, (unsigned long long)atomic_load(&stat_warm_prog_hits),
                                   (unsigned long long)mm_vt0, (unsigned long long)atomic_load(&stat_meta_misses));
                        ok_prog_hit &= ok_vt;
                        s_mock_spv_miss_hash = 0;
                        const uint64_t vt_rm[6] = {pv1, pd1, pc1, ff1, fd1, fc1};
                        for (int ri = 0; ri < 6; ri++) {
                            char prm[640];
                            snprintf(prm, sizeof prm, "%s/%016llx.smeta", sdir, (unsigned long long)vt_rm[ri]);
                            unlink(prm);
                        }
                    }

                    char p3[640];
                    snprintf(p3, sizeof p3, "%s/%016llx.smeta", sdir, (unsigned long long)uh1);
                    unlink(p3);
                    s_mock_spv_hit = false;
                } else {
                    printf("  [diag 8 setup] vk_ok=%d fk_ok=%d\n", vk_ok, fk_ok);
                }
                char p1[640], p2[640];
                snprintf(p1, sizeof p1, "%s/%016llx.smeta", sdir, (unsigned long long)vh1);
                snprintf(p2, sizeof p2, "%s/%016llx.smeta", sdir, (unsigned long long)fh1);
                unlink(p1);
                unlink(p2);
                (void)chdir(old_cwd);
            }
            rmdir(sdir);
            rmdir(cdir);
            rmdir(tmp_tmpl);
        }

        jobs_drain();
        atomic_store_explicit(&s_gp_fail_cache_only, false, memory_order_relaxed);
        atomic_store_explicit(&s_gp_stray_on_fail, false, memory_order_relaxed);
        atomic_store_explicit(&s_mock_now_step, 0, memory_order_relaxed);
        atomic_store(&live_gpipes, live0);
        g_vk.pipe_cache_ctrl = saved_pcc;
        g_vk.exec_stats = saved_exec_stats;
        g_vk.pcache = saved_pcache;
        g_benchmark = saved_bench;
        g_inline_steal = saved_steal;
        vk_exec_reset();
        bool ok_warm_all = ok_miss_ret && ok_miss_flags && ok_miss_clean && ok_hit && ok_fallback && ok_abort &&
                           ok_crp_probe && ok_crp_fail && ok_fp30 && ok_fp45 && ok_fp60 && ok_fp0 && ok_fpoff &&
                           ok_pcc_off && ok_exec_stats && ok_prog_hit && ok_prog_miss;
        if (!ok_warm_all)
            printf("  warm fail breakdown: miss=(%d,%d,%d) hit=%d fb=%d abort=%d crp=(%d,%d) fp=(%d,%d,%d,%d,%d) bypass=(%d,%d) prog=(%d,%d)\n",
                   ok_miss_ret, ok_miss_flags, ok_miss_clean, ok_hit, ok_fallback, ok_abort,
                   ok_crp_probe, ok_crp_fail, ok_fp30, ok_fp45, ok_fp60, ok_fp0, ok_fpoff,
                   ok_pcc_off, ok_exec_stats, ok_prog_hit, ok_prog_miss);
        check("warm-cache fastpath integration: cache_only probe/stray destroy, hit/miss account_build_wait, worker fallback, jobs_abort, null crp, framepace_target budget, get_program inline hit/miss, and flag-off/exec_stats bypass",
              ok_warm_all);
    }

    {
    // 11. BC3 / BC5_UNORM -> ASTC 4x4 gating, env precedence, view_format, and exec.c safety guards.
    bool ok_env =
        run_bc_astc_cfg_fork(NULL, NULL, NULL, NULL, true, true, true) &&
        run_bc_astc_cfg_fork("0", NULL, NULL, NULL, true, false, false) &&
        run_bc_astc_cfg_fork("0", NULL, "1", NULL, true, true, false) &&
        run_bc_astc_cfg_fork("0", NULL, NULL, "1", true, false, true) &&
        run_bc_astc_cfg_fork("1", "0", "0", NULL, false, false, true) &&
        run_bc_astc_cfg_fork("", NULL, NULL, NULL, true, true, true);

    unsetenv("LARECOMP_BC_ASTC_EXT");
    unsetenv("LARECOMP_BC1_ASTC");
    unsetenv("LARECOMP_BC3_ASTC");
    unsetenv("LARECOMP_BC5_ASTC");
    mock_no_bc = true;

    VkFormat bcvf = VK_FORMAT_UNDEFINED;
    uint8_t bcam = 0;
    bool astc_cpu = false;
    NvnTexture t_bc3_u = make_bc_tex(0x44, 32, 32, 0, 1, 1);
    NvnTexture t_bc3_s = make_bc_tex(0x48, 32, 32, 0, 1, 1);
    NvnTexture t_bc5_u = make_bc_tex(0x4B, 32, 32, 0, 1, 1);
    NvnTexture t_bc5_sn = make_bc_tex(0x4C, 32, 32, 0, 1, 1);
    bool ok_fmt =
        resolve_tex_format(&t_bc3_u, &bcvf, &bcam, &astc_cpu, true) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK &&
        bcvf == VK_FORMAT_BC3_UNORM_BLOCK && bcam == VK_BC_ASTC_RGBA && !astc_cpu &&
        resolve_tex_format(&t_bc3_s, &bcvf, &bcam, &astc_cpu, true) == VK_FORMAT_ASTC_4x4_SRGB_BLOCK &&
        bcvf == VK_FORMAT_BC3_SRGB_BLOCK && bcam == VK_BC_ASTC_RGBA && !astc_cpu &&
        resolve_tex_format(&t_bc5_u, &bcvf, &bcam, &astc_cpu, true) == VK_FORMAT_ASTC_4x4_UNORM_BLOCK &&
        bcvf == VK_FORMAT_BC5_UNORM_BLOCK && bcam == VK_BC_ASTC_LA && !astc_cpu &&
        resolve_tex_format(&t_bc5_sn, &bcvf, &bcam, &astc_cpu, true) == VK_FORMAT_R8G8_SNORM &&
        bcvf == VK_FORMAT_BC5_SNORM_BLOCK && bcam == VK_BC_ASTC_NONE && !astc_cpu;

    const uint32_t excl_fmts[3] = {0x42, 0x44, 0x4B};
    const uint32_t excl_cases[5][3] = {{8, 1, 1}, {0, 2, 1}, {0, 0, 1}, {0, 3, 1}, {0, 1, 4}};
    bool ok_excl = true;
    for (int fi = 0; fi < 3; fi++) {
        VkFormat exp_f = excl_fmts[fi] == 0x4B ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        for (int ci = 0; ci < 5; ci++) {
            NvnTexture ex = make_bc_tex(excl_fmts[fi], 32, 32, excl_cases[ci][0], excl_cases[ci][1], excl_cases[ci][2]);
            VkFormat gv = resolve_tex_format(&ex, &bcvf, &bcam, &astc_cpu, true);
            if (gv != exp_f || bcam != VK_BC_ASTC_NONE) ok_excl = false;
        }
    }

    NvnTextureView v_srgb = {.format = 0x48, .setmask = 4};
    NvnTextureView v_unorm = {.format = 0x44, .setmask = 4};
    NvnTextureView v_bc5s = {.format = 0x4C, .setmask = 4};
    bool ok_views =
        view_format(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK, VK_BC_ASTC_RGBA,
                    VK_IMAGE_ASPECT_COLOR_BIT, false, VK_FORMAT_UNDEFINED, &t_bc3_u, &v_srgb, true, false) ==
            VK_FORMAT_ASTC_4x4_SRGB_BLOCK &&
        view_format(VK_FORMAT_ASTC_4x4_SRGB_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK, VK_BC_ASTC_RGBA,
                    VK_IMAGE_ASPECT_COLOR_BIT, false, VK_FORMAT_UNDEFINED, &t_bc3_s, &v_unorm, true, false) ==
            VK_FORMAT_ASTC_4x4_UNORM_BLOCK &&
        view_format(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK, VK_BC_ASTC_LA,
                    VK_IMAGE_ASPECT_COLOR_BIT, false, VK_FORMAT_UNDEFINED, &t_bc5_u, &v_unorm, true, false) ==
            VK_FORMAT_ASTC_4x4_UNORM_BLOCK &&
        view_format(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_BC5_UNORM_BLOCK, VK_BC_ASTC_LA,
                    VK_IMAGE_ASPECT_COLOR_BIT, false, VK_FORMAT_UNDEFINED, &t_bc5_u, &v_bc5s, true, false) ==
            VK_FORMAT_ASTC_4x4_UNORM_BLOCK;

    NvnTexture t_bc3 = make_bc_tex(0x44, 32, 32, 0, 1, 1);
    NvnTexture t_bc3_b = make_bc_tex(0x44, 32, 32, 0, 1, 1);
    NvnTexture t_bc3_fresh = make_bc_tex(0x44, 32, 32, 0, 1, 1);
    NvnTexture t_bc3_cview = make_bc_tex(0x44, 32, 32, 0, 1, 1);
    NvnTexture t_bc5 = make_bc_tex(0x4B, 32, 32, 0, 1, 1);
    NvnTexture t_bc5_sm = make_bc_tex(0x4B, 16, 16, 0, 1, 1);
    NvnTexture t_bc5_blit_dst = make_bc_tex(0x4B, 16, 16, 0, 1, 1);
    NvnTexture t_rgba = make_bc_tex(0x25, 32, 32, 0, 1, 1);
    vk_tex(&t_bc3, false);
    vk_tex(&t_bc3_b, false);
    vk_tex(&t_bc5, false);
    vk_tex(&t_bc5_sm, false);
    vk_tex(&t_rgba, false);
    renderer_flush();

    int vc0 = stat_views_created;
    reset_pass(&t_bc3, NULL, 0xF, NULL);
    begin_pass();
    bool ok_rt_warm = in_pass && pass_color[0] == VK_FORMAT_UNDEFINED &&
                      !((TexBackend *)t_bc3.backend)->gpu_owned && stat_views_created == vc0;
    vk_end_pass();
    reset_pass(&t_bc3_fresh, NULL, 0xF, NULL);
    begin_pass();
    bool ok_rt_fresh = in_pass && pass_color[0] == VK_FORMAT_UNDEFINED && t_bc3_fresh.backend &&
                       !((TexBackend *)t_bc3_fresh.backend)->gpu_owned && stat_views_created == vc0;
    vk_end_pass();
    reset_pass(&t_bc3_cview, NULL, 0xF, NULL);
    st.rt.has_cview[0] = 1;
    st.rt.cview[0] = (NvnTextureView){.format = 0x25, .setmask = 4};
    begin_pass();
    bool ok_rt_cview = in_pass && pass_color[0] == VK_FORMAT_UNDEFINED && t_bc3_cview.backend &&
                       !((TexBackend *)t_bc3_cview.backend)->gpu_owned && stat_views_created == vc0;
    vk_end_pass();
    bool ok_rt_skip = ok_rt_warm && ok_rt_fresh && ok_rt_cview;
    renderer_flush();

    int b2i0 = stat_b2i;
    TexRefRec dst_bc3 = {.tex = (uint64_t)(uintptr_t)&t_bc3};
    copy_buffer_to_texture((uint64_t)(uintptr_t)alloc_guest(1024), &dst_bc3, 0, 0);
    renderer_flush();
    bool ok_b2t_skip = stat_b2i == b2i0 && !((TexBackend *)t_bc3.backend)->gpu_owned;

    int cpy0 = stat_copies, blt0 = stat_blits;
    TexRefRec sr_3 = {.tex = (uint64_t)(uintptr_t)&t_bc3}, dr_3b = {.tex = (uint64_t)(uintptr_t)&t_bc3_b};
    copy_texture(&sr_3, &dr_3b, 0);
    renderer_flush();
    bool ok_copy_same = stat_copies == cpy0 + 1 && stat_blits == blt0;

    int cpy1 = stat_copies, blt1 = stat_blits;
    TexRefRec sr_la = {.tex = (uint64_t)(uintptr_t)&t_bc5_sm}, dr_rb = {.tex = (uint64_t)(uintptr_t)&t_rgba};
    TexRefRec dr_5dst = {.tex = (uint64_t)(uintptr_t)&t_bc5_blit_dst};
    copy_texture(&sr_la, &dr_rb, 1);
    copy_texture(&dr_rb, &sr_la, 1);
    copy_texture(&dr_rb, &dr_5dst, 1);
    copy_texture(&sr_3, &dr_rb, 1);
    renderer_flush();
    bool ok_blit_skip = stat_copies == cpy1 && stat_blits == blt1 &&
                        t_bc5_blit_dst.backend && !((TexBackend *)t_bc5_blit_dst.backend)->gpu_owned &&
                        !((TexBackend *)t_rgba.backend)->gpu_owned;

    TexBackend *sn0 = snapshot_image(&t_bc3, (TexBackend *)t_bc3.backend);
    VkImage img0 = sn0 ? sn0->image : VK_NULL_HANDLE;
    TexBackend *sn1 = snapshot_image(&t_bc3, (TexBackend *)t_bc5.backend);
    bool ok_snap = sn0 && sn0 == sn1 && img0 != VK_NULL_HANDLE &&
                   sn1->image != img0 && sn1->bc_astc_mode == VK_BC_ASTC_LA;

    backend_texture_destroyed(&t_bc3);
    backend_texture_destroyed(&t_bc3_b);
    backend_texture_destroyed(&t_bc3_fresh);
    backend_texture_destroyed(&t_bc3_cview);
    backend_texture_destroyed(&t_bc5);
    backend_texture_destroyed(&t_bc5_sm);
    backend_texture_destroyed(&t_bc5_blit_dst);
    backend_texture_destroyed(&t_rgba);
    snapshots_invalidate(NULL);
    mock_no_bc = false;
    bool ok_native_bc =
        resolve_tex_format(&t_bc3_u, &bcvf, &bcam, &astc_cpu, true) == VK_FORMAT_BC3_UNORM_BLOCK &&
        bcvf == VK_FORMAT_UNDEFINED && bcam == VK_BC_ASTC_NONE && !astc_cpu &&
        resolve_tex_format(&t_bc5_u, &bcvf, &bcam, &astc_cpu, true) == VK_FORMAT_BC5_UNORM_BLOCK &&
        bcvf == VK_FORMAT_UNDEFINED && bcam == VK_BC_ASTC_NONE && !astc_cpu;
    renderer_flush();

    if (!(ok_env && ok_fmt && ok_excl && ok_views && ok_rt_skip && ok_b2t_skip && ok_copy_same && ok_blit_skip && ok_snap && ok_native_bc))
        printf("  bc_astc fail: env=%d fmt=%d excl=%d views=%d rtskip=%d b2tskip=%d copy=%d blitskip=%d snap=%d nat=%d\n",
               ok_env, ok_fmt, ok_excl, ok_views, ok_rt_skip, ok_b2t_skip, ok_copy_same, ok_blit_skip, ok_snap, ok_native_bc);
    check("BC3/BC5_UNORM ASTC gating, env precedence, view_format, and exec.c ASTC guards",
          ok_env && ok_fmt && ok_excl && ok_views && ok_rt_skip && ok_b2t_skip && ok_copy_same && ok_blit_skip && ok_snap && ok_native_bc);
    }

    {
    // 12. Integration (#586): Mali RP opt look-ahead, STORE_OP_NONE restart, folded clear pass_written,
    //     packed D24_S8 temp-view materialization, vk_views_forget retention, and renderer_fence_seq().
    bool sv_mrg = g_vk.mali_rp_merge_opt, sv_sto = g_vk.mali_rp_store_opt, sv_dyn = g_vk.dyn_render;
    uint32_t sv_vid = g_vk.props.vendorID;
    int sv_ip = g_settings.inplace_reads;
    g_vk.props.vendorID = 0x13B5;
    g_vk.mali_rp_merge_opt = true;
    g_vk.mali_rp_store_opt = true;
    g_vk.dyn_render = true;
    g_settings.inplace_reads = 1;
    g_inplace_copy = -1;
    unsetenv("LARECOMP_VK_PASS_RESTART");
    unsetenv("LARECOMP_FEEDBACK_INPLACE");
    unsetenv("LARECOMP_FEEDBACK_COPY");
    vk_exec_reset();
    vk_mali_rp_flush_all_clears();
    mali_dclear_reset(&g_mali_dclears);
    mali_dclear_publish_count();
    renderer_flush();

    NvnTexture rc0 = make_tex(0x25, 64, 64, 8, 0x1111);
    NvnTexture rc1 = make_tex(0x25, 64, 64, 8, 0x2222);
    NvnTexture rc2 = make_tex(0x25, 64, 64, 8, 0x4444);
    NvnTexture rc_copy_dst = make_tex(0x25, 64, 64, 8, 0x3333);
    NvnTexture rd = make_tex(0x35, 64, 64, 8, 0);
    // Keep non-depth test targets ineligible for write-back despite LARECOMP_WRITEBACK_MAX=262144.
    rc0.addr = 0; rc1.addr = 0; rc2.addr = 0; rc_copy_dst.addr = 0;
    vk_tex(&rc0, true); vk_tex(&rc1, true); vk_tex(&rc2, true); vk_tex(&rc_copy_dst, true); vk_tex(&rd, true);
    renderer_flush();

    uint8_t *fs_code_c0 = alloc_guest(0x400), *fs_code_c01 = alloc_guest(0x400), *fs_code_c2 = alloc_guest(0x400);
    uint64_t fs_a0 = (uint64_t)(uintptr_t)fs_code_c0, fs_a01 = (uint64_t)(uintptr_t)fs_code_c01, fs_a2 = (uint64_t)(uintptr_t)fs_code_c2;
    mali_fs_meta_put(fs_a0, 0x1u);
    mali_fs_meta_put(fs_a01, 0xFFu);
    mali_fs_meta_put(fs_a2, 0xF00u);
    NvnProgram np_c0 = {.stage_mask = 3, .stages = {[0] = {.code_addr = fs_a0}, [1] = {.code_addr = fs_a0}}};
    NvnProgram np_c01 = {.stage_mask = 3, .stages = {[0] = {.code_addr = fs_a0}, [1] = {.code_addr = fs_a01}}};
    NvnProgram np_c2 = {.stage_mask = 3, .stages = {[0] = {.code_addr = fs_a0}, [1] = {.code_addr = fs_a2}}};

    // 10a1: look-ahead must skip no-op copy (tex==0) and observe subsequent draw writing slot 1 -> STORE_OP_STORE.
    enum { COPY_CMD_SZ = (sizeof(CmdRec) + 2u * sizeof(TexRefRec) + 7u) & ~7u };
    _Alignas(CmdRec) uint8_t seq_noop[5u * sizeof(CmdRec) + COPY_CMD_SZ];
    memset(seq_noop, 0, sizeof seq_noop);
    size_t soff = 0;
    CmdRec r_tmp = {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_c0}};
    memcpy(seq_noop + soff, &r_tmp, sizeof r_tmp); soff += r_tmp.size;
    r_tmp = (CmdRec){.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)};
    memcpy(seq_noop + soff, &r_tmp, sizeof r_tmp); soff += r_tmp.size;
    r_tmp = (CmdRec){.op = CMD_COPY_TEXTURE_TO_TEXTURE, .size = COPY_CMD_SZ};
    memcpy(seq_noop + soff, &r_tmp, sizeof r_tmp); soff += r_tmp.size;
    r_tmp = (CmdRec){.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_c01}};
    memcpy(seq_noop + soff, &r_tmp, sizeof r_tmp); soff += r_tmp.size;
    r_tmp = (CmdRec){.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)};
    memcpy(seq_noop + soff, &r_tmp, sizeof r_tmp); soff += r_tmp.size;
    _Alignas(CmdRec) CmdRec la_end = {.op = CMD_END, .size = sizeof(CmdRec)};
    memcpy(seq_noop + soff, &la_end, sizeof la_end); soff += la_end.size;
    assert(soff == sizeof seq_noop);
    reset_pass(&rc0, &rc1, 0xFF, (const CmdRec *)seq_noop);
    begin_pass();
    bool ok_noop_copy_store = in_pass && last_sop[1] == VK_ATTACHMENT_STORE_OP_STORE && !(g_mali_pass_store_none_mask & (1u << 1));
    vk_end_pass();
    renderer_flush();

    // 10a2: hitting look-ahead step cap (2048) falls back cleanly to conservative STORE_OP_STORE for slot 1.
    size_t cap_cnt = 2052u;
    CmdRec *cap_seq = calloc(cap_cnt, sizeof(CmdRec));
    assert(cap_seq);
    cap_seq[0] = (CmdRec){.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_c0}};
    for (size_t di = 1; di <= 2050u; di++)
        cap_seq[di] = (CmdRec){.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)};
    cap_seq[cap_cnt - 1] = la_end;
    reset_pass(&rc0, &rc1, 0xFF, cap_seq);
    begin_pass();
    bool ok_cap_store = in_pass && last_sop[1] == VK_ATTACHMENT_STORE_OP_STORE && !(g_mali_pass_store_none_mask & (1u << 1));
    vk_end_pass();
    free(cap_seq);
    renderer_flush();

    // 10a3: pass_dup_null step==0 must record sim_written for active duplicate slot, while step>0 breaks look-ahead.
    _Alignas(CmdRec) CmdRec seq_dup_s0[3] = {
        {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    reset_pass(&rc0, &rc0, 0xFF, seq_dup_s0);
    st.program = &np_c01;
    begin_pass();
    bool ok_dup_step0_store = in_pass && (pass_dup_null == (1u << 1)) &&
                              last_sop[0] == VK_ATTACHMENT_STORE_OP_STORE && !(g_mali_pass_store_none_mask & 1u);
    vk_end_pass();
    renderer_flush();

    _Alignas(CmdRec) CmdRec seq_dup_s1[6] = {
        {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
        {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_c01}},
        {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
        {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_c2}},
        {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    reset_pass(&rc0, &rc0, 0xFFFu, seq_dup_s1);
    st.rt.ncolor = 3; st.rt.color[2] = &rc2; st.program = &np_c0;
    begin_pass();
    bool ok_dup_step1_break = in_pass && (pass_dup_null == (1u << 1)) &&
                              last_sop[0] == VK_ATTACHMENT_STORE_OP_STORE &&
                              last_sop[2] == VK_ATTACHMENT_STORE_OP_NONE && (g_mali_pass_store_none_mask & (1u << 2)) != 0;
    vk_end_pass();
    renderer_flush();

    // Depth-vs-stencil STORE_OP_NONE asymmetry + selective clear() restart (depth clear does NOT restart stencil-NONE pass).
    _Alignas(CmdRec) CmdRec seq_none[3] = {
        {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_c0}},
        {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
        {.op = CMD_END, .size = sizeof(CmdRec)},
    };
    reset_pass(&rc0, &rc1, 0xFF, seq_none);
    st.rt.depth = &rd;
    st.ds[0] = 1; st.ds[1] = 1;  // depth write on, stencil off
    begin_pass();
    bool got_none_c1_s9 = in_pass && last_sop[1] == VK_ATTACHMENT_STORE_OP_NONE &&
                          last_sop_d == VK_ATTACHMENT_STORE_OP_STORE && last_sop_s == VK_ATTACHMENT_STORE_OP_NONE &&
                          (g_mali_pass_store_none_mask & (1u << 1)) != 0 &&
                          !(g_mali_pass_store_none_mask & (1u << 8)) && (g_mali_pass_store_none_mask & (1u << 9)) != 0;
    // Depth clear does not overlap slot1/stencil STORE_OP_NONE -> stays in the same pass.
    uint32_t passes_pre_dclr = stat_passes;
    clear(-1, 0, NULL, 0, true, 1.0f, false, 0, 0);
    bool ok_depth_clr_no_restart = in_pass && stat_passes == passes_pre_dclr && (g_mali_pass_store_none_mask & (1u << 9)) != 0;
    // Unexpected follow-up clear on color slot 1 restarts pass with STORE_OP_STORE cleanly (g_cur_rec = NULL -> full STORE fallback).
    g_cur_rec = NULL;
    float clr_zero[4] = {0, 0, 0, 0};
    clear(1, 0, clr_zero, 0xFu, false, 0.0f, false, 0, 0);
    bool ok_clear_restart_c1 = in_pass && stat_passes == passes_pre_dclr + 1u &&
                               last_sop[1] == VK_ATTACHMENT_STORE_OP_STORE && last_sop_d == VK_ATTACHMENT_STORE_OP_STORE &&
                               g_mali_pass_store_none_mask == 0;
    vk_end_pass();

    // Re-open pass with STORE_OP_NONE on stencil (bit 9) and verify stencil clear + selective mali_draw_store_write_mask.
    reset_pass(&rc0, &rc1, 0xFF, seq_none);
    st.rt.depth = &rd;
    st.ds[0] = 1; st.ds[1] = 1;
    begin_pass();
    uint32_t dsw_depth_only = mali_draw_store_write_mask(1u << 8);
    bool ok_depth_no_overlap = (dsw_depth_only == (1u << 8)) && !(dsw_depth_only & g_mali_pass_store_none_mask);
    st.ds[3] = 1; st.ds[5] = 3; st.stencil_mask[0] = 0xFF;  // stencil REPLACE active, depthWrite=1
    uint32_t dsw_sten = mali_draw_store_write_mask(draw_writes(&(Prog){.fs_out_mask = 1u}));
    bool ok_stencil_mask_sep = (dsw_sten & (1u << 9)) != 0 && (dsw_sten & g_mali_pass_store_none_mask) == (1u << 9);
    // Simulate draw_() pre-begin_pass restart path on STORE_OP_NONE overlap, plus explicit stencil clear restart.
    g_cur_rec = NULL;
    uint32_t passes_pre_sten = stat_passes;
    if (in_pass && !st.rt_dirty && (mali_draw_store_write_mask(1u << 8) & g_mali_pass_store_none_mask))
        st.rt_dirty = true;
    begin_pass();
    bool ok_draw_restart_s9 = in_pass && stat_passes == passes_pre_sten + 1u &&
                              last_sop_s == VK_ATTACHMENT_STORE_OP_STORE && g_mali_pass_store_none_mask == 0;
    vk_end_pass();
    reset_pass(&rc0, &rc1, 0xFF, seq_none);
    st.rt.depth = &rd; st.ds[0] = 1; st.ds[1] = 1;
    begin_pass();
    g_cur_rec = NULL;
    uint32_t passes_pre_sclr = stat_passes;
    clear(-1, 0, NULL, 0, false, 0.0f, true, 0x5Au, 0xFFu);
    bool ok_clear_restart_s9 = in_pass && stat_passes == passes_pre_sclr + 1u &&
                               last_sop_s == VK_ATTACHMENT_STORE_OP_STORE && g_mali_pass_store_none_mask == 0;
    vk_end_pass();
    renderer_flush();

    // 10b: Cross-RT deferred clear via exec_list() (clear rc0 -> draw rc1 -> bind rc0 -> folded LOAD_OP_CLEAR +
    //      pass_written -> resolve_feedback restart -> LOAD_OP_LOAD + pass_written==0) + depth folded pass_written.
    memset(&st, 0, sizeof st);
    typedef struct {
        uint64_t tex[8]; NvnTextureView views[8]; uint8_t has_view[8]; uint64_t depth; NvnTextureView dview; uint8_t has_dview;
    } RtSetPayload;
    enum {
        RT_CMD_SZ = (sizeof(CmdRec) + sizeof(RtSetPayload) + 7u) & ~7u,
        SC_CMD_SZ = (sizeof(CmdRec) + 16u + 7u) & ~7u
    };
    _Alignas(CmdRec) uint8_t seq_xrt[RT_CMD_SZ + SC_CMD_SZ + sizeof(CmdRec)];
    memset(seq_xrt, 0, sizeof seq_xrt);
    soff = 0;
    _Alignas(CmdRec) CmdRec xr_rt0 = {.op = CMD_SET_RENDER_TARGETS, .size = RT_CMD_SZ, .x = {1, 0, 0, 0, 0}};
    RtSetPayload rt_pay = {.tex = {(uint64_t)(uintptr_t)&rc0}};
    memcpy(seq_xrt + soff, &xr_rt0, sizeof xr_rt0);
    memcpy(seq_xrt + soff + sizeof(CmdRec), &rt_pay, sizeof rt_pay);
    soff += RT_CMD_SZ;
    _Alignas(CmdRec) CmdRec xr_sc = {.op = CMD_SET_SCISSORS, .size = SC_CMD_SZ, .x = {0, 1}};
    int32_t sc_full[4] = {0, 0, 64, 64};
    memcpy(seq_xrt + soff, &xr_sc, sizeof xr_sc);
    memcpy(seq_xrt + soff + sizeof(CmdRec), sc_full, 16);
    soff += SC_CMD_SZ;
    _Alignas(CmdRec) CmdRec xr_end = {.op = CMD_END, .size = sizeof(CmdRec)};
    memcpy(seq_xrt + soff, &xr_end, sizeof xr_end);
    soff += xr_end.size;
    assert(soff == sizeof seq_xrt);
    exec_list((uint64_t)(uintptr_t)seq_xrt, 0);
    st.channel_mask = 0xFu;
    bool ok_def1 = mali_try_defer_rt_clear(0, clr_zero, 0xFu, false, 0.0f, false, 0, 0);
    st.rt.color[0] = &rc1; st.rt_dirty = true;
    begin_pass();  // opens & draws rc1 without flushing rc0's deferred clear!
    sim_draw_rows(0, 1, 0x2223);
    vk_end_pass();
    bool ok_xrt_kept = ok_def1 && g_mali_dclears.count == 1;
    // Switch back to rc0 (prior snapshot invalidated), fold clear -> pass_written & 1 -> resolve_feedback restarts -> LOAD_OP_LOAD.
    st.rt.color[0] = &rc0; st.rt_dirty = true;
    snapshots_invalidate(NULL);
    uint32_t pass_before_fold = stat_passes;
    begin_pass();
    bool ok_folded_pw = ok_xrt_kept && g_mali_dclears.count == 0 && stat_passes == pass_before_fold + 1u &&
                        last_lop[0] == VK_ATTACHMENT_LOAD_OP_CLEAR && (pass_written & 1u) != 0;
    NvnTexEntry f_ents[2] = {[1] = {.tex = &rc0}};
    NvnDescPool f_dpool = {.count = 2, .entries = f_ents};
    ShaderInfo f_vs = {.stage = STAGE_VERTEX}, f_fs = {.stage = STAGE_FRAGMENT, .ntex = 1, .tex = {[0] = {.handle_offset = 0x20, .type = TEXTYPE_2D}}};
    Prog pr_ro = {.vi = &f_vs, .fi = &f_fs, .fs_out_mask = 0};
    st.tpool = &f_dpool; st.tex[1][0] = 0x100001ull;
    uint64_t ip_breaks0 = stat_inplace_breaks;
    { Prog *rf_p_ = &pr_ro; resolve_feedback(&rf_p_, 0); };
    bool ok_rf_dirty = ok_folded_pw && st.rt_dirty && stat_inplace_breaks == ip_breaks0 + 1u;
    begin_pass();
    bool ok_folded_fb = ok_rf_dirty && stat_passes == pass_before_fold + 2u &&
                        last_lop[0] == VK_ATTACHMENT_LOAD_OP_LOAD && (pass_written & 1u) == 0;
    vk_end_pass();
    snapshots_invalidate(NULL);
    renderer_flush();

    // Depth folded clear sets pass_written bit 8 via exec_list CMD_CLEAR_DEPTH_STENCIL.
    _Alignas(CmdRec) uint8_t seq_dsclr[sizeof(CmdRec) * 2];
    memset(seq_dsclr, 0, sizeof seq_dsclr);
    CmdRec dsc = {.op = CMD_CLEAR_DEPTH_STENCIL, .size = sizeof(CmdRec), .x = {1, 0, 0}, .f = {1.0f}};
    memcpy(seq_dsclr, &dsc, sizeof dsc);
    memcpy(seq_dsclr + sizeof(CmdRec), &la_end, sizeof la_end);
    memset(&st, 0, sizeof st);
    st.rt.ncolor = 1; st.rt.color[0] = &rc0; st.rt.depth = &rd; st.channel_mask = 0xFu;
    st.scissor[0][2] = 64; st.scissor[0][3] = 64; st.rt_dirty = true;
    exec_list((uint64_t)(uintptr_t)seq_dsclr, 0);
    begin_pass();
    bool ok_ds_fold_pw = last_lop_d == VK_ATTACHMENT_LOAD_OP_CLEAR && (pass_written & (1u << 8)) != 0 &&
                         g_mali_dclears.count == 0;
    vk_end_pass();
    renderer_flush();

    // 10c: vk_views_forget drops cached views cleanly while preserving deferred clears; mali_dclear_materialize() creates/defers temp view;
    //      also verify packed D24_S8 partial depth-only clear, CMD_CLEAR_TEXTURE deferral, rpcompat (dyn_render=false), & renderer_fence_seq().
    vk_views_forget((TexBackend *)rc0.backend);
    (void)vk_cmd();
    renderer_flush();
    vk_collect_dead();
    vk_view(&rc0, NULL, false, true, TEXTYPE_2D);
    reset_pass(&rc0, NULL, 0xF, NULL);
    int vc0 = stat_views_created, vd0 = stat_views_destroyed;
    bool ok_def2 = mali_try_defer_rt_clear(0, clr_zero, 0xFu, false, 0.0f, false, 0, 0);
    vk_views_forget((TexBackend *)rc0.backend);
    (void)sub();
    bool ok_live_clear_kept = ok_def2 && g_mali_dclears.count == 1 && atomic_load(&g_mali_dclears_pending) == 1;
    // Empty command buffer + pending deferred clear advances renderer_fence_seq() to submit_seq + 1.
    bool ok_fence_pending = !subs[cur_sub].main_begun && !subs[cur_sub].upload_begun && renderer_fence_seq() == submit_seq + 1u;
    vk_mali_rp_flush_clears_for(((TexBackend *)rc0.backend)->image);
    renderer_flush();
    vk_collect_dead();
    (void)sub();
    // Cached view path creates 1 view once on tb (replacing the forgotten one) and keeps it cached (not deferred).
    bool ok_temp_view = ok_live_clear_kept && g_mali_dclears.count == 0 && atomic_load(&g_mali_dclears_pending) == 0 &&
                        stat_views_created == vc0 + 1 && last_lop[0] == VK_ATTACHMENT_LOAD_OP_CLEAR &&
                        stat_views_destroyed == vd0 + 1 && renderer_fence_seq() == submit_seq;

    // Packed D24_S8 depth-only deferred clear -> materialize preserves stencil via LOAD_OP_LOAD + STORE_OP_NONE,
    // and reuses rd's already-cached VkImageView without allocating or deferring a temporary view.
    memset(&st, 0, sizeof st);
    st.rt.ncolor = 0; st.rt.depth = &rd;
    st.scissor[0][2] = 64; st.scissor[0][3] = 64; st.rt_dirty = true;
    int vc_ds = stat_views_created, vd_ds = stat_views_destroyed;
    bool ok_ds_def = mali_try_defer_rt_clear(-1, NULL, 0, true, 0.5f, false, 0, 0);
    vk_mali_rp_flush_clears_for(((TexBackend *)rd.backend)->image);
    renderer_flush();
    vk_collect_dead();
    bool ok_ds_partial = ok_ds_def && last_lop_d == VK_ATTACHMENT_LOAD_OP_CLEAR && last_sop_d == VK_ATTACHMENT_STORE_OP_STORE &&
                         last_lop_s == VK_ATTACHMENT_LOAD_OP_LOAD && last_sop_s == VK_ATTACHMENT_STORE_OP_NONE &&
                         stat_views_created == vc_ds && stat_views_destroyed == vd_ds;

    // CMD_CLEAR_TEXTURE deferral + dyn_render=false cached-view reuse + explicit NULL-backend temp-view fallback.
    int32_t ct_rg[6] = {0, 0, 0, 64, 64, 1};
    bool ct_whole = false;
    g_vk.dyn_render = false;
    int vc_ct = stat_views_created, vd_ct = stat_views_destroyed;
    bool ok_ct_def = mali_try_defer_clear_texture(&rc0, NULL, false, ct_rg, clr_zero, 0xFu, &ct_whole) && ct_whole;
    vk_mali_rp_flush_clears_for(((TexBackend *)rc0.backend)->image);
    renderer_flush();
    vk_collect_dead();
    TexBackend *rc0_tb = (TexBackend *)rc0.backend;
    VkClearColorValue cc_fb = {.float32 = {0.0f, 0.0f, 0.0f, 1.0f}};
    int rc_fb = mali_dclear_upsert(&g_mali_dclears, rc0_tb->image, rc0_tb->format, rc0_tb->format, rc0_tb->aspect, 0, 0, 64, 64,
                                   VK_SAMPLE_COUNT_1_BIT, true, &cc_fb, false, 0.0f, false, 0);
    vk_mali_rp_flush_clears_for(rc0_tb->image);
    renderer_flush();
    vk_collect_dead();
    g_vk.dyn_render = true;
    bool ok_ct_dyn_off = ok_ct_def && rc_fb == MALI_DCLEAR_OK &&
                         stat_views_created == vc_ct + 1 && stat_views_destroyed == vd_ct + 1 &&
                         last_lop[0] == VK_ATTACHMENT_LOAD_OP_CLEAR;

    // 10d: deferred clear flush-before-read (copy_texture) + 2-RT deferred clear folding.
    memset(&st, 0, sizeof st);
    st.rt.ncolor = 2; st.rt.color[0] = &rc0; st.rt.color[1] = &rc1; st.channel_mask = 0xFFu;
    st.scissor[0][2] = 64; st.scissor[0][3] = 64; st.rt_dirty = true;
    bool ok_def3 = mali_try_defer_rt_clear(0, clr_zero, 0xFu, false, 0.0f, false, 0, 0);
    TexRefRec cp_s = {.tex = (uint64_t)(uintptr_t)&rc0}, cp_d = {.tex = (uint64_t)(uintptr_t)&rc_copy_dst};
    uint32_t pass_before_copy = stat_passes;
    copy_texture(&cp_s, &cp_d, 0);
    bool ok_flush_before_copy = ok_def3 && g_mali_dclears.count == 0 && stat_passes == pass_before_copy + 1u;

    memset(&st, 0, sizeof st);
    st.rt.ncolor = 2; st.rt.color[0] = &rc0; st.rt.color[1] = &rc1; st.channel_mask = 0xFFu;
    st.scissor[0][2] = 64; st.scissor[0][3] = 64; st.rt_dirty = true;
    bool ok_mrt0 = mali_try_defer_rt_clear(0, clr_zero, 0xFu, false, 0.0f, false, 0, 0);
    bool ok_mrt1 = mali_try_defer_rt_clear(1, clr_zero, 0xFu, false, 0.0f, false, 0, 0);
    uint32_t pass_before_mrt = stat_passes;
    begin_pass();
    bool ok_mrt_fold = ok_mrt0 && ok_mrt1 && g_mali_dclears.count == 0 && stat_passes == pass_before_mrt + 1u &&
                       last_lop[0] == VK_ATTACHMENT_LOAD_OP_CLEAR && last_lop[1] == VK_ATTACHMENT_LOAD_OP_CLEAR &&
                       (pass_written & 3u) == 3u;
    vk_end_pass();
    renderer_flush();

    backend_texture_destroyed(&rd);
    backend_texture_destroyed(&rc_copy_dst);
    backend_texture_destroyed(&rc2);
    backend_texture_destroyed(&rc1);
    backend_texture_destroyed(&rc0);
    g_vk.mali_rp_merge_opt = sv_mrg;
    g_vk.mali_rp_store_opt = sv_sto;
    g_vk.dyn_render = sv_dyn;
    g_vk.props.vendorID = sv_vid;
    g_settings.inplace_reads = sv_ip;
    g_cur_rec = NULL;
    vk_exec_reset();

    bool ok_mali_rp_all = ok_noop_copy_store && ok_cap_store && ok_dup_step0_store && ok_dup_step1_break &&
                          got_none_c1_s9 && ok_depth_clr_no_restart && ok_clear_restart_c1 &&
                          ok_depth_no_overlap && ok_stencil_mask_sep && ok_draw_restart_s9 && ok_clear_restart_s9 &&
                          ok_folded_fb && ok_ds_fold_pw && ok_temp_view && ok_fence_pending &&
                          ok_ds_partial && ok_ct_dyn_off && ok_flush_before_copy && ok_mrt_fold;
    if (!ok_mali_rp_all)
        printf("  mali_rp fail: noop=%d cap=%d dup0=%d dup1=%d none=%d dclrn=%d clrc1=%d dno=%d sten=%d drws=%d clrs9=%d fb=%d dspw=%d tmpv=%d fnc=%d dsp=%d ctdyn=%d fbcpy=%d mrt=%d\n",
               ok_noop_copy_store, ok_cap_store, ok_dup_step0_store, ok_dup_step1_break,
               got_none_c1_s9, ok_depth_clr_no_restart, ok_clear_restart_c1,
               ok_depth_no_overlap, ok_stencil_mask_sep, ok_draw_restart_s9, ok_clear_restart_s9,
               ok_folded_fb, ok_ds_fold_pw, ok_temp_view, ok_fence_pending,
               ok_ds_partial, ok_ct_dyn_off, ok_flush_before_copy, ok_mrt_fold);
    check("mali_rp integration: look-ahead dup/copy/cap guards, STORE_OP_NONE restarts, folded pass_written feedback, temp-view materialize, and fence seq", ok_mali_rp_all);
    }
#endif

    {
        // S2.3: CSF narrow pass-entry barriers, lookahead pre-rasterization/indirect/CALL fail-closed,
        // s->upload barrier non-interference, and multi-RT wb_queue_batch coalescing + submit host barrier.
        bool sv_nb = g_vk.mali_narrow_barriers;
        bool sv_rp_sto = g_vk.mali_rp_store_opt;
        g_vk.mali_narrow_barriers = true;
        g_vk.mali_rp_store_opt = false;
        vk_exec_reset();

        NvnTexture wb0 = make_tex(0x2a, 64, 64, 0x40, 0x1111);
        NvnTexture wb1 = make_tex(0x2a, 64, 64, 0x40, 0x2222);
        NvnTexture wb2 = make_tex(0x2a, 64, 64, 0x40, 0x3333);
        renderer_mark_gpu_owned(&wb0);
        renderer_mark_gpu_owned(&wb1);
        renderer_mark_gpu_owned(&wb2);

        NvnProgram np_clean = {.stage_mask = 3, .stages = {{.code_addr = 0xA00100ull}, {.code_addr = 0xB00100ull}}};
        NvnProgram np_vstex = {.stage_mask = 3, .stages = {{.code_addr = 0xA00200ull}, {.code_addr = 0xB00200ull}}};
        NvnProgram np_tess  = {.stage_mask = 7, .stages = {{.code_addr = 0xA00100ull}, {.code_addr = 0xB00100ull}}};
        mali_vs_meta_put(0xA00100ull, false);
        mali_vs_meta_put(0xA00200ull, true);

        CmdRec seq_clean[3] = {
            {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_clean}},
            {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
            {.op = CMD_END, .size = sizeof(CmdRec)},
        };
        CmdRec seq_vstex[3] = {
            {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_vstex}},
            {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
            {.op = CMD_END, .size = sizeof(CmdRec)},
        };
        CmdRec seq_ind[2] = {
            {.op = CMD_DRAW_ARRAYS_INDIRECT, .size = sizeof(CmdRec)},
            {.op = CMD_END, .size = sizeof(CmdRec)},
        };
        CmdRec seq_call[2] = {
            {.op = CMD_CALL, .size = sizeof(CmdRec), .x = {1}},
            {.op = CMD_END, .size = sizeof(CmdRec)},
        };
        CmdRec seq_tess[3] = {
            {.op = CMD_BIND_PROGRAM, .size = sizeof(CmdRec), .x = {(uint64_t)(uintptr_t)&np_tess}},
            {.op = CMD_DRAW_ARRAYS, .size = sizeof(CmdRec)},
            {.op = CMD_END, .size = sizeof(CmdRec)},
        };

        // 1. Initial pass gets FULL, writes 3 WB targets -> wb_queue_batch emits 1 pre-copy + 0 host barriers yet!
        memset(&st.rt, 0, sizeof st.rt);
        st.rt.ncolor = 3;
        st.rt.color[0] = &wb0; st.rt.color[1] = &wb1; st.rt.color[2] = &wb2;
        st.rt_dirty = true;
        st.program = &np_clean;
        g_cur_rec = &seq_clean[1];
        stat_bar = 0;
        begin_pass();
        bool ok_p0_full = (stat_bar == 1);
        sim_draw_rows(0, 1, 0x1234);
        int b_pre_end = stat_bar;
        vk_end_pass();
        // 3 WBs in one batch -> ONLY 1 pre-copy barrier, 0 host barriers pending until submit!
        bool ok_wb_batch = (stat_bar - b_pre_end == 1) && wb_host_barrier_pending;

        // vk_full_barrier(vk_upload_cmd()) must NOT clear g_mali_bar pending hazards!
        vk_full_barrier(vk_upload_cmd());
        bool ok_upload_iso = (g_mali_bar.frag_producers != 0) && g_mali_bar.unseen_by_nonfrag;

        // 2. Clean pass (no VS tex/tess) gets NARROW fragment barrier (`ALL_COMMANDS` absent, `FRAGMENT_SHADER` present).
        st.rt.ncolor = 1; st.rt.color[0] = &wb0; st.rt.color[1] = NULL; st.rt.color[2] = NULL;
        st.rt_dirty = true;
        g_cur_rec = &seq_clean[0];
        MockCb *mcb = find_cb(vk_cmd());
        int nops0 = mcb->nops;
        begin_pass();
        MockOp *bar_n = (mcb->nops > nops0) ? &mcb->ops[nops0] : NULL;
        bool ok_narrow = bar_n && bar_n->op == MOP_BAR && bar_n->has_mem &&
                         !(bar_n->mds & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) &&
                         !(bar_n->mds & VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT) &&
                         (bar_n->mds & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) &&
                         g_mali_bar.unseen_by_nonfrag;
        // 3rd pass without intervening RT write -> ELIDED (0 barriers emitted)!
        // Test via clearing frag_producers & not marking unseen; Wait: vk_end_pass marks MALI_PROD_COLOR_DS.
        vk_end_pass();

        // 3. After wb0 written, next pass with VS texture / indirect / CMD_CALL / tessellation MUST fail-closed to FULL!
        bool ok_fb_vs = false, ok_fb_ind = false, ok_fb_call = false, ok_fb_tess = false;
        CmdRec *fail_seqs[4] = {&seq_vstex[0], &seq_ind[0], &seq_call[0], &seq_tess[0]};
        bool *fail_ok[4] = {&ok_fb_vs, &ok_fb_ind, &ok_fb_call, &ok_fb_tess};
        for (int fi_ = 0; fi_ < 4; fi_++) {
            st.rt_dirty = true;
            st.program = &np_clean;
            g_cur_rec = fail_seqs[fi_];
            int ops_before = find_cb(vk_cmd())->nops;
            begin_pass();
            MockOp *op_f = &find_cb(vk_cmd())->ops[ops_before];
            *fail_ok[fi_] = op_f->op == MOP_BAR && op_f->has_mem &&
                            (op_f->mds & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) != 0;
            sim_draw_rows(0, 1, 0x1234);
            vk_end_pass();
            wb_host_barrier_pending = false;
        }

        // 4. Test elided pass (after full barrier with no new writes between passes) & submit host barrier.
        vk_full_barrier(vk_cmd());
        g_cur_rec = &seq_clean[0];
        st.rt_dirty = true;
        int b_el = stat_bar;
        begin_pass();
        bool ok_elided = (stat_bar == b_el);
        sim_draw_rows(0, 1, 0x5555);
        vk_end_pass();
        int main_b0 = stat_bar - stat_up_bar;
        renderer_submit();
        bool ok_host_sub = wb_host_barrier_pending == false && ((stat_bar - stat_up_bar) == main_b0 + 1);

        g_cur_rec = NULL;
        g_vk.mali_narrow_barriers = sv_nb;
        g_vk.mali_rp_store_opt = sv_rp_sto;
        vk_exec_reset();
        bool ok_s23_all = ok_p0_full && ok_wb_batch && ok_upload_iso && ok_narrow &&
                          ok_fb_vs && ok_fb_ind && ok_fb_call && ok_fb_tess && ok_elided && ok_host_sub;
        if (!ok_s23_all) {
            printf("  S2.3 fail: p0=%d wb_batch=%d up_iso=%d narrow=%d vs=%d ind=%d call=%d tess=%d elided=%d host_sub=%d (stat_bar=%d)\n",
                   ok_p0_full, ok_wb_batch, ok_upload_iso, ok_narrow,
                   ok_fb_vs, ok_fb_ind, ok_fb_call, ok_fb_tess, ok_elided, ok_host_sub, stat_bar);
        }
        check("S2.3 CSF narrow pass barriers, pre-rasterization/indirect/CALL fail-closed, upload isolation, and wb_queue coalescing",
              ok_s23_all);
    }

    check("Vulkan mock synchronization validator recorded 0 hazards", !mock_hazards);
    printf("test_rt_load_upload: %s (%d failure(s))\n", failures ? "FAILED" : "all passed", failures);
    return failures != 0;
}
