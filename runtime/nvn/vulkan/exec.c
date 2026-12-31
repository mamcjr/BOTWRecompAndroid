// Executes recorded NVN command lists with Vulkan (port of renderer.m; same structure, same behaviour).
#include <SDL3/SDL_cpuinfo.h>
#ifdef __ANDROID__
#include <malloc.h>
#endif
#include <SDL3/SDL_timer.h>
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdatomic.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#ifdef __ANDROID__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/mman.h>
#endif

#include "../../benchmark_perf.h"
#include "job_queue.h"
#include "../../hle.h"
#include "../../kernel.h"
#include "shaders.h"
#include "glsl_input_att.h"
#include "panvk_cs_hangs.h"
#include "shader_meta_cache.h"
#include "copy_layout.h"
#include "local_read.h"
#include "mali_barriers.h"
#ifdef __ANDROID__
#include "mali_rp_opt.h"
#include "vk_compile_lock.h"
#include "shader_pack.h"
#include "pipe_manifest.h"
#include "romfs_precompile.h"
#endif
#include "vk.h"
#include "s2nfg.h"
#include "s2nsr.h"
#include "gp_attachments.h"
#ifdef __ANDROID__
#include "bc_astc_policy.h"
#endif
#define CBWIN_SPAN_TYPE
typedef VkSpan CbwinSpan;
#include "cbwin_snap.h"
#if defined(__has_include)
#if __has_include("benchmark_commit.h")
#include "benchmark_commit.h"
#endif
#endif
#ifndef BENCHMARK_COMMIT
#define BENCHMARK_COMMIT "standalone"
#endif
#ifndef MW_TRANSLATOR_ID
#define MW_TRANSLATOR_ID "unknown"
#endif
#define MW_META_BUILD_ID MW_TRANSLATOR_ID  // (not the commit: every update would translate every shader again)
#include "buffer_copy.h"
#ifdef __ANDROID__
#include "device_compat.h"
#endif
#include "timing_trace.h"
#include "object_cache.h"
#include "gfast_win.h"
#include "dyn_vi.h"
#include "effects.h"
#include "warm_cache_fastpath.h"
#ifdef __ANDROID__
#include "device_compat.h"
#endif
#include "../renderer.h"
#include "../../settings.h"
#include "../../paths.h"

// LARECOMP_AB (vk_ab, below): AB() costs no call while it is not set - it is asked per constant buffer and per pass
static int ab_n = -1;  // (LARECOMP_AB's frame count; 0: no A/B)
int vk_ab(const char *what);
#define AB(what) (ab_n == 0 ? -1 : vk_ab(what))
static uint64_t hash_words(uint64_t h, const void *p, size_t n);
static uint64_t pw_hash_words(uint64_t h, const void *p, size_t n);
static uint64_t prog_cache_key_hash(uint64_t vs_code, uint64_t fs_code, const ShaderKey *vkey, const ShaderKey *fkey);

static uint64_t stat_draws, stat_skipped, stat_passes, stat_dispatches, stat_wait_ns, stat_flushes, stat_feedback_copies;
static uint64_t stat_dchained;  // (dispatches with no barrier before them: dchain)
static uint64_t stat_feedback_reads;  // (attachments sampled as they are: only read, resolve_feedback)
static uint64_t stat_inplace_breaks;  // (passes ended so a draw reads a target the pass wrote: resolve_feedback)
static uint64_t stat_roaa_draws, stat_roaa_mode1_passes, stat_roaa_mode2_passes, stat_roaa_subpass_switches;
static uint64_t stat_bar_narrow, stat_bar_elided;
static uint64_t stat_upload_bytes;
static uint64_t stat_cb_bytes[2], stat_cb_n[2], stat_cb_copied, stat_cbwin;  // (LARECOMP_LOG_CBUF_BYTES: game constant buffers bound,
                                                                 // fixed [0] / dynamically indexed [1], and bytes copied)
static uint64_t stat_pipe_binds, stat_set_binds;  // (graphics draws: pipelines / descriptor sets bound)
// LARECOMP_VK_PROF=1: render-thread time per category in the fps log (exec = whole command lists, draw = draw(),
// sets = descriptor sets incl. cbuf copies, vtx = index scan + vertex copies, submit = vkQueueSubmit2)
static int prof = -1;
static uint64_t prof_dsw, prof_cbuf, prof_set_hits, prof_set_miss;  // (sets: driver writes, cbuf copies, set cache)
static uint64_t prof_exec, prof_draw, prof_sets, prof_vtx, prof_submit, prof_pre, prof_key, prof_dyn, prof_tex, prof_up, prof_gpu;
static VkQueryPool prof_qp;
static uint64_t cum_exec, cum_wait, cum_draws, cum_submits;  // (profiling) never reset: hitch log
#ifdef __ANDROID__
uint64_t vk_cum_wait_ns(void) { return cum_wait; }  // (the performance overlay: time spent waiting on the GPU)
static bool mali_tile_stats, mali_tile_split;
static bool mali_mrt_pass, mali_pass_feedback;
static struct {
    _Atomic unsigned mrt_passes, mrt_color_loads, timed_splits, mrt_splits, deferrals;
} mali_tiles;
#endif
static uint32_t prof_dirty[4];  // (LARECOMP_VK_PROF) passes restarted: in-place read, feedback copy, unbound slot, other targets
static uint32_t prof_end_line[4096];  // passes ended, by the exec.c line that ended them (0: submit / present)
uint64_t prof_views_created;  // textures.c vk_image_view cache misses
uint64_t prof_up_ns = ~0ull;  // textures.c upload checks (~0: profiling off)
uint64_t prof_up_cum;  // (the same, never reset)
#define PROF_T0() uint64_t prof_t0_ = prof ? SDL_GetTicksNS() : 0
#define PROF_ADD(v) do { if (prof) v += SDL_GetTicksNS() - prof_t0_; } while (0)
static _Atomic int stat_compiles;
static _Atomic int live_programs, live_gpipes, live_cpipes;  // (made so far: the memory mappings log, vk_live_counts)
#ifdef __ANDROID__
// Compute programs made ahead (compute_warm below): how each first dispatch found its program.
static _Atomic unsigned cw_stat_hit;   // ready at the first dispatch (made ahead)
static _Atomic unsigned cw_stat_late;  // made ahead but still being made at the first dispatch (it was skipped)
static _Atomic unsigned cw_stat_cold;  // made at the first dispatch (not ahead)
static void warm_report(const char *where);
static void cw_reset(void);
static void prewarm_report(const char *where);
#endif
static void pipe_evict(void);  // (graphics pipelines: below)
static void prog_evict(void);  // (their programs: below)
static uint32_t g_exec_s;  // seconds, updated at each submission (Prog.used_s, Pipe.used_s: no clock read per draw)

// What the process's malloc grew by during each kind of Vulkan object creation (the memory mappings log): on a Mali
// malloc kept growing ~37 MB a minute with the pipelines capped and the textures flat, its large blocks one memory
// mapping each - the app closed at Android's limit after ~35 minutes (#360 #368 #350 #316). Other threads allocate at
// the same time, so a share is noise; over a session it names the one that grows. vk_mnow / vk_mgrow_add: shaders.c,
// textures.c too.
enum { MG_MODULE, MG_GPIPE, MG_CPIPE, MG_IMAGE, MG_N };
static _Atomic long long g_mgrow[MG_N];
long long vk_mnow(void) {
#ifdef __ANDROID__
    struct mallinfo m = mallinfo();
    return (long long)m.uordblks;
#else
    return 0;
#endif
}
void vk_mgrow_add(int what, long long since) { atomic_fetch_add(&g_mgrow[what], vk_mnow() - since); }
static _Atomic uint64_t stat_skipped_building;  // (never zeroed; hle/benchmark.c) draws skipped: their pipeline is still compiling
static uint64_t op_counts[CMD_COUNT];
bool g_debug_frame;
static char stats_text[2048];
void vk_collect_dead(void);

// ================================================================== submissions
// A submission = optional upload command buffer + the main one, signalling the timeline with its number.
#ifdef __ANDROID__
#define SUBS 16  // (LARECOMP_VK_ASYNC submits a frame in chunks: more submissions in flight)
#else
#define SUBS 8
#endif
typedef struct {
    VkCommandBuffer main, upload;
    VkCommandPool cpool;  // (their own pool, reset whole when the slot is reused - begin_cb)
    bool main_begun, upload_begun, ts;  // ts: GPU timestamps written (profiling)
    uint64_t seq;
    VkDescriptorPool pools[16];
    int npools, cur_pool;
} Sub;
static Sub subs[SUBS];
static int cur_sub;
static void ss_forget(void);
static uint64_t submit_seq;  // last submitted
#ifdef __ANDROID__
// The last submission with the game's commands in it (backend_execute's), and whether some are not submitted yet.
// The game's fences (nvnQueueFenceSync) right after its submission went to the next one - the window's present,
// which waits for a window image: its waits followed the compositor (SyncWait 8-17 ms a frame) rather than its own
// GPU work, all of which is ahead of the present in the queue. LARECOMP_FENCE_PRESENT=1: as before.
static uint64_t work_seq;
static bool game_pending;
static uint64_t last_submit_ns;  // (begin_pass: LARECOMP_VK_CHUNK_US)
// LARECOMP_VK_FIRST_PART: the draws recorded since the last present, and whether a submission already went out in this
// frame (any: the first part is then no longer the one the GPU waits for)
static unsigned frame_draws;
static bool frame_part_done;
#endif
static pthread_mutex_t seq_lock = PTHREAD_MUTEX_INITIALIZER;
static bool in_pass;
static uint32_t pass_written;  // Attachments written by clears or draws in this pass (depth and stencil share bit 8).
static uint32_t pass_att_used;  // (LARECOMP_FEEDBACK_INPUT_ATT: colour targets this pass's draws read as input attachments)
static VkDescriptorBufferInfo *cs_drv_out;
static VkImageView pass_cview_vk[8];  // (the open pass's colour views as its framebuffer has them, NULL where none)
static uint64_t stat_inplace_bars, stat_inplace_atts;
static bool inplace_bar_due, inplace_att_due;
static uint32_t pass_dup_null;  // (color slots left unbound: their image is bound in another slot - begin_pass)
static VkImageView pass_color_view[8];  // (live views bound in current pass, NULL if unbound / dropped duplicate)
static NvnTexture *pass_color_tex[8];   // (guest textures backing each color slot in current pass)
static uint32_t pass_att_w[8], pass_att_h[8];
static uint8_t pass_roaa_mode, pass_subpass;
static MaliBarrierTracker g_mali_bar = {0, true, true};
static bool pass_had_nonfrag_store;
static bool wb_host_barrier_pending;
typedef struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; } TexRefRec;
static const void *g_cur_rec;   // (exec_list: the record being run)
static struct { const void *rec; uint32_t aspects; } lclear[16];  // (clears the pass's load operations did: begin_pass)
static int nlclear;
static int naliases;

// The last submission the GPU finished. With the waiter thread (seq_thread_on, below) it is read from what that
// thread saw; else asked of the driver, at most every LARECOMP_SEQ_CACHE_US (default 0: every time) - the value in
// between is the last one read: it only grows, and a lower one only makes a caller free or reuse a little later.
// Turnip on KGSL (Galaxy Tab A9+, Adreno 619, v26.0.0 R8) emulates the timeline with a binary sync per submission,
// and reading its value waits in the kernel: asked at every submission (vk_collect_dead, the ring, the caches), it
// was 73% of the render thread's time there (2026-11-13).
static _Atomic uint64_t done_cached, done_asked;  // (vk_completed_seq's last answer, and when it asked)
static void done_note(uint64_t v) {
    uint64_t c = atomic_load_explicit(&done_cached, memory_order_relaxed);
    while (v > c && !atomic_compare_exchange_weak(&done_cached, &c, v)) {}
}
// A thread of its own waits on the GPU, submission after submission, and keeps done_cached: what the GPU finished is
// then read without asking the driver. On Turnip over KGSL (Galaxy Tab A9+) reading the timeline's value waited in
// the kernel until the GPU had finished what was submitted - the render thread stopped after every submission until
// the GPU caught up, so the two never worked at the same time (half of its time; 2026-11-13). Default: on with Turnip
// (any phone: its timeline is emulated over KGSL), on low RAM (exec.c vk_low_ram) and on Mali (device.c
// vk_driver_is_mali: the same stall there, below); LARECOMP_SEQ_THREAD=1 / 0.
// It waits on a fence per submission (SEQ_FENCES of them, reused in turn), not on the timeline: Mesa emulates the
// timeline there (vk_sync_timeline) behind one mutex, and its waits held it - every vkQueueSubmit2 (which signals the
// timeline) stopped on that mutex until the GPU had finished, ~13% of the render thread's time and ~15 ms of an idle
// GPU inside each world frame (simpleperf --trace-offcpu, 2026-11-14). The others' waits (vk_wait_seq) go by what it
// found (done_cv), so no thread but the submitting one touches the timeline. LARECOMP_SEQ_FENCES=0: the timeline, as
// before.
// Mali (ARM's own driver, not Mesa): the timeline is the driver's, but reading its value blocks in the kernel until
// the GPU has caught up with everything submitted - the same stall the Turnip-on-KGSL case above was made for, and
// the waiter thread with its per-submission fences is the same fix. Without it, on a Helio G95's Mali-G76 (Redmi Note
// 9 Pro, 8 GB) every read of vk_completed_seq - vk_collect_dead, the ring, the caches, once a submission or more -
// stopped the render thread until the GPU finished: the render thread spent half of each world frame waiting
// (simpleperf --trace-offcpu, 2026-11-15), where it is a few percent on Turnip with the fences. On with the fences:
// nothing else reads the timeline, so it isn't signalled (LARECOMP_SEQ_NO_TIMELINE, above), and the others' waits go
// by what the waiter saw.
#define SEQ_FENCES 64
static int seq_thread = -1;
static bool seq_thread_broken, seq_fences_on;
static VkFence seq_fence[SEQ_FENCES];
static pthread_mutex_t sw_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sw_cv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t done_cv = PTHREAD_COND_INITIALIZER;  // (sw_m: done_cached grew, or the thread broke)
static _Atomic uint64_t sw_submitted;
static void *seq_waiter(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&sw_m);
        uint64_t done;
        while ((done = atomic_load(&done_cached)) >= atomic_load(&sw_submitted)) pthread_cond_wait(&sw_cv, &sw_m);
        pthread_mutex_unlock(&sw_m);
        uint64_t want = done + 1;
        VkResult r;
        if (seq_fences_on) r = vkWaitForFences(g_vk.dev, 1, &seq_fence[want % SEQ_FENCES], VK_TRUE, 1000000000ull);
        else {
            VkSemaphoreWaitInfo wi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                                      .pSemaphores = &g_vk.timeline, .pValues = &want};
            r = vkWaitSemaphores(g_vk.dev, &wi, 1000000000ull);
        }
        if (r == VK_SUCCESS) {
            pthread_mutex_lock(&sw_m);
            done_note(want);
            pthread_cond_broadcast(&done_cv);
            pthread_mutex_unlock(&sw_m);
        } else if (r != VK_TIMEOUT) {  // (device lost: the callers' own waits report it)
            pthread_mutex_lock(&sw_m);
            seq_thread_broken = true;
            pthread_cond_broadcast(&done_cv);
            pthread_mutex_unlock(&sw_m);
            return NULL;
        }
    }
}
static bool seq_thread_on(void) {
    if (seq_thread < 0) {
        extern bool vk_low_ram(void);
        const char *e = getenv("LARECOMP_SEQ_THREAD");
        extern bool vk_driver_is_turnip(void);  // (device.c: Mesa's emulated timeline, KGSL - every Turnip phone)
        extern bool vk_driver_is_mali(void);    // (device.c: its timeline value read blocks in the kernel - same stall)
        seq_thread = e ? atoi(e) != 0 : vk_low_ram() || vk_driver_is_turnip() || vk_driver_is_mali();
        if (seq_thread) {
            const char *f = getenv("LARECOMP_SEQ_FENCES");
            seq_fences_on = !f || atoi(f) != 0;
            VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            for (int i = 0; i < SEQ_FENCES && seq_fences_on; i++)
                if (vkCreateFence(g_vk.dev, &fi, NULL, &seq_fence[i]) != VK_SUCCESS) seq_fences_on = false;
            pthread_t th;
            if (pthread_create(&th, NULL, seq_waiter, NULL)) seq_thread = 0;
            else pthread_detach(th);
            LOG("[vk] GPU progress: %s\n", !seq_thread ? "asked of the driver"
                                           : seq_fences_on ? "a thread of its own waits on a fence per submission"
                                                           : "a thread of its own waits on the timeline");
        }
    }
    return seq_thread && !seq_thread_broken;
}
static void seq_submitted(uint64_t s) {
    if (!seq_thread_on()) return;
    pthread_mutex_lock(&sw_m);
    atomic_store(&sw_submitted, s);
    pthread_cond_signal(&sw_cv);
    pthread_mutex_unlock(&sw_m);
}
// The waiter thread has seen submission seq finish (false: it broke - device lost - or 10 s went by)
static bool seq_wait_done(uint64_t seq) {
#ifdef __ANDROID__
    WdMark wm = vk_wd_enter(WD_R_SEQ_WAIT, seq);  // (freeze watchdog)
#endif
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 10;
    pthread_mutex_lock(&sw_m);
    int r = 0;
    while (atomic_load(&done_cached) < seq && !seq_thread_broken && r != ETIMEDOUT) r = pthread_cond_timedwait(&done_cv, &sw_m, &until);
    bool ok = atomic_load(&done_cached) >= seq;
    pthread_mutex_unlock(&sw_m);
#ifdef __ANDROID__
    vk_wd_leave(wm);
#endif
    return ok;
}
// The fence for submission seq, unsignalled: its slot's last user (seq - SEQ_FENCES) finished first
static VkFence seq_fence_for(uint64_t seq) {
    if (!seq_thread_on() || !seq_fences_on) return VK_NULL_HANDLE;
    if (seq > SEQ_FENCES && !seq_wait_done(seq - SEQ_FENCES)) return VK_NULL_HANDLE;
    VkFence f = seq_fence[seq % SEQ_FENCES];
    vkResetFences(g_vk.dev, 1, &f);
    return f;
}

uint64_t vk_completed_seq(void) {
    if (seq_thread_on()) return atomic_load_explicit(&done_cached, memory_order_acquire);
    static int64_t every = -1;
    if (every < 0) {
        const char *e = getenv("LARECOMP_SEQ_CACHE_US");
        every = (e ? atoll(e) : 0) * 1000;
    }
    uint64_t now = 0;
    if (every) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        uint64_t at = atomic_load_explicit(&done_asked, memory_order_relaxed);
        if (at && now - at < (uint64_t)every) return atomic_load_explicit(&done_cached, memory_order_acquire);
    }
    uint64_t v = 0;
    vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v);
    if (every) {
        done_note(v);
        atomic_store_explicit(&done_asked, now, memory_order_relaxed);
        uint64_t c = atomic_load_explicit(&done_cached, memory_order_acquire);
        if (v < c) v = c;
    }
    return v;
}

// A helper thread's wait for submission seq (s2nsr.c), at most 200 ms: false when it isn't done yet. Unlike vk_wait_seq it
// resolves nothing and counts nothing, those being the render thread's. By the waiter thread where that one is on: the
// timeline isn't signalled there (LARECOMP_SEQ_NO_TIMELINE), a wait on it would never end
bool vk_seq_wait_helper(uint64_t seq) {
    if (seq_thread_on()) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 200000000;
        if (until.tv_nsec >= 1000000000) until.tv_nsec -= 1000000000, until.tv_sec++;
        pthread_mutex_lock(&sw_m);
        int r = 0;
        while (atomic_load(&done_cached) < seq && !seq_thread_broken && r != ETIMEDOUT) r = pthread_cond_timedwait(&done_cv, &sw_m, &until);
        bool ok = atomic_load(&done_cached) >= seq;
        pthread_mutex_unlock(&sw_m);
        return ok;
    }
    VkSemaphoreWaitInfo wi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &g_vk.timeline,
                              .pValues = &seq};
    return vkWaitSemaphores(g_vk.dev, &wi, 200000000ull) == VK_SUCCESS;
}

// (LARECOMP_VK_PROF) waits on the GPU by cause: the caller names it in wait_why just before waiting
static __thread const char *wait_why;
static struct { const char *why; uint64_t ns, n; } wait_tab[12];
static pthread_mutex_t wait_tab_lock = PTHREAD_MUTEX_INITIALIZER;
static void wait_account(uint64_t ns) {
    const char *why = wait_why ? wait_why : "other";
    wait_why = NULL;
    pthread_mutex_lock(&wait_tab_lock);
    for (int i = 0; i < 12; i++)
        if (!wait_tab[i].why || wait_tab[i].why == why) { wait_tab[i].why = why; wait_tab[i].ns += ns; wait_tab[i].n++; break; }
    pthread_mutex_unlock(&wait_tab_lock);
}

static void cq_resolve_done(uint64_t done);
static void wb_apply(uint64_t done);

#ifdef __ANDROID__
static _Atomic bool gcopy_mode;   // (no heap import: global memory copied by the CPU, gcopy_prepare)
#ifdef __ANDROID__
static bool gwin_mode;    // (heap placed, larger than a storage buffer reaches: draws get a window of it, gwin_prepare)
#endif
static VkSpan gc_span;    // this draw's / dispatch's copy, gc_size bytes (0: none)
static uint64_t gc_size;
static void gcopy_retire(uint64_t done);
static void ga_flush_dirty(void);
static void ga_invalidate(const void *p, uint64_t len);
#endif

void vk_wait_seq(uint64_t seq) {
    if (!seq) { wait_why = NULL; return; }
#ifdef __ANDROID__
    WdMark wd_mark = vk_wd_enter(WD_GPU_WAIT, seq);  // (freeze watchdog)
#endif
    VkSemaphoreWaitInfo wi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &g_vk.timeline,
                              .pValues = &seq};
    uint64_t t0 = SDL_GetTicksNS();
    bool already_done = seq_thread_on() && atomic_load(&done_cached) >= seq;
    VkResult r = already_done ? VK_SUCCESS  // (finished already: no driver call)
                 : seq_thread_on() && seq_fences_on ? (seq_wait_done(seq) ? VK_SUCCESS  // (the waiter thread's word)
                                                       : seq_thread_broken ? VK_ERROR_DEVICE_LOST : VK_TIMEOUT)
                 : vkWaitSemaphores(g_vk.dev, &wi, 10ull * 1000000000ull);
#ifdef __ANDROID__
    vk_wd_leave(wd_mark);
#endif
    uint64_t elapsed = SDL_GetTicksNS() - t0;
    if (bench_on() && !already_done) bench_record(BP_GPU_WAIT_NS, elapsed);
    stat_wait_ns += elapsed;
    cum_wait += SDL_GetTicksNS() - t0;
    wait_account(SDL_GetTicksNS() - t0);
#ifdef __ANDROID__
    if (vk_timing_trace_on()) vk_timing_trace_wait(VK_TIMING_TIMELINE, SDL_GetTicksNS() - t0);
#endif
    if (r == VK_TIMEOUT) LOG("[vk] GPU did not finish submission %llu within 10 s\n", (unsigned long long)seq);
    else if (r == VK_SUCCESS) done_note(seq), cq_resolve_done(seq);  // (the game reads its timing counters after waiting)
#ifdef __ANDROID__
    if (r == VK_SUCCESS) gcopy_retire(seq);
#endif
    else {
        extern void vk_devlost_dump(void);
        vk_devlost_dump();
        vk_device_fault_report();
        // (a timeout is no lost device: the driver still answers, one submission doesn't end - PowerVR BXM, #796)
        if (r == VK_TIMEOUT) FATAL("the GPU did not finish submission %llu within 10 s (last submitted: %llu)\n", (unsigned long long)seq,
                                   (unsigned long long)submit_seq);
        FATAL("vkWaitSemaphores: %d (device lost)\n", r);
    }
}

uint64_t vk_pending_seq(void) { return submit_seq + 1; }
#ifdef __ANDROID__
// The freeze watchdog's look at the GPU's numbers: plain reads, no lock (the render thread may be stuck holding
// seq_lock). submit_age_ns: since the last submission was made.
void vk_wd_gpu_info(uint64_t *submitted, uint64_t *done, uint64_t *submit_age_ns, bool *waiter) {
    *submitted = __atomic_load_n(&submit_seq, __ATOMIC_RELAXED);
    *done = atomic_load_explicit(&done_cached, memory_order_relaxed);
    uint64_t t = __atomic_load_n(&last_submit_ns, __ATOMIC_RELAXED), now = SDL_GetTicksNS();
    *submit_age_ns = t && now > t ? now - t : 0;
    *waiter = seq_thread > 0 && !seq_thread_broken;
}
// What the driver says the timeline is at - asked from the watchdog's own helper thread only (it may not return);
// not with the waiter thread on fences: that signals no timeline, and on Turnip the read waits in the kernel.
uint64_t vk_wd_timeline_value(void) {
    uint64_t v = 0;
    if (seq_thread > 0 && seq_fences_on) return 0;
    vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v);
    return v;
}
#endif
// The submission holding the last draw or dispatch that stores to global memory - the game's own memory on the GPU
// (vk_heap_place): what the CPU may read after a fence (nvnSyncWait's sync lag waits for it). Render thread writes.
static _Atomic uint64_t g_gmem_store_seq;
uint64_t vk_last_gmem_store_seq(void) { return atomic_load(&g_gmem_store_seq); }
static void note_gmem_store(int stage);  // (below: it reads the bound storage buffers)

// ---- the game's GPU timing counters (nvnCommandBufferReportCounter, two per frame)
// The game times its GPU work with these and drops to 30 fps when frames look slow. They used to get the host clock
// at translation time, so our command translation counted as GPU time: busy scenes (outdoors, ~400 draws) looked slow
// and the game locked itself at 30 even on fast GPUs, at any resolution. Now each counter also records a GPU
// timestamp at its place in the command stream; once that submission is done (the game waits on its fence before
// reading - on the Switch the GPU writes them too) the GPU time replaces the provisional host value, in the host
// clock's terms (offset calibrated at each resolve: a timestamp can't be later than the moment its submission is seen
// done). LARECOMP_VK_COUNTER=cpu: host clock only; =frozen: one value per presented frame (test); =legacy: the host
// clock in ns instead of GPU ticks, as before (test: reproduces the locked 30).
#define CQ_MAX 64
#ifdef __ANDROID__
// (Android) The game's pair of counters spans several of our submissions, and the GPU idles between them while the
// CPU translates the next: that idle counted as GPU time (copy mode outdoors: ~15 ms a pair, the game's 30 fps
// mode). So each submission's start and end are timestamped too (queries CQ_MAX, CQ_MAX + 1), and a pair's end
// counter gets its start's value plus the GPU's busy time in between - the time the Switch's GPU would show. Our
// own slowness is the pacer's business (vk_pace_frame: busy time per presented frame). LARECOMP_COUNTER_IDLE=1: as
// before.
#define CQ_QUERIES (CQ_MAX + 2)
static _Atomic uint64_t gpu_busy_total;  // (GPU ns working, all submissions so far: ADPF's GPU time per frame)
static double g_pace_gpu_ms;  // (the last presented frame's GPU busy time: LARECOMP_LOG_PACE)
#else
#define CQ_QUERIES CQ_MAX
#endif
typedef struct {
    VkQueryPool pool; uint32_t n; uint64_t seq; uint64_t *out[CQ_MAX]; bool ts;
#ifdef __ANDROID__
    uint64_t frame[CQ_MAX], host_ns[CQ_MAX];  // opt-in diagnostics: identity at command execution, not query resolution
    bool presentation;
#endif
} CounterQ;
static CounterQ cq[SUBS];
static pthread_mutex_t cq_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t cq_offset;  // host ns - GPU ns (the smallest seen)
// Counter timestamps are in the Switch GPU's ticks (614.4 MHz): the game converts the difference to ns itself
// (x 625 / 384). Writing ns made every GPU time look 1.63x as long.
static uint64_t ns_to_gpu_ticks(uint64_t ns) { return (uint64_t)((unsigned __int128)ns * 384 / 625); }
static bool cq_calibrated;

#ifdef __ANDROID__
// ---- LARECOMP_FRAME_TIMELINE=<frame>: four frames from that one, every step in time order - the game's lists, fences,
// waits and presents, the render thread's translation and submissions, the GPU's start and end of each submission (its
// clock moved onto the CPU's: cq_offset) - in ms from the first. Where a frame's time goes between the three.
uint64_t renderer_present_count(void);
typedef struct { int64_t t; const char *what; uint64_t a, b; } TlEv;
static TlEv tl_ev[8192];
static int tl_n;
static long tl_from = -2;
static pthread_mutex_t tl_lock = PTHREAD_MUTEX_INITIALIZER;
static int tl_cmp(const void *x, const void *y) {
    const TlEv *p = x, *q = y;
    return p->t < q->t ? -1 : p->t > q->t;
}
static void tl_add(int64_t t, const char *what, uint64_t a, uint64_t b) {
    if (tl_from == -2) tl_from = getenv("LARECOMP_FRAME_TIMELINE") ? atol(getenv("LARECOMP_FRAME_TIMELINE")) : -1;
    if (tl_from < 0) return;
    uint64_t f = renderer_present_count();
    if ((long)f < tl_from) return;
    pthread_mutex_lock(&tl_lock);
    if ((long)f >= tl_from + 6 && tl_n) {  // (two frames' margin for the GPU's late timestamps)
        qsort(tl_ev, tl_n, sizeof *tl_ev, tl_cmp);
        LOG("[timeline] frames %ld-%ld, %d events (ms from the first)\n", tl_from, tl_from + 3, tl_n);
        for (int i = 0; i < tl_n; i++)
            LOG("[timeline] %8.3f %s %llu %llu\n", (tl_ev[i].t - tl_ev[0].t) / 1e6, tl_ev[i].what,
                (unsigned long long)tl_ev[i].a, (unsigned long long)tl_ev[i].b);
        tl_n = 0;
        tl_from = -1;
    } else if ((long)f < tl_from + 4 && tl_n < 8192) {
        tl_ev[tl_n++] = (TlEv){t, what, a, b};
    }
    pthread_mutex_unlock(&tl_lock);
}
void vk_tl(const char *what, uint64_t a, uint64_t b) { tl_add((int64_t)plat_now_ns(), what, a, b); }
#endif
static int counter_mode = -1;  // 0 cpu, 1 frozen, 2 gpu
static uint64_t stat_counters_gpu;

static int vk_counter_mode(void) {
    if (counter_mode < 0) {
        const char *e = getenv("LARECOMP_VK_COUNTER");
        counter_mode = e && !strcmp(e, "cpu") ? 0 : e && !strcmp(e, "frozen") ? 1 : e && !strcmp(e, "legacy") ? 3 : 2;
        if (counter_mode == 2 && !g_vk.props.limits.timestampComputeAndGraphics) counter_mode = 0;
    }
    return counter_mode;
}

// ---- frame pacing: the game's own 30 fps mode when we can't hold 60
// The game advances its world one fixed step per frame in its 60 fps mode, and two steps per frame in its 30 fps mode
// (measured: Link walks twice as far per frame there) - so a 60-mode frame that takes 20 ms plays in slow motion, while
// the 30 mode plays at full speed. The game picks its mode from these counters (GPU time per frame), as on the Switch;
// but our frames can be slow for reasons its GPU time doesn't show (command translation, a slower CPU). So each
// presented frame's busy time is measured (present to present, minus the time the presenting thread was blocked in
// kernel waits and sleeps: idle - the game waits for vsync through its own threads); when
// frames don't fit 60 (12 of the last 60 over 16.2 ms), the counters report a frame of at least PACE_SLOW_NS: the game
// takes its 30 fps mode, at full speed. Back to the real times after 2 s with headroom (busy under 13 ms on average,
// at most 2 of the last 60 frames over). The game itself also tries 60 again now and then.
// LARECOMP_PACE=0: off.
#define PACE_SLOW_NS 20000000ull
extern __thread uint64_t g_blocked_ns;  // kernel.c: this thread's time blocked in waits / sleeps
// Written by the game's presenting thread, read while resolving GPU counters on the render thread.
static _Atomic bool pace_slow;
static uint64_t stat_pace_over;
static _Atomic int pace_on = -1;

// A frame's work in ms (the longest of the game's thread, the render thread and the GPU; smoothed), -1 unknown
static double g_work_ms;
double vk_frame_work_ms(void) { return g_work_ms > 0 ? g_work_ms : -1; }

// The last presented frame's GPU busy time in ms, -1 unknown (Video > Internal resolution > Dynamic: output_scale.c)
double vk_frame_gpu_ms(void) {
#ifdef __ANDROID__
    return g_pace_gpu_ms > 0 ? g_pace_gpu_ms : -1;
#else
    return -1;
#endif
}

void vk_pace_frame(void) {
    {   // (write-backs of passes the GPU has finished since: the game may read them this frame)
        uint64_t v = 0;
        if ((v = vk_completed_seq())) wb_apply(v);
    }
    if (pace_on < 0) { const char *e = getenv("LARECOMP_PACE"); pace_on = !e || atoi(e) != 0; }
    static uint64_t last, last_wait;
    static uint8_t over[60];
    static int idx, nover, calm;
    static double avg;  // busy ms, moving average (~20 frames)
#ifdef __ANDROID__
    static uint64_t slow_since, probe_at, probe_wait = 10000000000ull;
    static int last_mode = -1, last_resolution = -1;
    // A failed trial describes the old workload. Reconsider Auto immediately when the user changes resolution
    // or returns from a fixed FPS mode; otherwise its old exponential backoff can keep the new workload at 30
    // for up to 80 seconds. Keep ordinary hitches from restarting trials (and causing repeated oscillation).
    bool changed = last_mode != fps_mode_now() || last_resolution != g_settings.res_mode;
    last_mode = fps_mode_now();
    last_resolution = g_settings.res_mode;
    if (changed) {
        memset(over, 0, sizeof over);
        idx = nover = calm = 0;
        avg = 0;
        slow_since = probe_at = 0;
        probe_wait = 10000000000ull;
        pace_slow = pace_on && (fps_mode_now() == 1 || fps_mode_now() == 3);
        last = 0;  // discard the transition frame's timing, including menu time and resource reallocation
        LOG("[pace] settings changed: fresh %s pacing history\n", fps_mode_now() ? "fixed" : "auto");
    }
#endif
    uint64_t now = plat_now_ns(), w = g_blocked_ns;
    uint64_t p = now - last, wt = w - last_wait;
    bool first = !last;
    last = now, last_wait = w;
    extern bool g_benchmark;
    extern void benchmark_frame(double period, double busy, double game, double render, double gpu);
    if (g_benchmark && !first && p > 100000000ull) benchmark_frame(p / 1e6, (p > wt ? p - wt : 0) / 1e6, (p > wt ? p - wt : 0) / 1e6, -1, -1);  // (its window keeps these too)
    if (first || p > 100000000ull) return;  // (loading, a hitch: not a pace)
    double busy = (p > wt ? p - wt : 0) / 1e6;
#ifdef __ANDROID__
    // LARECOMP_VK_ASYNC: the frame is two threads' work - the game's (busy) and the render thread's (its last frame)
    extern bool vk_async_on(void);
    extern uint64_t vk_async_frame_work_ns(void);
    double render_busy = vk_async_on() ? vk_async_frame_work_ns() / 1e6 : 0;
    double game_busy = busy;
    if (render_busy > busy) busy = render_busy;
#endif
#ifdef __ANDROID__
    // (ADPF: clocks for 60 fps even in the 30 fps mode - with that mode's 33 ms as the target, a 21 ms frame looked
    // comfortable, the clocks stayed low and so did the mode)
    static int follow = -1;  // LARECOMP_ADPF_FOLLOW=1: the old target (the mode's own)
    if (follow < 0) follow = getenv("LARECOMP_ADPF_FOLLOW") != NULL;
    {   // LARECOMP_ADPF_GPU=1 (a test): the GPU's time too (API 35+), so its governor would raise its clock for 60 fps
        // as well. Accepted on the Snapdragon 8 Elite (2026-10-16) but nothing measurable changed: off by default.
        static int no_gpu = -1;
        if (no_gpu < 0) no_gpu = getenv("LARECOMP_ADPF_GPU") == NULL;
        static uint64_t last_busy;
        uint64_t total = gpu_busy_total, gpu = total - last_busy;
        last_busy = total;
        g_pace_gpu_ms = gpu / 1e6;
        // (per presented frame, against 60 fps's budget in either mode: a 30 fps frame renders one image too - its GPU
        // time is what a 60 fps frame would take, and halved it looked comfortable: the clock stayed low)
        // The render hint defaults to the established wall-time signal; CPU-only timing is opt-in.
        extern uint64_t vk_async_frame_cpu_ns(void);
        double hint_busy = game_busy;
        double render_cpu = vk_async_on() ? vk_async_frame_cpu_ns() / 1e6 : 0;
        if (render_cpu > hint_busy) hint_busy = render_cpu;
        // (Frame rate 30, fixed: no 60 fps trial to make room for - the budget is 30 fps's, so the governor stops
        // running the threads at clocks that would finish them in 13 ms of their 33. LARECOMP_AB=<n>:adpf30: the 60
        // fps budget on side B)
        // Three quarters of the frame, not all of it: the governor lowers the clocks until the work just fits its
        // target, and a phone whose frames weigh near 33 ms then went over it every few frames - each a vsync late, 50
        // ms: 17-20 fps at any quality where 0.2.6 held 30 (Mali-G925, #89; 0.2.9 brought the 33 ms budget)
        bool fixed30 = fps_mode_now() == 1 && AB("adpf30") != 1;
        uint64_t budget = fps_mode_now() == 3 ? 37500000ull  // (Frame rate 20: 20 fps's, three quarters)
                          : (follow && pace_slow) || fixed30 ? 25000000ull
                          : fps_mode_now() == 5 ? 8333333ull : 16666667ull;  // (Frame rate 120: 120 fps's)
        static double budget30 = -1;  // (LARECOMP_ADPF30_MS=<ms>, a test: the 30 fps budget instead of 25 ms)
        if (budget30 < 0) budget30 = getenv("LARECOMP_ADPF30_MS") ? atof(getenv("LARECOMP_ADPF30_MS")) : 0;
        if (budget30 > 0 && budget == 25000000ull) budget = (uint64_t)(budget30 * 1e6);
        plat_frame_work_gpu((uint64_t)(hint_busy * 1e6), no_gpu ? 0 : gpu, budget, (uint64_t)(game_busy * 1e6));
    }
#endif
#ifdef __ANDROID__
    // Per world step: the game picks its present interval frame by frame (1: one step, 60 fps; 2: two steps, 30 fps),
    // and a 2-step frame's ~19 ms counted as a 60 fps frame over its budget - the pacer forced the 30 fps mode, which
    // made the game choose more 2-step frames, which kept it forced (2026-10-16, standing still in Mabe Village: left
    // alone the game kept 60 in 96% of its frames, forced 32% were at 30). Only a 1-step frame over 16.2 ms is slow
    // motion; the average is per step. LARECOMP_PACE_PER_FRAME=1: as before.
    extern int g_present_interval;
    static int per_frame = -1;
    if (per_frame < 0) per_frame = getenv("LARECOMP_PACE_PER_FRAME") != NULL;
    int steps = per_frame || g_present_interval < 1 ? 1 : g_present_interval;
    double step_busy = busy / steps;
    avg = avg ? avg + (step_busy - avg) * 0.05 : step_busy;
#else
    avg = avg ? avg + (busy - avg) * 0.05 : busy;
#endif
#ifdef __ANDROID__
    if (g_benchmark) benchmark_frame(p / 1e6, busy, game_busy, render_busy, g_pace_gpu_ms);
    {   // (the frame's work - the game's thread, the render thread, the GPU, the longest - smoothed: framepace.c lets
        // a slow interval go once the work fits a faster one)
        double work = busy > g_pace_gpu_ms ? busy : g_pace_gpu_ms;
        g_work_ms = g_work_ms > 0 ? g_work_ms + (work - g_work_ms) * 0.1 : work;
    }
#endif
    static int log = -1;  // LARECOMP_LOG_PACE=1: each frame's period, vsync wait and busy time
    if (log < 0) log = getenv("LARECOMP_LOG_PACE") != NULL;
    if (log) {  // (with LARECOMP_VK_PROF also the frame's command translation and, of it, texture checks / uploads)
        static uint64_t le, lu;
#ifdef __ANDROID__
        extern int g_present_interval;
        extern int vk_ab(const char *what);
        LOG("[pace] period %.2f blocked %.2f busy %.2f ms exec %.2f tex %.2f interval %d slow %d game %.2f render %.2f gpu %.2f ab %d\n",
            p / 1e6, wt / 1e6, busy, (cum_exec - le) / 1e6, (prof_up_cum - lu) / 1e6, g_present_interval, pace_slow,
            game_busy, render_busy, g_pace_gpu_ms, vk_ab(NULL));
#else
        LOG("[pace] period %.2f blocked %.2f busy %.2f ms exec %.2f tex %.2f\n", p / 1e6, wt / 1e6, busy,
            (cum_exec - le) / 1e6, (prof_up_cum - lu) / 1e6);
#endif
        le = cum_exec, lu = prof_up_cum;
    }
#ifdef __ANDROID__
    // (or one that missed its vsync, whatever held it: with the render thread both halves can fit and the frame still
    // take two vsyncs - slow motion all the same)
    int o = steps == 1 && (busy > 16.2 || p > 20000000ull);
    // Low-volume diagnostics: distinguish real work from a late presentation without per-frame logcat traffic.
    // Deliberately independent of ADPF and of the decision below.
    static int trace = -1;
    if (trace < 0) { const char *e = getenv("LARECOMP_PACE_TRACE"); trace = e && atoi(e) != 0; }
    if (trace) {
        static uint64_t since;
        static int n, one, late_only, work_over, slow_n;
        static double game_sum, render_sum, period_sum, blocked_sum, busy_max;
        if (!since) since = now;
        n++; one += steps == 1; slow_n += pace_slow;
        late_only += steps == 1 && p > 20000000ull && busy <= 16.2;
        work_over += steps == 1 && busy > 16.2;
        game_sum += game_busy; render_sum += render_busy;
        period_sum += p / 1e6; blocked_sum += wt / 1e6;
        if (busy > busy_max) busy_max = busy;
        if (now - since >= 2000000000ull) {
            LOG("[pace-trace] n %d one %d late-only %d work-over %d forced30 %d period %.2f blocked %.2f game %.2f render %.2f max %.2f avg-step %.2f over %d retry %.0f\n",
                n, one, late_only, work_over, slow_n, period_sum / n, blocked_sum / n, game_sum / n,
                render_sum / n, busy_max, avg, nover, probe_wait / 1e9);
            since = now;
            n = one = late_only = work_over = slow_n = 0;
            game_sum = render_sum = period_sum = blocked_sum = busy_max = 0;
        }
    }
#else
    int o = busy > 16.2;
#endif
    stat_pace_over += o;
    nover += o - over[idx];
    over[idx] = (uint8_t)o;
    idx = (idx + 1) % 60;
    if (!pace_on) return;  // (measured and counted all the same: LARECOMP_LOG_PACE, the stats)
#ifdef __ANDROID__
    if (fps_mode_now()) {  // (Video: Frame rate 20 / 30 / 40-45 / 60 / 120) fixed: no measuring, no trials
        bool slow = fps_mode_now() == 1 || fps_mode_now() == 3;
        static int logged_fps;
        if (slow != pace_slow || fps_mode_fps() != logged_fps) LOG("[pace] frame rate set to %d fps\n", logged_fps = fps_mode_fps());
        pace_slow = slow;
        return;
    }
#endif
#ifdef __ANDROID__
    // Trials: a 30 fps frame carries more of the game's CPU work than a 60 fps one, so the headroom test below rarely
    // passes there - one hitch (a pipeline compile) kept the overworld at 30 for good. Every probe_wait seconds at
    // 30 the game's own choice comes back for a trial; frames that don't fit within 3 s bring the 30 back (each
    // failed trial doubles the wait, up to 80 s; a trial that holds resets it).
    if (pace_slow && !slow_since) slow_since = now;
    if (probe_at && now - probe_at < 1000000000ull) nover = 0, memset(over, 0, sizeof over);  // (the game switching)
    if (probe_at && !pace_slow && now - probe_at >= 3000000000ull) probe_at = 0, probe_wait = 10000000000ull;
#endif
    if (!pace_slow && nover >= 12) {
        pace_slow = true, calm = 0;
        LOG("[pace] frames don't fit 60 fps (%d of the last 60 over 16.2 ms busy): the game's 30 fps mode\n", nover);
#ifdef __ANDROID__
        if (probe_at && now - probe_at < 3000000000ull && probe_wait < 80000000000ull) probe_wait *= 2;
        probe_at = 0;
        slow_since = now;
#endif
    } else if (pace_slow) {
        // headroom: busy well under a 60 fps frame on average, hardly a frame over (single spikes are normal play)
        calm = avg < 13.0 && nover <= 2 ? calm + 1 : 0;
#ifdef __ANDROID__
        // (headroom at 30 doesn't mean 60 fits: in the overworld this went back and forth every few seconds, slow
        // motion each time - it is a trial too, so a quick failure doubles the wait, and it waits a quarter of it)
        if (calm >= 120 && now - slow_since >= probe_wait / 4) {
            pace_slow = false, nover = 0;
            memset(over, 0, sizeof over);
            probe_at = now;
            LOG("[pace] 120 frames with headroom: back to the game's own choice\n");
        }
#else
        if (calm >= 120) {
            pace_slow = false, nover = 0;
            memset(over, 0, sizeof over);
            LOG("[pace] 2 s with headroom: back to the game's own choice\n");
        }
#endif
#ifdef __ANDROID__
        else if (now - slow_since >= probe_wait) {
            pace_slow = false, nover = 0;
            memset(over, 0, sizeof over);
            probe_at = now;
            LOG("[pace] trial: the game's own choice for a while (after %.0f s at 30 fps)\n", probe_wait / 1e9);
        }
        if (!pace_slow) slow_since = 0;
#endif
    }
}

// a pair's end counter (the 16 bytes after its start) is at least PACE_SLOW_NS after it while pace_slow
#ifdef __ANDROID__
// LARECOMP_FAST_COUNTERS=1 (a test): at most PACE_FAST_NS after it otherwise, so the game always tries its 60 fps
// mode and the pacer alone brings the 30 back. In the overworld its 60 fps frames averaged 10.5 ms busy, but 4.5%
// went over 16 ms in bursts: slow motion (the game steps its world once per frame), which the game's own threshold
// (it keeps 30 there at ~13-14 ms of GPU a frame) avoids. So by default the game chooses from the real times.
#define PACE_FAST_NS 8000000ull
#endif
static uint64_t pace_end_counter(const uint64_t *start_entry, const uint64_t *entry, uint64_t value) {
    if (!start_entry || (const uint8_t *)entry - (const uint8_t *)start_entry != 16) return value;
#ifdef __ANDROID__
    static int fast = -1;
    if (fast < 0) fast = getenv("LARECOMP_FAST_COUNTERS") ? atoi(getenv("LARECOMP_FAST_COUNTERS")) : 0;
    // (Frame rate 45 as 60: the game in its 60 fps way)
    if ((!pace_slow && pace_on > 0 && (fast || fps_mode_now() == 2 || fps_mode_now() == 4 || fps_mode_now() == 5)) || fast == 2) {  // (2: with LARECOMP_PACE=0 too, a test)
        uint64_t max = start_entry[1] + ns_to_gpu_ticks(PACE_FAST_NS);
        return value > max ? max : value;
    }
#endif
    if (!pace_slow) return value;
    uint64_t min = start_entry[1] + ns_to_gpu_ticks(PACE_SLOW_NS);
    return value < min ? min : value;
}

static void cq_resolve(int i) {  // (cq_lock held) submission slot i is done: its counters get their GPU times
    CounterQ *q = &cq[i];
#ifdef __ANDROID__
    static int keep_idle = -1;
    if (keep_idle < 0) keep_idle = getenv("LARECOMP_COUNTER_IDLE") != NULL;
    static int64_t last_end = -1, idle;  // (GPU ns: the previous submission's end; the idle between submissions so far)
    if (q->ts) {
        q->ts = false;
        uint64_t se[2];
        VkResult result = vkGetQueryPoolResults(g_vk.dev, q->pool, CQ_MAX, 2, sizeof se, se, 8, VK_QUERY_RESULT_64_BIT);
        if (result == VK_SUCCESS) {
            double per = g_vk.props.limits.timestampPeriod;
            int64_t s0 = (int64_t)((double)se[0] * per), s1 = (int64_t)((double)se[1] * per);
            if (last_end >= 0 && s0 > last_end) idle += s0 - last_end;
            if (cq_calibrated) {
                tl_add(s0 + cq_offset, "gpu: start of submission", q->seq, q->presentation);
                tl_add(s1 + cq_offset, "gpu: end of submission", q->seq, q->presentation);
            }
            {   // LARECOMP_LOG_GPU_IDLE=1: the GPU's idle between submissions, every ~2 s - after a frame's present (the
                // frame boundary) and inside a frame (the render thread's next chunk late), per frame and the largest
                static int on = -1;
                static bool prev_present;
                static int64_t gi_after, gi_within, gi_max, gi_t0;
                static int gi_frames, gi_big;
                if (on < 0) on = getenv("LARECOMP_LOG_GPU_IDLE") != NULL;
                if (on && last_end >= 0) {
                    int64_t gap = s0 > last_end ? s0 - last_end : 0;
                    if (prev_present) gi_after += gap, gi_frames++;
                    else gi_within += gap;
                    if (gap > gi_max) gi_max = gap;
                    gi_big += gap > 1000000;
                    if (!gi_t0) gi_t0 = s0;
                    if (s0 - gi_t0 > 2000000000 && gi_frames) {
                        LOG("[gpu-idle] per frame: %.2f ms after the present, %.2f ms within the frame (%d frames, %d gaps "
                            "over 1 ms, largest %.2f ms)\n", gi_after / 1e6 / gi_frames, gi_within / 1e6 / gi_frames, gi_frames,
                            gi_big, gi_max / 1e6);
                        gi_after = gi_within = gi_max = 0, gi_frames = gi_big = 0, gi_t0 = s0;
                    }
                }
                prev_present = q->presentation;
            }
            if (s1 > s0) {
                uint64_t ns = (uint64_t)(s1 - (s0 > last_end ? s0 : last_end > s1 ? s1 : last_end));
                gpu_busy_total += ns;
                vk_timing_trace_submission(ns, q->presentation);
            }
            if (s1 > last_end) last_end = s1;
        } else vk_timing_trace_query_failure(result, 0, q->seq);
    }
#endif
    if (!q->n) return;
    uint64_t t[CQ_MAX];
    VkResult result = vkGetQueryPoolResults(g_vk.dev, q->pool, 0, q->n, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT);
    if (result == VK_SUCCESS) {
        double per = g_vk.props.limits.timestampPeriod;
        int64_t cand = (int64_t)plat_now_ns() - (int64_t)((double)t[q->n - 1] * per);
        if (!cq_calibrated || cand < cq_offset) cq_offset = cand, cq_calibrated = true;
        static int log = -1;  // LARECOMP_LOG_COUNTER=1: the host (provisional) and GPU times of each counter
        if (log < 0) log = getenv("LARECOMP_LOG_COUNTER") != NULL;
        for (uint32_t k = 0; k < q->n; k++) {
            uint64_t gpu = ns_to_gpu_ticks((uint64_t)((int64_t)((double)t[k] * per) + cq_offset));
            const uint64_t *start = k ? q->out[k - 1] : NULL;
#ifdef __ANDROID__
            bool idle_matched = false;
            {   // a pair's end (16 bytes after a start seen before): the start's value + the busy time in between
                static struct { uint64_t *out; uint64_t val; int64_t raw, idle; } seen[4];
                static int nseen;
                int64_t raw = (int64_t)((double)t[k] * per);
                for (int j = 0; j < 4 && !keep_idle; j++)
                    if (seen[j].out && seen[j].out + 2 == q->out[k]) {
                        int64_t busy = raw - seen[j].raw - (idle - seen[j].idle);
                        uint64_t v = seen[j].val + ns_to_gpu_ticks((uint64_t)(busy > 0 ? busy : 0));
                        if (v < gpu) gpu = v;
                        start = seen[j].out;
                        idle_matched = true;
                        break;
                    }
                seen[nseen & 3].out = q->out[k];
                seen[nseen & 3].val = gpu;
                seen[nseen & 3].raw = raw;
                seen[nseen & 3].idle = idle;
                nseen++;
            }
#endif
            if (log) LOG("[counter] seq %llu #%u at %llx host %.3f gpu %.3f ms\n", (unsigned long long)q->seq, k,
                         (unsigned long long)(uintptr_t)q->out[k], q->out[k][1] * 625.0 / 384 / 1e6, gpu * 625.0 / 384 / 1e6);
            uint64_t delivered = pace_end_counter(start, q->out[k], gpu);
#ifdef __ANDROID__
            if (vk_timing_trace_on()) {
                VkTimingCounter sample = {.address = (uint64_t)(uintptr_t)q->out[k], .frame = q->frame[k],
                    .seq = q->seq, .host_ns = q->host_ns[k], .raw_ns = (int64_t)((double)t[k] * per), .idle_ns = idle,
                    .gpu_ticks = gpu, .delivered_ticks = delivered, .idle_matched = idle_matched};
                vk_timing_trace_counter(&sample);
            }
#endif
            q->out[k][1] = delivered;
        }
        stat_counters_gpu += q->n;
    }
#ifdef __ANDROID__
    else vk_timing_trace_query_failure(result, q->n, q->seq);
#endif
    q->n = 0;
}

static void cq_resolve_done(uint64_t done) {  // every slot whose submission is done
    wb_apply(done);
    pthread_mutex_lock(&cq_lock);
#ifdef __ANDROID__
    for (;;) {  // oldest first
        int best = -1;
        for (int i = 0; i < SUBS; i++)
            if ((cq[i].n || cq[i].ts) && cq[i].seq <= done && (best < 0 || cq[i].seq < cq[best].seq)) best = i;
        if (best < 0) break;
        cq_resolve(best);
        cq[best].ts = false;
    }
#else
    for (int i = 0; i < SUBS; i++) if (cq[i].n && cq[i].seq <= done) cq_resolve(i);
#endif
    pthread_mutex_unlock(&cq_lock);
}

static Sub *sub(void) {
    Sub *s = &subs[cur_sub];
    if (s->seq != submit_seq + 1) {  // slot reused: its previous submission must be done
        wait_why = "ring slot";
        vk_wait_seq(s->seq);
        cq_resolve_done(s->seq);
        if (s->ts) {  // (profiling) GPU time of that submission
            uint64_t t[2];
            if (vkGetQueryPoolResults(g_vk.dev, prof_qp, (uint32_t)cur_sub * 2, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0])
                prof_gpu += (uint64_t)((double)(t[1] - t[0]) * g_vk.props.limits.timestampPeriod);
            s->ts = false;
        }
        for (int i = 0; i < s->npools; i++) vkResetDescriptorPool(g_vk.dev, s->pools[i], 0);
        if (s->cpool) vkResetCommandPool(g_vk.dev, s->cpool, 0);
        s->cur_pool = 0;
        s->seq = submit_seq + 1;
        s->main_begun = s->upload_begun = false;
    }
    return s;
}

// A submission slot's command buffers come from its own pool, reset whole (keeping its memory) when the slot is reused
// (sub). Begun again instead, each buffer reset itself implicitly: Qualcomm's driver then gave its memory back and
// allocated it again while recording (vkBeginCommandBuffer ~6% of the render thread, plus malloc / munmap).
static void begin_cb(Sub *s, VkCommandBuffer *cb, bool *begun) {
    if (*begun) return;
    if (!s->cpool) {
        VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = g_vk.qfam};
        VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &s->cpool));
    }
    if (!*cb) {
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->cpool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VK_CHECK(vkAllocateCommandBuffers(g_vk.dev, &ai, cb));
    }
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkBeginCommandBuffer(*cb, &bi));
    *begun = true;
}

static void gp_mark(VkCommandBuffer cb, const char *fmt, ...);
static void upload_begin_barrier(VkCommandBuffer cb) {
#ifdef __ANDROID__
    static int narrow = -1;
    if (narrow < 0) {
        const char *e = getenv("LARECOMP_VK_UPLOAD_BARRIER");
        narrow = e && atoi(e) != 0;  // experimental: no repeatable frame-time benefit established yet
    }
    if (narrow) {
        // This buffer only records copies, clears and initial image-layout transitions. Prior submissions may
        // still read or write the upload destinations: retain ALL_COMMANDS on the source side (including WAR
        // execution ordering), but only the following transfer reads/writes need to wait. Image initialization
        // supplies its own image barrier; the end-of-upload publication barrier remains conservative.
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                               .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
        return;
    }
#endif
    vk_full_barrier(cb);
}
VkCommandBuffer vk_cmd(void) {
    Sub *s = sub();
    if (!s->main_begun) {
        begin_cb(s, &s->main, &s->main_begun);
        ss_forget();  // (a new command buffer starts with no state)
        if (vk_counter_mode() == 2) {  // this slot's timing counter queries (reset outside any render pass)
            CounterQ *q = &cq[cur_sub];
            if (!q->pool) {
                VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                            .queryCount = CQ_QUERIES};
                if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &q->pool) != VK_SUCCESS) q->pool = VK_NULL_HANDLE;
            }
            pthread_mutex_lock(&cq_lock);
            q->n = 0;  // (resolved when the slot was freed: sub())
            q->seq = s->seq;
            pthread_mutex_unlock(&cq_lock);
            if (q->pool) vkCmdResetQueryPool(s->main, q->pool, 0, CQ_QUERIES);
#ifdef __ANDROID__
            if (q->pool) vkCmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_NONE, q->pool, CQ_MAX);  // (the start)
#endif
        }
        gp_mark(s->main, "(submission start; includes GPU idle before it)");
        if (prof && prof_qp) {
            vkCmdResetQueryPool(s->main, prof_qp, (uint32_t)cur_sub * 2, 2);
            vkCmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_NONE, prof_qp, (uint32_t)cur_sub * 2);
            s->ts = true;
        }
    }
    return s->main;
}

VkCommandBuffer vk_upload_cmd(void) {
    Sub *s = sub();
    if (!s->upload_begun) {
        begin_cb(s, &s->upload, &s->upload_begun);
        // after everything submitted before it: a submission's commands may start while the previous one's still run,
        // and these copies overwrite what those may read (textures being replaced, vertex cache pages)
        upload_begin_barrier(s->upload);
    }
    return s->upload;
}

void vk_full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
    Sub *s = sub();
    if (s->main_begun && cb == s->main) vk_mali_bar_on_full(&g_mali_bar);
}

static void ring_retire(void);
void vc_flush(void);

// ---- LARECOMP_GPUPROF_AT=<frame>: GPU time per pass / dispatch / copy of that frame, logged as "[gpuprof]".
// A timestamp (ALL_COMMANDS: after everything before it) at each mark; a row = the work since the previous mark.
bool g_gpuprof_frame;
static VkQueryPool gp_qp;
static int gp_n;
#ifdef __ANDROID__
#define GP_MAX 8192  // (LARECOMP_GPUPROF_DRAWS=1: a mark before every draw too - its shaders, size and GPU time; ~2,700 a 1.8.2 frame)
#else
#define GP_MAX 512
#endif
static char gp_label[GP_MAX][112];
static uint32_t gp_draws[GP_MAX];
// Allocate only for explicitly profiled frames. Keep the existing timestamp sequence and defer I/O to the report.
static GpAttachments *gp_atts, *gp_current;
static GpAttachments *gp_attachment_row(int index) {
    const char *e = getenv("LARECOMP_GPUPROF_ATTACHMENTS");
    if (!e || strcmp(e, "1")) return NULL;
    if (!gp_atts) gp_atts = calloc(GP_MAX, sizeof *gp_atts);
    return gp_atts ? &gp_atts[index] : NULL;
}
static void gp_report_attachments(void) {
    for (int i = 0; gp_atts && i < gp_n; ++i) {
        const GpAttachments *p = &gp_atts[i];
        if (!p->samples) continue;
        const VkFormat *f = p->formats;
        LOG("[gp-attachments] mark=%d area=%ux%u samples=%u slots=%u dropped=%x active=%x load=%x clear=%x store=%x "
            "folded=%u full=%x partial=%x formats=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
            i, p->w, p->h, p->samples, p->slots, p->dropped, p->active, p->load, p->clear, p->store,
            p->folded, p->explicit_full, p->explicit_other, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9]);
    }
}
// The last GPU operations, dumped when the device is lost or a wait times out: from the first submission the GPU hasn't
// finished, DL_DUMP of them (with LARECOMP_SYNC_SUBMIT=1 the dump ends with the command list that faulted). On by default
// on Mali and PowerVR (#796: which pass a BXM-8-256 stops in). LARECOMP_VK_DEVLOST_TRACE=1 / 0: on / off on any GPU
#define DL_N 4096
#define DL_DUMP 400
static char dl_ring[DL_N][128];
static uint64_t dl_seq[DL_N];
static unsigned dl_n;
static int dl_on = -1;
static void dl_note(const char *fmt, ...) {
    if (dl_on < 0) {
        const char *e = getenv("LARECOMP_VK_DEVLOST_TRACE");
        dl_on = e ? atoi(e) : g_vk.props.vendorID == 0x13B5 || g_vk.props.vendorID == 0x1010;
    }
    if (!dl_on) return;
    va_list ap;
    va_start(ap, fmt);
    dl_seq[dl_n % DL_N] = vk_pending_seq();
    vsnprintf(dl_ring[dl_n++ % DL_N], sizeof dl_ring[0], fmt, ap);
    va_end(ap);
}
void vk_dl_note_upload(void *img, uint32_t w, uint32_t h, uint32_t lv) { dl_note("  upload %p %ux%u lv%u", img, w, h, lv); }
void vk_devlost_dump(void) {
    if (dl_on <= 0) return;
    uint64_t done = atomic_load_explicit(&done_cached, memory_order_relaxed), v = 0;
    // (without the waiter thread done_cached is the last wait's. A lost device's timeline reads as all done: not taken)
    if (!seq_fences_on && vkGetSemaphoreCounterValue(g_vk.dev, g_vk.timeline, &v) == VK_SUCCESS && v > done && v < submit_seq) done = v;
    unsigned i = dl_n > DL_N ? dl_n - DL_N : 0;
    while (i < dl_n && dl_seq[i % DL_N] <= done) i++;
    unsigned end = dl_n - i > DL_DUMP ? i + DL_DUMP : dl_n;
    LOG("[vk] GPU operations from submission %llu on, the first not finished (%u of %u, oldest first):\n",
        (unsigned long long)done + 1, end - i, dl_n - i);
    for (; i < end; i++) LOG("[vk]   %llu %s\n", (unsigned long long)dl_seq[i % DL_N], dl_ring[i % DL_N]);
}
#ifdef __ANDROID__
// Describe the boundary after the existing GPU mark. Adding a timestamp here would change the interval.
enum GpSplit { GP_FIRST_PART = 1, GP_PASS_CHUNK, GP_LONG_PASS };
static uint8_t gp_split[GP_MAX];
static bool gp_log_submits;
static void gp_report_splits(void) {
    if (!gp_log_submits) return;
    static const char *const names[] = {NULL, "first-part", "pass-chunk", "long-pass"};
    for (int i = 0; i < gp_n; i++)
        if (gp_split[i]) LOG("[gp-submit] after=%d reason=%s\n", i, names[gp_split[i]]);
}
#endif
static void gp_mark(VkCommandBuffer cb, const char *fmt, ...) {
    if (!g_gpuprof_frame || gp_n >= GP_MAX - 1) return;
    if (!gp_qp) {
        VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = GP_MAX};
        if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &gp_qp) != VK_SUCCESS) { g_gpuprof_frame = false; return; }
    }
    if (!gp_n) vkCmdResetQueryPool(cb, gp_qp, 0, GP_MAX);
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, gp_qp, (uint32_t)gp_n);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(gp_label[gp_n], sizeof gp_label[0], fmt, ap);
    va_end(ap);
    gp_draws[gp_n] = 0;
#ifdef __ANDROID__
    if (!gp_n) {
        const char *e = getenv("LARECOMP_GPUPROF_SUBMITS");
        gp_log_submits = e && !strcmp(e, "1");
    }
    if (gp_log_submits) gp_split[gp_n] = 0;
#endif
    gp_n++;
}
void vk_gp_note(VkCommandBuffer cb, const char *what) { gp_mark(cb, "%s", what); }  // (device.c: the present's steps)
void renderer_flush(void);
void vk_gpuprof_report(void) {
    if (!gp_n) return;
    renderer_flush();
    static uint64_t t[GP_MAX];
    if (vkGetQueryPoolResults(g_vk.dev, gp_qp, 0, (uint32_t)gp_n, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
        double per = g_vk.props.limits.timestampPeriod / 1e6, total = (t[gp_n - 1] - t[0]) * per;
        LOG("[gpuprof] %d marks, %.2f ms first to last (rows: the work after each mark, until the next)\n", gp_n, total);
#ifdef __ANDROID__
        gp_report_splits();
#endif
        for (int i = 0; i + 1 < gp_n; i++) {
            double ms = (t[i + 1] - t[i]) * per;
            LOG("[gpuprof] %6.3f ms %5.1f%%  %s%s", ms, 100 * ms / (total > 0 ? total : 1), gp_label[i], gp_draws[i] ? "" : "\n");
            if (gp_draws[i]) LOG(", %u draws\n", gp_draws[i]);
        }
        LOG("[gpuprof] (last mark: %s)\n", gp_label[gp_n - 1]);
        gp_report_attachments();
    }
    free(gp_atts);
    gp_atts = gp_current = NULL;
    gp_n = 0;
}

// Submit the pending work (if any). wait/signal: binary semaphores for presentation (may be null).
static bool dchain;              // the last GPU work recorded was a dispatch; since then only binds and state
static VkCommandBuffer dchain_cb;
static bool dchain_after;        // that dispatch's barrier after it is still owed

#ifdef __ANDROID__
static void vk_mali_rp_flush_all_clears(void);
#endif
void vk_submit_extra(VkSemaphore wait, VkSemaphore signal, VkCommandBuffer extra) {
    (void)extra;
    vk_end_pass();
#ifdef __ANDROID__
    vk_mali_rp_flush_all_clears();
#endif
    Sub *s = sub();
    if (!s->main_begun && !s->upload_begun && !wait && !signal) return;
    VkCommandBufferSubmitInfo cbs[2];
    int n = 0;
    vc_flush();
#ifdef __ANDROID__
    ga_flush_dirty();  // (the arena's CPU writes, before the GPU reads them)
#endif
    if (s->upload_begun) {
        vk_full_barrier(s->upload);  // uploads complete before anything in the main buffer reads them
        VK_CHECK(vkEndCommandBuffer(s->upload));
        cbs[n++] = (VkCommandBufferSubmitInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = s->upload};
    }
    vk_cmd();  // (an empty main buffer still carries the semaphores)
    if (dchain_after) {
        vk_full_barrier(s->main);
        dchain_after = false;
    }
    dchain = false;
    if (wb_host_barrier_pending) {
        VkMemoryBarrier2 mb = vk_mali_wb_host_read_barrier();
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(s->main, &di);
        wb_host_barrier_pending = false;
    }
#ifdef __ANDROID__
    if (vk_counter_mode() == 2 && cq[cur_sub].pool) {  // the submission's end (cq_resolve: the idle between submissions)
        vkCmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, cq[cur_sub].pool, CQ_MAX + 1);
        pthread_mutex_lock(&cq_lock);
        cq[cur_sub].ts = true;
        cq[cur_sub].presentation = wait != VK_NULL_HANDLE || signal != VK_NULL_HANDLE;
        pthread_mutex_unlock(&cq_lock);
    }
#endif
    if (s->ts) vkCmdWriteTimestamp2(s->main, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, prof_qp, (uint32_t)cur_sub * 2 + 1);
    VK_CHECK(vkEndCommandBuffer(s->main));
    cbs[n++] = (VkCommandBufferSubmitInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = s->main};
    VkSemaphoreSubmitInfo sig[2] = {{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = g_vk.timeline,
                                     .value = submit_seq + 1, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
                                    {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = signal,
                                     .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT}};
    VkSemaphoreSubmitInfo wt = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = wait,
                                .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT};
    VkSubmitInfo2 si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = (uint32_t)n, .pCommandBufferInfos = cbs,
                        .signalSemaphoreInfoCount = signal ? 2 : 1, .pSignalSemaphoreInfos = sig,
                        .waitSemaphoreInfoCount = wait ? 1 : 0, .pWaitSemaphoreInfos = &wt};
    {   // With the waiter thread on fences nothing reads the timeline, so it isn't signalled: each signal of Mesa's
        // emulated one (Turnip over KGSL) waited in the kernel for the GPU - Galaxy Tab A9+ 14.8 / 15.7 -> 19.7 fps in
        // the world, the GPU's idle inside a frame ~14 -> ~7.5 ms (2026-11-14). LARECOMP_SEQ_NO_TIMELINE=0: signalled.
        static int no_tl = -1;
        if (no_tl < 0) no_tl = !getenv("LARECOMP_SEQ_NO_TIMELINE") || atoi(getenv("LARECOMP_SEQ_NO_TIMELINE")) != 0;
        if (no_tl && seq_thread_on() && seq_fences_on) {
            si.signalSemaphoreInfoCount = signal ? 1 : 0;
            si.pSignalSemaphoreInfos = signal ? &sig[1] : NULL;
        }
    }
#ifdef __ANDROID__
    {   // (gpu_floor.c: the clock floor's beat, a command on a kernel context of its own, at most every 8 ms; before the
        // submission, so the clock is up when its work reaches the GPU)
        extern void vk_gpu_floor_beat(void);
        vk_gpu_floor_beat();
    }
#endif
    {
        PROF_T0();
        dl_note("submit %llu", (unsigned long long)submit_seq + 1);
#ifdef __ANDROID__
        uint64_t trace_start = vk_timing_trace_on() ? SDL_GetTicksNS() : 0;
#endif
#ifdef __ANDROID__
        WdMark wd_mark = vk_wd_enter(WD_R_SUBMIT, submit_seq + 1);  // (freeze watchdog; seq_fence_for may wait inside it)
#endif
        VkFence sf = seq_fence_for(submit_seq + 1);  // (the waiter thread's)
        vk_queue_lock(true);
        VkResult sr = vkQueueSubmit2(g_vk.queue, 1, &si, sf);
        vk_queue_lock(false);
#ifdef __ANDROID__
        vk_wd_leave(wd_mark);
        tl_add((int64_t)plat_now_ns(), wait || signal ? "render: submitted (present)" : "render: submitted", submit_seq + 1, 0);
        if (trace_start) vk_timing_trace_wait(VK_TIMING_SUBMIT, SDL_GetTicksNS() - trace_start);
#endif
        if (sr == VK_ERROR_DEVICE_LOST) vk_devlost_dump();
        VK_CHECK(sr);
        PROF_ADD(prof_submit);
    }
    pthread_mutex_lock(&seq_lock);
    submit_seq++;
    seq_submitted(submit_seq);
#ifdef __ANDROID__
    last_submit_ns = SDL_GetTicksNS();
    if (wait != VK_NULL_HANDLE || signal != VK_NULL_HANDLE) frame_draws = 0, frame_part_done = false;  // (the present: a new frame)
    else frame_part_done = true;
    if (game_pending) work_seq = submit_seq;  // (cleared when backend_execute is done: flushes inside it come first)
#endif
    pthread_mutex_unlock(&seq_lock);
    {
        static int log = -1;  // (LARECOMP_LOG_SYNCSEQ, renderer_wait_seq)
        if (log < 0) log = getenv("LARECOMP_LOG_SYNCSEQ") != NULL;
        if (log) LOG("[syncseq] t %.2f submitted seq %llu%s\n", SDL_GetTicksNS() / 1e6, (unsigned long long)submit_seq, signal ? " (present)" : "");
    }
    cur_sub = (cur_sub + 1) % SUBS;
    stat_flushes++;
    cum_submits++;
    vk_collect_dead();
    g_exec_s = (uint32_t)(SDL_GetTicksNS() / 1000000000ull);  // (Prog.used_s)
    ring_retire();
    pipe_evict();
    prog_evict();
}

void renderer_submit(void) { vk_submit_extra(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE); }

#ifdef __ANDROID__
static void submit_profiled_split(enum GpSplit reason) {
    if (!g_gpuprof_frame || !gp_log_submits || !gp_n || gp_n >= GP_MAX - 1) {
        renderer_submit();
        return;
    }
    int mark = gp_n - 1;
    uint64_t before = submit_seq;
    renderer_submit();
    // An empty submit does not advance the sequence. Never tag an ambiguous or truncated interval.
    if (g_gpuprof_frame && gp_n == mark + 1 && submit_seq == before + 1)
        gp_split[mark] = (uint8_t)reason;
}
#endif

void renderer_flush(void) {
    renderer_submit();
    if (!wait_why) wait_why = "flush";
    vk_wait_seq(submit_seq);
}

void renderer_sync(void) {
    pthread_mutex_lock(&seq_lock);
    uint64_t s = submit_seq;
    pthread_mutex_unlock(&seq_lock);
    wait_why = "QueueFinish / sync all";
    vk_wait_seq(s);
}

#ifdef __ANDROID__
static _Atomic int g_mali_dclears_pending;
#endif

uint64_t renderer_fence_seq(void) {
    pthread_mutex_lock(&seq_lock);
#ifdef __ANDROID__
    bool dclears = atomic_load_explicit(&g_mali_dclears_pending, memory_order_acquire) > 0;
#else
    bool dclears = false;
#endif
    uint64_t q = submit_seq + (subs[cur_sub].main_begun || subs[cur_sub].upload_begun || dclears ? 1 : 0);
#ifdef __ANDROID__
    static int fence_present = -1;
    if (fence_present < 0) fence_present = getenv("LARECOMP_FENCE_PRESENT") != NULL;
    if (!game_pending && work_seq && !fence_present) q = work_seq;
    static int log = -1;
    if (log < 0) log = getenv("LARECOMP_LOG_SYNCSEQ") != NULL;
    if (log) LOG("[syncseq] t %.2f fence -> seq %llu (submitted %llu, work %llu, begun %d/%d, tid %d)\n", SDL_GetTicksNS() / 1e6,
                 (unsigned long long)q, (unsigned long long)submit_seq, (unsigned long long)work_seq, subs[cur_sub].main_begun,
                 subs[cur_sub].upload_begun, (int)pthread_gettid_np(pthread_self()));
#endif
    pthread_mutex_unlock(&seq_lock);
    return q;
}

void renderer_wait_seq(uint64_t seq) {
    if (!seq) return;
    pthread_mutex_lock(&seq_lock);
    uint64_t s = submit_seq;
    pthread_mutex_unlock(&seq_lock);
    wait_why = seq > s ? "SyncWait (fence not submitted yet)" : "SyncWait";
#ifdef __ANDROID__
    vk_timing_trace_fence(seq, s);
#endif
    static int log = -1;  // LARECOMP_LOG_SYNCSEQ=1: which submission each SyncWait waits for (vs the last one) and how long
    if (log < 0) log = getenv("LARECOMP_LOG_SYNCSEQ") != NULL;
    uint64_t t0 = log ? SDL_GetTicksNS() : 0;
    vk_wait_seq(seq > s ? s : seq);  // not submitted yet (other thread): everything submitted so far
    if (log) LOG("[syncseq] t %.2f wait seq %llu (submitted %llu): %.2f ms, frame %llu\n", t0 / 1e6, (unsigned long long)seq,
                 (unsigned long long)s, (SDL_GetTicksNS() - t0) / 1e6, (unsigned long long)vk_frame_counter());
}

VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout) {
    Sub *s = sub();
    for (;;) {
        if (s->cur_pool == s->npools) {
            if (s->npools == 16) FATAL("descriptor pools exhausted\n");
            VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32768}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096},
                                            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32768},
                                            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1024},
                                            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 32768},
                                            {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, g_vk.classic_roaa ? 4096u : 1024u},
                                            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 256}};  // (S2NFG, S2NSR: their passes)
            VkDescriptorPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 8192,
                                             .poolSizeCount = 8, .pPoolSizes = sizes};
            VK_CHECK(vkCreateDescriptorPool(g_vk.dev, &ci, NULL, &s->pools[s->npools++]));
        }
        VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorPool = s->pools[s->cur_pool], .descriptorSetCount = 1, .pSetLayouts = &layout};
        VkDescriptorSet set;
        VkResult r = vkAllocateDescriptorSets(g_vk.dev, &ai, &set);
        if (r == VK_SUCCESS) return set;
        s->cur_pool++;
    }
}

// ================================================================== transient memory ring
// 64 MB host-visible chunks (device-local when the GPU exposes resizable BAR); a chunk is reused once every
// submission that allocated from it has completed. The default policy returns extra chunks after 300 unused presents.
// On devices sold with up to 4 GB of RAM (reported MemTotal below 4 GiB), 16 MB chunks and 2 kept - the 64 MB ones, 4
// kept, were a quarter of the GPU memory the Android killed the game over, as the world loaded (Galaxy Tab A9+,
// 2026-11-08). Leave 6 GB devices on the normal path. Video > "RAM saving" (g_settings.low_ram: Automatic / On / Off)
// chooses, read once as the app starts; LARECOMP_LOW_RAM=1 / 0 overrides both.
// What Automatic picks on this device, and its MemTotal in MB (the menu says it)
bool vk_low_ram_auto(long *total_mb) {
    static long total_kb = -1;
    if (total_kb < 0) {
        total_kb = 0;
        FILE *f = fopen("/proc/meminfo", "r");
        if (f) {
            if (fscanf(f, "MemTotal: %ld kB", &total_kb) != 1) total_kb = 0;
            fclose(f);
        }
    }
    if (total_mb) *total_mb = total_kb >> 10;
    return total_kb && total_kb < 4L * 1024 * 1024;
}

bool vk_low_ram(void) {
    static int low = -1;
    if (low < 0) {
        const char *e = getenv("LARECOMP_LOW_RAM");
        long total_mb = 0;
        bool autolow = vk_low_ram_auto(&total_mb);
        int set = -1;
#ifdef __ANDROID__
        set = g_settings.low_ram;
#endif
        low = e ? atoi(e) != 0 : set >= 0 ? set != 0 : autolow;
        LOG("[vk] RAM saving %s (%ld MB; %s)\n", low ? "on: smaller buffers" : "off", total_mb,
            e ? "LARECOMP_LOW_RAM" : set >= 0 ? "chosen in Video" : "automatic");
    }
    return low;
}
// Phones sold with up to 8 GB of RAM (MemTotal under 8 GiB): the small blocks and chunks of RAM saving without the rest of
// it, which costs picture. A block goes back to the driver only when nothing is left in it: in VMA's 256 MB blocks,
// ~700 MB in use held 1100-1184 MB, and a 7.2 GB phone that tried 2x internal resolution for 17 s stayed at 1696 MB until
// Android ended the game. An image over half a block gets memory of its own: with 32 MB blocks 2x's targets go back at
// once, with 64 MB they don't. LARECOMP_SMALL_BLOCKS=1 / 0.
bool vk_small_blocks(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_SMALL_BLOCKS");
        long total_mb = 0;
        vk_low_ram_auto(&total_mb);
        on = e ? atoi(e) != 0 : vk_low_ram() || (total_mb && total_mb < 8192);
        LOG("[vk] GPU memory in %s blocks (%ld MB of RAM%s)\n", on ? "32 MB" : "256 MB", total_mb, e ? "; LARECOMP_SMALL_BLOCKS" : "");
    }
    return on;
}
#define CHUNK_SIZE (vk_small_blocks() ? 16ull << 20 : 64ull << 20)
#define RING_KEEP (vk_small_blocks() ? 2 : 4)
#ifdef __ANDROID__
static bool mali_transient_trim;
#endif
typedef struct {
    VkBuffer buf;
    VmaAllocation mem;
    uint8_t *ptr;
    uint64_t size, used, seq, frame;
#ifdef __ANDROID__
    uint32_t used_s;
#endif
} Chunk;
static Chunk *chunks;
static int nchunks, active = -1;

static int new_chunk(uint64_t size) {
    chunks = realloc(chunks, (nchunks + 1) * sizeof *chunks);
    Chunk *c = &chunks[nchunks];
    memset(c, 0, sizeof *c);
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    if (getenv("LARECOMP_VK_RING_SYSMEM")) ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;  // (test: a GPU without resizable BAR)
    VmaAllocationInfo info;
    VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &c->buf, &c->mem, &info));
    c->ptr = info.pMappedData;
    c->size = size;
    if (!nchunks) {  // where the ring lives: device-local (resizable BAR) or system memory read across PCIe
        VkMemoryPropertyFlags f;
        vmaGetMemoryTypeProperties(g_vk.vma, info.memoryType, &f);
        LOG("[vk] transient ring: memory type %u (%s%s%s)\n", info.memoryType, f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local " : "system memory ",
            f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? "host-visible " : "", f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "cached" : "");
    }
    return nchunks++;
}

static void ring_remove(int i) {
    vmaDestroyBuffer(g_vk.vma, chunks[i].buf, chunks[i].mem);
    chunks[i] = chunks[--nchunks];
    if (active == i) active = -1;
    else if (active == nchunks) active = i;
}

static void ring_retire(void) {
#ifdef __ANDROID__
    // Age by seconds even at low frame rates. A loading burst can leave the active chunk oversized and the
    // normal allocator may never visit its slow path again. The submission sequence protects even that chunk.
    static uint32_t last_check;
    if (!mali_transient_trim || !nchunks || last_check == g_exec_s) return;
    last_check = g_exec_s;
    uint64_t target = CHUNK_SIZE, done = 0, freed = 0;
    int regular = 0;
    for (int i = 0; i < nchunks; i++) regular += chunks[i].size <= target;
    bool checked = false, retired_copybacks = false;
    for (int i = nchunks - 1; i >= 0; i--) {
        Chunk *c = &chunks[i];
        bool usual_size = c->size <= target;
        if (g_exec_s - c->used_s < 10 || (usual_size && regular <= 2)) continue;
        if (!checked) { done = vk_completed_seq(); checked = true; }
        if (c->seq > done) continue;
        if (!retired_copybacks) { gcopy_retire(done); retired_copybacks = true; }
        freed += c->size;
        regular -= usual_size;
        ring_remove(i);
    }
    if (freed)
        LOG("[mali-ring] retired %llu MiB of idle transient buffers; %d chunks left\n",
            (unsigned long long)(freed >> 20), nchunks);
#endif
}

VkSpan vk_transient(uint64_t size, uint64_t align) {
    if (align < 16) align = 16;
    uint64_t pending = vk_pending_seq();
    if (active >= 0) {
        Chunk *c = &chunks[active];
        uint64_t off = (c->used + align - 1) & ~(align - 1);
        if (off + size <= c->size) {
            c->used = off + size;
            c->seq = pending;
#ifdef __ANDROID__
            if (mali_transient_trim) c->used_s = g_exec_s;
#endif
            stat_upload_bytes += size;
            return (VkSpan){c->buf, off, c->ptr + off};
        }
    }
    uint64_t done = vk_completed_seq();
#ifdef __ANDROID__
    gcopy_retire(done);  // (copies back out of chunks about to be reused)
#endif
    // Legacy policy: reclaim excess chunks after 300 presents when entering the allocation slow path.
    uint64_t now = renderer_present_count();
    bool size_aware = false;
#ifdef __ANDROID__
    size_aware = mali_transient_trim;
#endif
    if (!size_aware) {
        for (int i = nchunks - 1; i >= 0 && nchunks > RING_KEEP; i--) {
            if (i == active || chunks[i].seq > done || now - chunks[i].frame < 300) continue;
            ring_remove(i);
        }
    }
    int pick = -1;
    for (int i = 0; i < nchunks; i++) {
        if (i == active || chunks[i].seq > done || chunks[i].size < size) continue;
        if (!size_aware) { pick = i; break; }
        if (pick < 0 || chunks[i].size < chunks[pick].size) pick = i;
    }
    if (pick < 0) pick = new_chunk(size > CHUNK_SIZE ? size : CHUNK_SIZE);
    active = pick;
    chunks[pick].used = size;
    chunks[pick].seq = pending;
    chunks[pick].frame = now;
#ifdef __ANDROID__
    if (mali_transient_trim) chunks[pick].used_s = g_exec_s;
#endif
    stat_upload_bytes += size;
    return (VkSpan){chunks[pick].buf, 0, chunks[pick].ptr};
}

// GPU -> CPU copies: the ring is write-combined (often device-local over the BAR), where CPU reads crawl (a
// 1280x720 screenshot took 7 s). Readbacks use one host-cached buffer instead. Every user waits for the GPU and
// reads the data before the next readback (render thread), so a single grow-only buffer suffices.
// Cached, and on Mali not coherent (types 0x7 and 0xb: none both): the GPU's data is read after vk_readback_ready.
// (0.2.3 asked for coherent memory instead - on Mali the uncached type, where the CPU's reads crawled.)
static VmaAllocation rb_mem;
VkSpan vk_readback(uint64_t size) {
    static VkBuffer buf;
    static uint8_t *ptr;
    static uint64_t cap;
    if (size > cap) {
        if (buf) { vk_wait_seq(submit_seq); vmaDestroyBuffer(g_vk.vma, buf, rb_mem); }
        cap = (size + (16 << 20) - 1) & ~((16ull << 20) - 1);
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = cap, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &buf, &rb_mem, &info));
        ptr = info.pMappedData;
    }
    return (VkSpan){buf, 0, ptr};
}

// The readback's first size bytes as the GPU wrote them, once its submission is done (no-op on coherent memory)
void vk_readback_ready(uint64_t size) {
    if (rb_mem) vmaInvalidateAllocation(g_vk.vma, rb_mem, 0, size);
}

VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align) {
    VkSpan s = vk_transient(size ? size : 16, align);
    if (size) memcpy(s.ptr, data, size);
    return s;
}

// Per-draw constants that usually repeat the previous draw's (scale table, tint, driver constants): reuse that copy
// while it's identical, within one submission. slot: one per kind of data.
enum { DEDUPE_RSCALE_V, DEDUPE_RSCALE_F, DEDUPE_TINT, DEDUPE_DRV_V, DEDUPE_DRV_F, DEDUPE_DRV_C, DEDUPE_SLOTS };
#ifdef __ANDROID__
// This draw's gmap table (gmap_tab) in transient memory, shared with the draws of the submission that have the same
// one (the last 8 kept): the copy mode gives every draw that reaches global memory a table, and a new copy each time
// made each of their descriptor sets new too - the overworld's lit draws all have the same table, and Qualcomm's
// driver is slow at writing descriptor sets (~4 ms a frame on them)
static uint32_t gmap_tab[(GMAP_MAX + 1) * 4];
static VkSpan gmap_copy(void) {
    static struct { uint64_t seq; uint32_t tab[(GMAP_MAX + 1) * 4]; VkSpan span; } c[8];
    static int next;
    uint64_t seq = vk_pending_seq();
    for (int i = 0; i < 8; i++)
        if (c[i].seq == seq && !memcmp(c[i].tab, gmap_tab, sizeof c[i].tab)) return c[i].span;
    VkSpan sp = vk_transient_copy(gmap_tab, sizeof c[0].tab, 256);
    c[next].seq = seq;
    memcpy(c[next].tab, gmap_tab, sizeof c[next].tab);
    c[next].span = sp;
    next = (next + 1) % 8;
    return sp;
}
#endif

static VkSpan copy_dedupe(int slot, const void *data, uint64_t size, uint64_t align) {
    static struct { uint64_t seq, size; uint8_t data[0x800]; VkSpan span; } last[DEDUPE_SLOTS];
    uint64_t seq = vk_pending_seq();
    if (size > sizeof last[0].data) return vk_transient_copy(data, size, align);
    if (last[slot].seq == seq && last[slot].size == size && !memcmp(last[slot].data, data, size)) return last[slot].span;
    VkSpan s = vk_transient_copy(data, size, align);
    last[slot].seq = seq; last[slot].size = size; memcpy(last[slot].data, data, size); last[slot].span = s;
    return s;
}

// Guest memory copied once per submission: draws binding the same range share the copy.
#define GCOPY_TAB 4096
static struct { uint64_t addr, size, seq; VkSpan span; } gcopy[GCOPY_TAB];
static uint16_t gcopy_active[GCOPY_TAB];
static int gcopy_nactive;
static uint64_t gcopy_active_seq;
static uint64_t gcopy_gen;  // bumped to drop every shared copy (guest memory written mid-list)
static void cbwin_cache_drop(void);
static void guest_copy_flush(void) { gcopy_gen++; gcopy_nactive = 0; cbwin_cache_drop(); }
static void guest_copy_invalidate(uint64_t lo, uint64_t hi) {
    uint64_t seq = vk_pending_seq() + (gcopy_gen << 40);
    if (gcopy_active_seq != seq) return;
    // A later bind re-adds an invalidated slot. Remove it now so repeated writes cannot fill the list with duplicates (PR #752).
    for (int i = gcopy_nactive - 1; i >= 0; i--) {
        uint16_t s = gcopy_active[i];
        if (gcopy[s].seq == seq && gcopy[s].addr < hi && lo < gcopy[s].addr + gcopy[s].size) {
            gcopy[s].seq = 0;
            gcopy_active[i] = gcopy_active[--gcopy_nactive];
        }
    }
}
static VkSpan guest_copy(uint64_t addr, uint64_t size) {
    uint64_t seq = vk_pending_seq() + (gcopy_gen << 40), h = (addr * 0x9E3779B97F4A7C15ull) ^ (size * 0xC2B2AE3D27D4EB4Full);
    if (gcopy_active_seq != seq) { gcopy_active_seq = seq; gcopy_nactive = 0; }
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (GCOPY_TAB - 1);
    if (gcopy[slot].seq == seq && gcopy[slot].addr == addr && gcopy[slot].size == size) return gcopy[slot].span;
    if (gcopy[slot].seq != seq && gcopy_nactive < GCOPY_TAB) gcopy_active[gcopy_nactive++] = (uint16_t)slot;
    VkSpan s = vk_transient_copy((const void *)(uintptr_t)addr, size, 256);
    stat_cb_copied += size;
    gcopy[slot].addr = addr; gcopy[slot].size = size; gcopy[slot].seq = seq; gcopy[slot].span = s;
    return s;
}
#ifdef __ANDROID__
// Private seqlock for cbwin base snapshots only (zero gcopy_gen churn on non-cbwin copy-mode devices).
static _Atomic uint64_t cbwin_retire_gen;
static _Atomic uint32_t cbwin_retire_writing;
static _Atomic bool cbwin_retire_armed;
static inline void cbwin_write_begin(void) {
    atomic_fetch_add_explicit(&cbwin_retire_writing, 1, memory_order_seq_cst);
    atomic_fetch_add_explicit(&cbwin_retire_gen, 1, memory_order_seq_cst);
    atomic_thread_fence(memory_order_seq_cst);
}
static inline void cbwin_write_end(void) {
    atomic_thread_fence(memory_order_seq_cst);
    atomic_fetch_add_explicit(&cbwin_retire_gen, 1, memory_order_seq_cst);
    atomic_fetch_sub_explicit(&cbwin_retire_writing, 1, memory_order_seq_cst);
}
static inline uint64_t cbwin_read_begin(bool *can_cache) {
    uint64_t g0 = atomic_load_explicit(&cbwin_retire_gen, memory_order_seq_cst);
    uint32_t w = atomic_load_explicit(&cbwin_retire_writing, memory_order_seq_cst);
    uint64_t g1 = atomic_load_explicit(&cbwin_retire_gen, memory_order_seq_cst);
    *can_cache = (w == 0 && g0 == g1);
    return g1;
}
static inline bool cbwin_read_end_ok(uint64_t g0, bool can_cache) {
    if (!can_cache) return false;
    atomic_thread_fence(memory_order_seq_cst);
    uint64_t g1 = atomic_load_explicit(&cbwin_retire_gen, memory_order_seq_cst);
    uint32_t w1 = atomic_load_explicit(&cbwin_retire_writing, memory_order_seq_cst);
    return w1 == 0 && g1 == g0;
}
static inline uint64_t cbwin_seq_key(uint64_t rgen) {
    return vk_pending_seq() + ((gcopy_gen + rgen) << 40);
}
#endif

// ================================================================== worker threads (shader / pipeline builds)
// First-use compiles run off the render thread; draws needing them are skipped until ready (as on Metal).
// LARECOMP_SYNC_SHADERS=1 builds on first use, blocking (deterministic tests).
typedef MwJob Job;
static Job *jobs_head, *jobs_tail;
static int jobs_active, jobs_workers;
static bool jobs_started;
static pthread_mutex_t jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jobs_cond = PTHREAD_COND_INITIALIZER;

// Lock hierarchy when nesting: build_done_lock -> jobs_lock -> tjobs_lock (workers unlock queues before signaling).
static pthread_mutex_t build_done_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t build_done_cond = PTHREAD_COND_INITIALIZER;
static _Atomic bool jobs_abort;
static __thread bool g_inline_steal;
static __thread bool g_render_build;  // (the render thread is inside the build: build_pipeline_urgent, a stolen job)

// Head-enqueue keep==true builds and wake waiters via build_done_cond (LARECOMP_URGENT_SHADERS=0: upstream FIFO).
static bool urgent_shaders_on(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) {
        const char *e = getenv("LARECOMP_URGENT_SHADERS");
#ifdef __ANDROID__
        v = e ? atoi(e) != 0 : 1;
#else
        v = e ? atoi(e) != 0 : 0;
#endif
        atomic_store_explicit(&on, v, memory_order_relaxed);
    }
    return v != 0;
}

// The build-wait ceiling (wait_built_job): a draw that waits for its shader or pipeline longer than this is skipped
// instead of freezing the game on a hung driver compiler (Mali-G925 r49p1, TOTKDroid #193).
// LARECOMP_BUILD_WAIT_MAX_MS=<ms> (default 10000; 0: wait without a limit).
static int64_t build_wait_max_ns(void) {
    static _Atomic int64_t max_ns = -1;
    int64_t v = atomic_load_explicit(&max_ns, memory_order_relaxed);
    if (v < 0) {
        const char *e = getenv("LARECOMP_BUILD_WAIT_MAX_MS");
        long ms = e ? atol(e) : 10000;
        v = ms > 0 ? (int64_t)ms * 1000000ll : 0;
        atomic_store_explicit(&max_ns, v, memory_order_relaxed);
    }
    return v;
}

// Whether the render thread may run a build inside the driver itself: a waited-on pipeline built right there
// (schedule_pipeline_build) and a queued job it takes over (wait_built_job). The ceiling above is only checked between
// waits, so a compile that hangs inside the driver on the render thread froze the game for good (Mali-G925 r49p1,
// TOTKDroid #193). Not on Arm's own driver (vendor 0x13B5, not PanVK): those builds run on a helper thread started for
// them (build_helper_start), at once as before - not behind the workers' queue, which on a Mali-G68 (r32p1) took
// TOTKDroid's waits from 0.16 to 2.5 s in 3.5 min - and the draw waits for it under the ceiling; a hung one keeps its
// helper, the game goes on without that draw. LARECOMP_INLINE_BUILDS=1 / 0: on the render thread / on a helper, on any
// GPU. With the ceiling off (LARECOMP_BUILD_WAIT_MAX_MS=0) they run on the render thread as before.
static bool inline_builds_ok(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) {
        extern bool vk_driver_is_panvk(void);
        const char *e = getenv("LARECOMP_INLINE_BUILDS");
        v = e ? atoi(e) != 0 : !build_wait_max_ns() || g_vk.props.vendorID != 0x13B5 || vk_driver_is_panvk();
        LOG("[vk] waited-on builds: %s\n", v ? "on the render thread when it waits for them"
                                             : "on a helper thread, the render thread waits under the ceiling");
        atomic_store_explicit(&on, v, memory_order_relaxed);
    }
    return v != 0;
}

static void build_done_wake(void) {
    pthread_mutex_lock(&build_done_lock);
    pthread_cond_broadcast(&build_done_cond);
    pthread_mutex_unlock(&build_done_lock);
}

static __thread bool g_helper_build;  // (a helper thread: build_helper_start)
static _Atomic int g_helpers_active;  // (jobs_all_idle counts them: a helper still building keeps a reset waiting)
static _Atomic int g_helpers_pipe;    // (of them, those in a pipeline's build: jobs_drain waits only so long for these)
static void build_pipeline(void *arg);
#ifdef __ANDROID__
// The helper a draw waits for goes on the fast cores (cpu_capacity at least half of the best one's), one of them idle
// while the render thread waits: a new thread starts on a little core, and on a Dimensity 1080 (2 fast cores, 6 with a
// quarter of their speed) the waits of a load doubled, 0.5 to 1.0 s (0.75 here). Past the ceiling it may use every core again
// (helper_release): one hung in the driver doesn't keep a fast core from the game. LARECOMP_BUILD_HELPER_BIG=0: off.
static _Atomic int helper_tid;  // (the last one started)
static uint64_t helper_all_cores;  // (a bit for each core)
static void set_cores(int tid, uint64_t mask) { syscall(__NR_sched_setaffinity, tid, sizeof mask, &mask); }
static uint64_t helper_fast_set;
static void helper_cores_read(void) {
    const char *e = getenv("LARECOMP_BUILD_HELPER_BIG");
    long cap[64] = {0}, best = 0;
    int n = 0, m = 0;
    if ((e && !atoi(e)) || syscall(__NR_sched_getaffinity, 0, sizeof helper_all_cores, &helper_all_cores) <= 0) return;
    for (int c = 0; c < 64; c++) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        if (fscanf(f, "%ld", &cap[c]) != 1) cap[c] = 0;
        fclose(f);
        if (cap[c] > best) best = cap[c];
        n++;
    }
    uint64_t set = 0;
    for (int c = 0; c < 64; c++)
        if (cap[c] && cap[c] * 2 >= best && (helper_all_cores >> c & 1)) set |= 1ull << c, m++;
    if (m && m < n) helper_fast_set = set;
    LOG("[vk] waited-on builds: helper threads on %d of %d cores\n", helper_fast_set ? m : n, n);
}
static uint64_t helper_fast_cores(void) {  // (0: nothing to pick)
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, helper_cores_read);
    return helper_fast_set;
}
void vk_compile_hurry(int tid, bool on) {  // (vk_compile_lock.h, under its lock: one thread at a time)
    static uint64_t before;  // (its own set: the background preparation keeps to the slow cores, romfs_precompile.c)
    if (!helper_fast_cores()) return;
    if (on && syscall(__NR_sched_getaffinity, tid, sizeof before, &before) <= 0) before = helper_all_cores;
    set_cores(tid, on ? helper_fast_cores() : before);
}
static void helper_release(void) {
    int tid = atomic_load(&helper_tid);
    if (tid && helper_fast_cores()) set_cores(tid, helper_all_cores);
}
#endif
typedef struct { void (*fn)(void *); void *arg; } HelperJob;
static void *build_helper(void *a) {
    HelperJob h = *(HelperJob *)a;
    free(a);
#ifdef __ANDROID__
    vk_fp_thread("vk-build-wait");  // (made from the render thread: its FPCR - device.c vk_fp_host)
    atomic_store(&helper_tid, gettid());
    if (helper_fast_cores()) set_cores(0, helper_fast_cores());
#endif
    g_inline_steal = true;  // (the jobs it starts run here too, as they did on the render thread)
    g_helper_build = true;
    h.fn(h.arg);
    if (h.fn == build_pipeline) atomic_fetch_sub(&g_helpers_pipe, 1);
    atomic_fetch_sub(&g_helpers_active, 1);
    build_done_wake();
    return NULL;
}
// A build on a thread of its own; false: none started, the caller runs it as before
static bool build_helper_start(void (*fn)(void *), void *arg) {
    HelperJob *h = malloc(sizeof *h);
    if (!h) return false;
    h->fn = fn, h->arg = arg;
#ifdef __ANDROID__
    helper_fast_cores();  // (read here, with the render thread's own set of cores, before a helper asks)
#endif
    atomic_fetch_add(&g_helpers_active, 1);
    if (fn == build_pipeline) atomic_fetch_add(&g_helpers_pipe, 1);
    pthread_t t;
    if (pthread_create(&t, NULL, build_helper, h)) {
        if (fn == build_pipeline) atomic_fetch_sub(&g_helpers_pipe, 1);
        atomic_fetch_sub(&g_helpers_active, 1);
        free(h);
        return false;
    }
    pthread_detach(t);
    return true;
}

// Shaders whose build ran past the ceiling (wait_built_job), by fragment code address. Remembering only the build that
// ran over made each new pipeline of the same shader - another blend state, another target format - wait its own 10 s
// (TOTKDroid #193: 30 s and more in a row at a cutscene). Instead no draw waits for such a shader again: its pipelines
// build in the background and their draws are skipped until they are ready. At most two of them build at a time, on
// helper threads (schedule_pipeline_build): a compiler that hangs on all of them holds two threads, not one for each
// nor the workers, and a pipeline it can build still gets there. LARECOMP_BUILD_WAIT_PER_SHADER=0: each pipeline waits.
typedef struct {
    uint64_t code, fp;             // the address and what was there (the game loads other shaders over unloaded ones)
    _Atomic int *running, *probe;  // the builds going on: the one that ran over, then any two (build_done_lock)
} StuckShader;
static StuckShader stuck_shaders[16];
static int nstuck_shaders;  // (added to by the render thread only; build_done_lock)
static uint64_t hmix(uint64_t h, const void *p, size_t n);  // (below)
static uint64_t stuck_fp(uint64_t code) {  // (the bytes the fragment shader's hash covers)
    return hmix(1469598103934665603ull, (const uint8_t *)(uintptr_t)code + 0x30, 0x200);
}
static bool stuck_per_shader(void) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_BUILD_WAIT_PER_SHADER") || atoi(getenv("LARECOMP_BUILD_WAIT_PER_SHADER"));
    return on != 0;
}
static StuckShader *stuck_shader(uint64_t code) {  // (render thread)
    for (int i = 0; i < nstuck_shaders; i++)
        if (stuck_shaders[i].code == code && stuck_shaders[i].fp == stuck_fp(code)) return &stuck_shaders[i];
    return NULL;
}
static void stuck_add(uint64_t code, _Atomic int *state) {
    StuckShader s = {.code = code, .fp = stuck_fp(code), .running = state};
    pthread_mutex_lock(&build_done_lock);
    if (!atomic_load_explicit(state, memory_order_acquire)) {  // (done just now: nothing to remember)
        int i = nstuck_shaders;
        if (i < 16) nstuck_shaders++;
        else for (i = 0; i < 15 && stuck_shaders[i].running; i++) {}  // (full: one whose build has ended, else the last)
        stuck_shaders[i] = s;
    }
    pthread_mutex_unlock(&build_done_lock);
}

// (a build's last act: the state store, then the wake - the waiters re-check the state under build_done_lock)
static void signal_build_done(_Atomic int *state, int val) {
    atomic_store_explicit(state, val, memory_order_release);
    pthread_mutex_lock(&build_done_lock);
    for (int i = 0; i < nstuck_shaders; i++) {
        if (stuck_shaders[i].running == state) stuck_shaders[i].running = NULL;
        if (stuck_shaders[i].probe == state) stuck_shaders[i].probe = NULL;
    }
    pthread_cond_broadcast(&build_done_cond);
    pthread_mutex_unlock(&build_done_lock);
}

static void finish_active_job(pthread_mutex_t *lock, Job **head, int *active) {
    if (mw_job_finish(lock, head, active)) {
        pthread_mutex_lock(&build_done_lock);
        pthread_cond_broadcast(&build_done_cond);
        pthread_mutex_unlock(&build_done_lock);
    }
}

#ifdef __ANDROID__
extern int vk_wd_job_slot(const char *name);
extern void vk_wd_job_begin(int s, void *fn);
extern void vk_wd_job_end(int s);
extern void vk_wd_job_note(int s, uint64_t what);
extern void vk_wd_job_resume(int s);
static _Thread_local int t_wd_slot = -1;  // (this shader thread's watchdog slot)
#endif
#ifdef __ANDROID__
void vk_compile_standing(bool in_line) { if (in_line) vk_wd_job_end(t_wd_slot); else vk_wd_job_resume(t_wd_slot); }
#endif
static void *worker(void *a) {
    (void)a;
#ifdef __ANDROID__
    vk_fp_thread("vk-compile");  // (made from a game thread: its FPCR - device.c vk_fp_host)
    int wd_slot = vk_wd_job_slot("vk-compile");  // (watchdog.c: a job over 10 s is logged)
    t_wd_slot = wd_slot;
#endif
    for (;;) {
        Job *j = mw_job_pop_active(&jobs_lock, &jobs_cond, &jobs_head, &jobs_tail, &jobs_active);
#ifdef __ANDROID__
        vk_compile_job = j->arg;  // (vk_compile_lock.h)
        vk_wd_job_begin(wd_slot, (void *)j->fn);
#endif
        j->fn(j->arg);
#ifdef __ANDROID__
        vk_wd_job_end(wd_slot);
#endif
        free(j);
        finish_active_job(&jobs_lock, &jobs_head, &jobs_active);
    }
    return NULL;
}

static bool sync_shaders(void) {
    static _Atomic int v = -1;
    int cached = atomic_load_explicit(&v, memory_order_relaxed);
    if (cached < 0) {
        cached = getenv("LARECOMP_SYNC_SHADERS") != NULL ? 1 : 0;
        atomic_store_explicit(&v, cached, memory_order_relaxed);
    }
    return cached != 0;
}

// Shader translation: one dedicated thread (the translator isn't re-entrant - translate.c's RSC2 string ring - and
// translating on the game thread cost up to ~90 ms per frame on entering an area). Compiles go on to the workers.
static pthread_mutex_t translate_lock = PTHREAD_MUTEX_INITIALIZER;  // graphics and compute share translator globals
static Job *tjobs_head, *tjobs_tail;
static pthread_mutex_t tjobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tjobs_cond = PTHREAD_COND_INITIALIZER;
static int tjobs_active;
static void *translator(void *a) {
    (void)a;
#ifdef __ANDROID__
    vk_fp_thread("vk-translate");  // (made from a game thread: its FPCR - device.c vk_fp_host)
    int wd_slot = vk_wd_job_slot("vk-translate");  // (watchdog.c: a job over 10 s is logged)
    t_wd_slot = wd_slot;
#endif
    for (;;) {
        Job *j = mw_job_pop_active(&tjobs_lock, &tjobs_cond, &tjobs_head, &tjobs_tail, &tjobs_active);
#ifdef __ANDROID__
        vk_wd_job_begin(wd_slot, (void *)j->fn);
#endif
        j->fn(j->arg);
#ifdef __ANDROID__
        vk_wd_job_end(wd_slot);
#endif
        free(j);
        finish_active_job(&tjobs_lock, &tjobs_head, &tjobs_active);
    }
    return NULL;
}

#ifdef __ANDROID__
// The warm lane: one thread at nice 10 for what the frame does not wait on - pipelines made ahead (pipeline_prewarm.inc), the
// compute programs warmed at start (compute_warm_*), the learned list's file. The workers above are at the game's own priority,
// four of them on a big phone: a pipeline made while playing took cores from the game. A draw that needs a lane job's pipeline
// steals it (wait_built_job) as it does for the workers' queue, so nothing waits for a nice-10 thread to be scheduled.
// LARECOMP_WARM_LANE=0: no lane (the callers fall back to the workers or do without).
static Job *wjobs_head, *wjobs_tail;
static pthread_mutex_t wjobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wjobs_cond = PTHREAD_COND_INITIALIZER;
static int wjobs_active;
static void *warm_lane(void *a) {
    (void)a;
#ifdef __ANDROID__
    vk_fp_thread("vk-warm");  // (made from a game thread: its FPCR - device.c vk_fp_host)
    int wd_slot = vk_wd_job_slot("vk-warm");  // (watchdog.c: a job over 10 s is logged)
    t_wd_slot = wd_slot;
#endif
    pthread_setname_np(pthread_self(), "vk-warm");
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
#ifdef __ANDROID__
    vk_compile_rank = VK_COMPILE_AHEAD;
#endif
    for (;;) {
        Job *j = mw_job_pop_active(&wjobs_lock, &wjobs_cond, &wjobs_head, &wjobs_tail, &wjobs_active);
#ifdef __ANDROID__
        vk_compile_job = j->arg;  // (vk_compile_lock.h)
        vk_wd_job_begin(wd_slot, (void *)j->fn);
#endif
        j->fn(j->arg);
#ifdef __ANDROID__
        vk_wd_job_end(wd_slot);
#endif
        free(j);
        finish_active_job(&wjobs_lock, &wjobs_head, &wjobs_active);
    }
    return NULL;
}
static pthread_once_t warm_lane_once = PTHREAD_ONCE_INIT;
static bool warm_lane_started;
static void warm_lane_start(void) {
    const char *e = getenv("LARECOMP_WARM_LANE");
    if (e && *e && atoi(e) == 0) return;
    pthread_t t;
    if (pthread_create(&t, NULL, warm_lane, NULL) == 0) {
        pthread_detach(t);
        warm_lane_started = true;
    }
}
// False when there is no lane (off, no thread, or LARECOMP_SYNC_SHADERS): the caller does not make it.
static bool warm_lane_enqueue(void (*fn)(void *), void *arg) {
    if (sync_shaders() || g_inline_steal || atomic_load_explicit(&jobs_abort, memory_order_acquire)) return false;
    pthread_once(&warm_lane_once, warm_lane_start);
    if (!warm_lane_started) return false;
    return mw_job_push(&wjobs_lock, &wjobs_cond, &wjobs_head, &wjobs_tail, fn, arg, false);
}
// What the phone has available (MemAvailable, MB; read at most once a second), for the things made ahead: they wait while it is
// under LARECOMP_WARM_MEM_MB (1280) - an 8 GB phone playing is often not far above that, and a killed game learns nothing.
static uint32_t warm_mem_avail_mb(void) {
    static _Atomic uint64_t at_ns;
    static _Atomic uint32_t mb = UINT32_MAX;
    uint64_t now = plat_now_ns(), last = atomic_load_explicit(&at_ns, memory_order_relaxed);
    if (last && now - last < 1000000000ull) return atomic_load_explicit(&mb, memory_order_relaxed);
    atomic_store_explicit(&at_ns, now, memory_order_relaxed);
    uint32_t v = UINT32_MAX;
    FILE *f = fopen("/proc/meminfo", "re");
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "MemAvailable:", 13)) { v = (uint32_t)(atoll(line + 13) / 1024); break; }
        fclose(f);
    }
    atomic_store_explicit(&mb, v, memory_order_relaxed);
    return v;
}
static uint32_t warm_mem_floor_mb(void) {
    static uint32_t floor_mb = UINT32_MAX;
    if (floor_mb == UINT32_MAX) {
        const char *e = getenv("LARECOMP_WARM_MEM_MB");
        floor_mb = e && *e ? (uint32_t)strtoul(e, NULL, 10) : 1280u;
    }
    return floor_mb;
}
static bool warm_lane_busy(void) {
    pthread_mutex_lock(&wjobs_lock);
    bool busy = wjobs_head || wjobs_active;
    pthread_mutex_unlock(&wjobs_lock);
    return busy;
}
#endif

static bool jobs_all_idle(bool but_pipes) {  // (but_pipes: helpers in a pipeline's build don't count)
    pthread_mutex_lock(&jobs_lock);
    pthread_mutex_lock(&tjobs_lock);
    bool idle = !jobs_head && jobs_active == 0 && !tjobs_head && tjobs_active == 0 && atomic_load(&g_helpers_active) <= (but_pipes ? atomic_load(&g_helpers_pipe) : 0);
    pthread_mutex_unlock(&tjobs_lock);
    pthread_mutex_unlock(&jobs_lock);
#ifdef __ANDROID__
    if (idle) idle = !warm_lane_busy();
#endif
    return idle;
}

static _Atomic uint64_t stat_meta_hits, stat_meta_misses;
#ifdef __ANDROID__
static VkWarmInlineBudget warm_budget = {.frame = ~0ull};
static uint64_t warm_budget_fps_frame = ~0ull;
static bool warm_budget_env_checked, warm_budget_env_override;
static uint64_t warm_budget_env_ns;
static bool warm_burst_env_checked;
static uint64_t warm_burst_ns;
static uint64_t warm_burst_prev_scene;
static uint64_t warm_burst_until_frame;
static _Atomic uint64_t stat_warm_prog_hits, stat_warm_pipe_hits, stat_warm_pipe_misses;
static inline void warm_inline_budget_refresh(uint64_t frame) {
    if (!warm_budget_env_checked) {
        warm_budget_env_checked = true;
        warm_budget_env_override = vk_warm_inline_parse_env_ns(getenv("LARECOMP_INLINE_WARM_US"), &warm_budget_env_ns);
    }
    if (!warm_burst_env_checked) {
        warm_burst_env_checked = true;
        const char *be = getenv("LARECOMP_WARM_BURST_US");
        uint64_t bns = 16000ull * 1000ull;  /* 16 ms bounded transition burst for CACHE_ONLY warm hits */
        if (be && *be) (void)vk_warm_inline_parse_env_ns(be, &bns);
        warm_burst_ns = bns;
    }
    if (!g_vk.pipe_cache_ctrl) {
        warm_budget.limit_ns = 0;
        return;
    }
    if (warm_budget_env_override) {
        warm_budget.limit_ns = warm_budget_env_ns;
    } else if (frame != warm_budget_fps_frame || !warm_budget.limit_ns) {
        extern bool framepace_on(void);
        extern int framepace_target(void);
        warm_budget_fps_frame = frame;
        int target_fps = framepace_on() ? framepace_target() : 30;
        warm_budget.limit_ns = (uint64_t)vk_warm_inline_default_us(target_fps) * 1000ull;
    }
}
#endif

static void jobs_drain(void) {
#ifdef __ANDROID__
    WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, 0);  // (freeze watchdog)
#endif
    atomic_store_explicit(&jobs_abort, true, memory_order_release);
    pthread_mutex_lock(&build_done_lock);
    // (a helper hung in the driver's compiler would hold a return to the start screen for ever: past the ceiling it is left
    // behind. vk_exec_reset keeps a pipeline still building, and its program; one translating reads the game's memory)
    const uint64_t t0 = SDL_GetTicksNS();
    const int64_t max_ns = build_wait_max_ns();
    while (!jobs_all_idle(false)) {
        if (max_ns && SDL_GetTicksNS() - t0 > (uint64_t)max_ns && jobs_all_idle(true)) {
            LOG("[vk] reboot: %d pipeline builds still in the driver, left behind\n", atomic_load(&g_helpers_pipe));
            break;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec++;
        pthread_cond_timedwait(&build_done_cond, &build_done_lock, &ts);
    }
    pthread_mutex_unlock(&build_done_lock);
    atomic_store_explicit(&jobs_abort, false, memory_order_release);
#ifdef __ANDROID__
    vk_wd_leave(wm);
#endif
}

static void enqueue_job_ex(pthread_mutex_t *lock, pthread_cond_t *cond, Job **head, Job **tail,
                           void (*fn)(void *), void *arg, bool urgent) {
    if (!mw_job_push(lock, cond, head, tail, fn, arg, urgent)) {
        fn(arg);
        return;
    }
    if (urgent) {
        pthread_mutex_lock(&build_done_lock);
        pthread_cond_broadcast(&build_done_cond);
        pthread_mutex_unlock(&build_done_lock);
    }
}

static Job *steal_job(pthread_mutex_t *lock, Job **head, Job **tail, const void *arg) {
    return mw_job_steal(lock, head, tail, arg);
}

static pthread_once_t translator_once = PTHREAD_ONCE_INIT;
static bool translator_started;
static void start_translator(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, translator, NULL) == 0) {
        pthread_detach(t);
        translator_started = true;
    }
}

static pthread_once_t workers_once = PTHREAD_ONCE_INIT;
static bool workers_ok;
static void start_workers(void) {
    // first entry into an area builds dozens of pipelines at once: use most of the CPU (draws wait for them)
    int cores = SDL_GetNumLogicalCPUCores();
    int n = cores - 4;
#ifdef __ANDROID__
    n = cores / 2;
    if (n > 4) n = 4;  // leave CPU capacity for the game and Vulkan translation
    if (vk_compile_lock_on()) n += 3;  // (those that stand in line for the driver: vk_compile_lock.h)
#endif
    const char *workers = getenv("LARECOMP_SHADER_WORKERS");
    if (workers) n = atoi(workers);
    if (n < 1) n = 1;
    if (n > 16) n = 16;
    for (int i = 0; i < n; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, worker, NULL) == 0) {
            pthread_detach(t);
            pthread_mutex_lock(&jobs_lock);
            jobs_workers++;
            pthread_mutex_unlock(&jobs_lock);
        }
    }
    pthread_mutex_lock(&jobs_lock);
    jobs_started = true;
    workers_ok = jobs_workers > 0;
    pthread_mutex_unlock(&jobs_lock);
}

static void run_translate_ex(void (*fn)(void *), void *arg, bool urgent) {
    if (sync_shaders() || g_inline_steal) { fn(arg); return; }
    pthread_once(&translator_once, start_translator);
    if (!translator_started) { fn(arg); return; }
    enqueue_job_ex(&tjobs_lock, &tjobs_cond, &tjobs_head, &tjobs_tail, fn, arg, urgent);
}

static void compile_program(void *arg);
static void run_job_ex(void (*fn)(void *), void *arg, bool urgent) {
    if (sync_shaders() || g_inline_steal) { fn(arg); return; }
#ifdef __ANDROID__
    // (one pipeline at a time: a hundred of them were in the queue before the programs, and the ground's came 10 s late)
    if (fn == compile_program && vk_compile_lock_on()) urgent = true;
#endif
    pthread_once(&workers_once, start_workers);
    if (!workers_ok) { fn(arg); return; }
    enqueue_job_ex(&jobs_lock, &jobs_cond, &jobs_head, &jobs_tail, fn, arg, urgent);
}

static bool enqueue_job(void (*fn)(void *), void *arg, bool idle_only) {
    if (sync_shaders() || g_inline_steal) {
        if (idle_only) return false;
        fn(arg);
        return true;
    }
    if (!idle_only) {
        run_job_ex(fn, arg, false);
        return true;
    }
    pthread_once(&workers_once, start_workers);
    Job *j = malloc(sizeof *j);
    if (!j) return false;
    j->fn = fn; j->arg = arg; j->next = NULL;
    pthread_mutex_lock(&jobs_lock);
    if (jobs_head || jobs_active >= jobs_workers || atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        pthread_mutex_unlock(&jobs_lock);
        free(j);
        return false;
    }
    if (jobs_tail) jobs_tail->next = j; else jobs_head = j;
    jobs_tail = j;
    pthread_cond_signal(&jobs_cond);
    pthread_mutex_unlock(&jobs_lock);
    return true;
}

static void run_job(void (*fn)(void *), void *arg) { run_job_ex(fn, arg, false); }

// Render-thread-only helper so LARECOMP_SYNC_SHADERS synchronous execution also sets WD_R_BUILD_WAIT.
static void render_dispatch_program(void (*fn)(void *), void *arg, bool urgent, bool to_translator, uint64_t wd_arg) {
#ifdef __ANDROID__
    if (sync_shaders() && !g_inline_steal) {
        WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, wd_arg);
        if (to_translator) run_translate_ex(fn, arg, urgent);
        else run_job_ex(fn, arg, urgent);
        vk_wd_leave(wm);
        return;
    }
#else
    (void)wd_arg;
#endif
    if (to_translator) run_translate_ex(fn, arg, urgent);
    else run_job_ex(fn, arg, urgent);
}

// A skipped draw is lost for good when its target is built once and kept: BOTW's terrain height array (1024x1024x8,
// each layer drawn once from the one before - the first draw of that shader skipped left layer 3 and all after it
// empty: no ground on the plateau). Draws into arrays, cubemaps, 3D textures and mipmapped targets wait for their
// shader and pipeline instead (LARECOMP_WAIT_PERSISTENT=0: skip them like the rest).
static uint64_t stat_build_wait_ns;
static _Atomic uint64_t boot_build_wait_ns, stat_build_wait_max_ns, stat_build_waits, stat_stolen_jobs;

static void account_build_wait(uint64_t dt) {
    stat_build_wait_ns += dt;
    bench_add(BP_BUILD_WAIT_NS, dt);
    atomic_fetch_add_explicit(&boot_build_wait_ns, dt, memory_order_relaxed);
    atomic_fetch_add_explicit(&stat_build_waits, 1, memory_order_relaxed);
    uint64_t cur = atomic_load_explicit(&stat_build_wait_max_ns, memory_order_relaxed);
    while (dt > cur && !atomic_compare_exchange_weak_explicit(&stat_build_wait_max_ns, &cur, dt,
                                                             memory_order_relaxed, memory_order_relaxed)) {}
}

void vk_shader_build_report(const char *where) {
    uint64_t wns = atomic_exchange_explicit(&boot_build_wait_ns, 0, memory_order_relaxed);
    uint64_t wmax = atomic_exchange_explicit(&stat_build_wait_max_ns, 0, memory_order_relaxed);
    uint64_t waits = atomic_exchange_explicit(&stat_build_waits, 0, memory_order_relaxed);
    uint64_t stolen = atomic_exchange_explicit(&stat_stolen_jobs, 0, memory_order_relaxed);
    LOG("[vk] shader-build (%s): wait %.2f ms (max %.2f ms, %llu waits, %llu stolen), live %d progs / %d gpipes\n",
        where ? where : "?", wns / 1e6, wmax / 1e6, (unsigned long long)waits, (unsigned long long)stolen,
        atomic_load(&live_programs), atomic_load(&live_gpipes));
    uint64_t hits = atomic_exchange_explicit(&stat_meta_hits, 0, memory_order_relaxed);
    uint64_t misses = atomic_exchange_explicit(&stat_meta_misses, 0, memory_order_relaxed);
    if (hits || misses)
        LOG("[vk] shader-meta (%s): %llu hits / %llu misses\n", where ? where : "?",
            (unsigned long long)hits, (unsigned long long)misses);
#ifdef __ANDROID__
    warm_report(where);
    uint64_t wprog = atomic_exchange_explicit(&stat_warm_prog_hits, 0, memory_order_relaxed);
    uint64_t wpipe_h = atomic_exchange_explicit(&stat_warm_pipe_hits, 0, memory_order_relaxed);
    uint64_t wpipe_m = atomic_exchange_explicit(&stat_warm_pipe_misses, 0, memory_order_relaxed);
    if (wprog || wpipe_h || wpipe_m)
        LOG("[vk] warm-cache fastpath (%s): prog %llu hits, pipe %llu hits / %llu misses\n",
            where ? where : "?", (unsigned long long)wprog, (unsigned long long)wpipe_h, (unsigned long long)wpipe_m);
    ShaderPack *spk = vk_shader_pack_global();
    if (spk) {
        ShaderPackStats pst;
        shader_pack_get_stats(spk, &pst);
        LOG("[shader-pack] (%s): spv=%u fp16=%u smeta=%u hits(spv=%llu fp16=%llu smeta=%llu) misses=%llu stores=%llu dedup=%llu crc_err=%llu size=%.2f MiB\n",
            where ? where : "?", pst.count_spv, pst.count_fp16, pst.count_smeta,
            (unsigned long long)pst.hits_spv, (unsigned long long)pst.hits_fp16, (unsigned long long)pst.hits_smeta,
            (unsigned long long)pst.misses, (unsigned long long)pst.stores, (unsigned long long)pst.dedup_skips,
            (unsigned long long)pst.crc_errors, pst.file_bytes / 1048576.0);
    }
    PipeManifest *pm = vk_pipe_manifest_global();
    if (pm) {
        LOG("[pipe-manifest] (%s): count=%u uncompiled=%u epoch=%08x\n",
            where ? where : "?", pipe_manifest_count(pm), pipe_manifest_count_uncompiled(pm, false), pm->cur_epoch);
    }
#endif
}

static void wait_built_job(_Atomic int *state, _Atomic int *urgent_flag, void *steal_arg, uint64_t wd_arg) {
    if (atomic_load_explicit(state, memory_order_acquire)) return;
    // Safety ceiling so a hung driver compiler (e.g. Mali-G925) skips that draw instead of freezing forever
    // (build_wait_max_ns; never inside the driver here where inline_builds_ok says no)
    const int64_t max_ns = build_wait_max_ns();
    const bool inl = inline_builds_ok();
    static _Atomic int *stuck[16];
    static int nstuck;
    if (max_ns > 0) {
        for (int i = 0; i < nstuck; i++)
            if (stuck[i] == state) return;  // (timed out before and still building: skipped until state != 0)
        if (wd_arg && stuck_per_shader() && stuck_shader(wd_arg)) return;  // (another build of that shader did)
    }
#ifdef __ANDROID__
    WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, wd_arg);  // (freeze watchdog; covers stolen inline builds too)
#endif
    uint64_t t0 = plat_now_ns();
    bool urg = urgent_shaders_on();
    if (urg && urgent_flag) atomic_store_explicit(urgent_flag, 1, memory_order_relaxed);
    bool helped = false;  // (a helper runs the job taken over, and what it starts: nothing more to take here)
#ifdef __ANDROID__
    vk_compile_wait_for(steal_arg);  // (one a worker or the lane is at already)
#endif
    while (!atomic_load_explicit(state, memory_order_acquire)) {
        if (urg && steal_arg && !helped) {
            Job *j = steal_job(&jobs_lock, &jobs_head, &jobs_tail, steal_arg);
            if (!j && urgent_flag) j = steal_job(&tjobs_lock, &tjobs_head, &tjobs_tail, steal_arg);
#ifdef __ANDROID__
            if (!j) j = steal_job(&wjobs_lock, &wjobs_head, &wjobs_tail, steal_arg);  // (the warm lane's: nice 10)
#endif
            if (j && !inl && build_helper_start(j->fn, j->arg)) {  // (never inside the driver here)
                atomic_fetch_add_explicit(&stat_stolen_jobs, 1, memory_order_relaxed);
                free(j);
                helped = true;
                continue;
            }
            if (j) {
                atomic_fetch_add_explicit(&stat_stolen_jobs, 1, memory_order_relaxed);
                bool prev_steal = g_inline_steal, prev_rb = g_render_build;
                g_inline_steal = true;
                g_render_build = true;
                j->fn(j->arg);
                g_inline_steal = prev_steal;
                g_render_build = prev_rb;
                free(j);
                continue;
            }
        }
        if (max_ns > 0 && (int64_t)(plat_now_ns() - t0) >= max_ns) {
            LOG("[vk] shader/pipeline build %llx still running after %lld ms: skipping draw instead of hanging\n",
                (unsigned long long)wd_arg, (long long)((plat_now_ns() - t0) / 1000000ll));
            if (wd_arg && stuck_per_shader()) stuck_add(wd_arg, state);
            else stuck[nstuck < 16 ? nstuck++ : 15] = state;
#ifdef __ANDROID__
            helper_release();
#endif
            break;
        }
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 1000000;
        if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
        pthread_mutex_lock(&build_done_lock);
        if (!atomic_load_explicit(state, memory_order_acquire))
            pthread_cond_timedwait(&build_done_cond, &build_done_lock, &until);
        pthread_mutex_unlock(&build_done_lock);
    }
    account_build_wait(plat_now_ns() - t0);
#ifdef __ANDROID__
    vk_compile_wait_for(NULL);
    vk_wd_leave(wm);
#endif
}
static bool rt_is_persistent(NvnTexture *t) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_WAIT_PERSISTENT") || atoi(getenv("LARECOMP_WAIT_PERSISTENT"));
    return on && t && (t->levels > 1 || (t->target != 1 && t->target != 5 && t->target != 7));  // (not 2D / 2D MS / rect)
}
// So is a target drawn into now and then - not in the frame before: the pause menu's background, the world captured
// and blurred once as the menu opens (1280x720 -> 640x360 blur -> colour LUT -> 320x180), its shaders used for the
// first time in that very frame. Skipped, their draws left it black for as long as the menu stayed open. A target drawn
// into every frame redoes a skipped draw the next frame and keeps skipping (no hitch while shaders build). Only passes
// without a depth target wait so (draw_): the 3D scene's (G-buffer, with depth) are new on the world's first frame after
// a loading screen too, and all of their draws waiting there added ~0.4 s of shaders the first time - the menu's chain,
// the LUT and post-processing have no depth. LARECOMP_WAIT_ONE_OFF=0: skip there too (as before).
static bool rt_one_off(NvnTexture *t, uint64_t frame) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_WAIT_ONE_OFF") || atoi(getenv("LARECOMP_WAIT_ONE_OFF"));
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (!on || !t) return false;
    if (!b) return true;  // (never drawn into yet)
    if (b->rt_frame != frame + 1) {  // its first draw this frame: was it drawn into the frame before?
        b->rt_oneoff = b->rt_frame != frame;
        b->rt_frame = frame + 1;
    }
    return b->rt_oneoff;
}
// And a depth map without colour drawn into now and then: BOTW's map of what stands above the ground (192x192, seen from
// above), from which the lighting tells how much of the sky each point sees - less under trees and roofs. The game draws
// it a few times as a save loads and again as Link moves, not while he stands still. Its draws left out while their
// pipelines were being built left it empty until then, and the shade too light (Xclipse 960, a save in Hateno: 24 of the
// 24 draws with Samsung's driver, 19 with RADV). The sun's shadow maps, drawn into every frame, keep skipping: a target
// once drawn into two frames in a row doesn't wait, nor does one at its first use, when nothing tells which it is yet.
// LARECOMP_WAIT_DEPTH_ONCE=0: skip there too (as before).
static bool rt_depth_once(NvnTexture *t, uint64_t frame) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_WAIT_DEPTH_ONCE") || atoi(getenv("LARECOMP_WAIT_DEPTH_ONCE"));
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (!on || !b) return false;
    if (b->rt_frame != frame + 1) {  // its first draw or clear this frame
        if (b->rt_frame && b->rt_frame == frame) b->rt_often = true;
        b->rt_oneoff = b->rt_frame && !b->rt_often;
        b->rt_frame = frame + 1;
    }
    return b->rt_oneoff;
}
// And every draw without a depth target, drawn into each frame or not: post-processing, the final composite and the HUD
// are a few full-screen passes, and one skipped there while its shader built showed the whole frame black - TOTK's
// flashes on new ground (2026-10-25; the first use of each such shader waits once, then the caches have it).
// LARECOMP_WAIT_NO_DEPTH=0: only the one-off ones, as before.
static bool wait_no_depth(void) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_WAIT_NO_DEPTH") || atoi(getenv("LARECOMP_WAIT_NO_DEPTH"));
    return on;
}

// ================================================================== state
typedef struct {
    NvnTexture *color[8];
    NvnTextureView cview[8];
    uint8_t has_cview[8];
    int ncolor;
    NvnTexture *depth;
    NvnTextureView dview;
    uint8_t has_dview;
} RtState;

typedef struct { uint64_t addr, size; } Range;

static struct {
    RtState rt;
    bool rt_dirty;
    NvnProgram *program;
    uint8_t blend[8][8];
    uint32_t channel_mask;
    uint8_t color_state[4], ds[8], ms[0x18], poly[4];
    float poly_offset[3];
    uint32_t attrib[16];
    int nattrib;
    uint32_t stream[16][2];
    int nstream;
    Range vbuf[16], ubuf[6][18], sbuf[6][16];
    uint64_t tex[6][32], img[6][8];
    NvnDescPool *tpool, *spool;
    float viewport[16][4];
    int32_t scissor[16][4];
    float depth_range[16][2];
    float blend_color[4];
    uint32_t stencil_ref[2], stencil_mask[2], stencil_vmask[2];
    bool prim_restart;
    bool depth_clamp;  // nvnCommandBufferSetDepthClamp: shadow casters in front of the near plane still cast (pancaking)
    uint32_t restart_index;
    uint64_t copy_row_stride, copy_image_stride;
} st;

uint32_t nvn_window_origin(void);
uint32_t nvn_depth_mode(void);
bool renderer_origin_lower_left(void) { return nvn_window_origin() == 0; }

// (LARECOMP_VK_PROF) called once per presented frame: frames over 50 ms are logged with where their time went.
// present_ns: time in backend_present's acquire/blit/present.
void vk_prof_frame(uint64_t frame, uint64_t present_ns) {
    if (!prof) return;
    static uint64_t last_t, l_exec, l_wait, l_draws, l_subs;
    uint64_t now = SDL_GetTicksNS();
    if (last_t && now - last_t > 50000000) {
        uint64_t dt = now - last_t, ex = cum_exec - l_exec, wt = cum_wait - l_wait;
        LOG("[hitch] frame %llu: %.0f ms = backend exec %.1f (of which GPU waits %.1f) + present %.1f + other %.1f; %llu draws, "
            "%llu submits, compiles %d pending\n", (unsigned long long)frame, dt / 1e6, ex / 1e6, wt / 1e6, present_ns / 1e6,
            ((double)dt - ex - present_ns) / 1e6, (unsigned long long)(cum_draws - l_draws), (unsigned long long)(cum_submits - l_subs),
            atomic_load(&stat_compiles));
    }
    last_t = now; l_exec = cum_exec; l_wait = cum_wait; l_draws = cum_draws; l_subs = cum_submits;
}

// (hle/benchmark.c) draws skipped and pipelines compiled so far: renderer_stats zeroes its own every few seconds, on
// the thread that asks for these
static uint64_t skipped_before, compiles_before;
uint64_t vk_skipped_total(void) { return skipped_before + stat_skipped; }
uint64_t vk_skipped_building_total(void) { return stat_skipped_building; }
uint64_t vk_compiles_total(void) { return compiles_before + (uint64_t)atomic_load(&stat_compiles); }

const char *renderer_stats(void) {
    static int dumps;
    if (dumps++ < 3) {
        LOG("[vk] command counts:");
        for (int i = 0; i < CMD_COUNT; i++) if (op_counts[i]) LOG(" %d:%llu", i, (unsigned long long)op_counts[i]);
        LOG("\n");
    }
#ifdef __ANDROID__
    if (mali_tile_stats) {
        LOG("[mali-tiles] frame=%llu mrt_passes=%u mrt_color_loads=%u timed_splits=%u mrt_splits=%u deferred_checks=%u\n",
            (unsigned long long)vk_frame_counter(),
            atomic_exchange_explicit(&mali_tiles.mrt_passes, 0, memory_order_relaxed),
            atomic_exchange_explicit(&mali_tiles.mrt_color_loads, 0, memory_order_relaxed),
            atomic_exchange_explicit(&mali_tiles.timed_splits, 0, memory_order_relaxed),
            atomic_exchange_explicit(&mali_tiles.mrt_splits, 0, memory_order_relaxed),
            atomic_exchange_explicit(&mali_tiles.deferrals, 0, memory_order_relaxed));
    }
#endif
    int compiles = atomic_exchange(&stat_compiles, 0);
    compiles_before += (uint64_t)compiles;
    skipped_before += stat_skipped;
    char roaa_buf[96] = "";
    if (g_vk.classic_roaa) {
        uint64_t m1rp = 0, m2m = 0, m2u = 0;
        vk_rp_roaa_merge_stats(&m1rp, &m2m, &m2u);
        snprintf(roaa_buf, sizeof roaa_buf, ", roaa %llu (m1 %llu m2 %llu sp %llu rps %llu/%llu/%llu)",
                 (unsigned long long)stat_roaa_draws, (unsigned long long)stat_roaa_mode1_passes,
                 (unsigned long long)stat_roaa_mode2_passes, (unsigned long long)stat_roaa_subpass_switches,
                 (unsigned long long)m1rp, (unsigned long long)m2m, (unsigned long long)m2u);
    }
    char bar_buf[96] = "";
    int bpos = 0;
    if (g_vk.mali_narrow_barriers)
        bpos += snprintf(bar_buf + bpos, sizeof bar_buf - (size_t)bpos, ", bar narrow %llu elided %llu",
                         (unsigned long long)stat_bar_narrow, (unsigned long long)stat_bar_elided);
    snprintf(stats_text, sizeof stats_text,
             "%llu draws, %llu skipped, %llu passes, %llu dispatches (%llu chained), %llu flushes, wait %.0fms, compile %d (waited %.0fms), fbcopy %llu (read %llu, breaks %llu%s%s), upload %.1fMB, binds %llu pipe %llu sets",
             (unsigned long long)stat_draws, (unsigned long long)stat_skipped, (unsigned long long)stat_passes,
             (unsigned long long)stat_dispatches, (unsigned long long)stat_dchained, (unsigned long long)stat_flushes, (double)stat_wait_ns / 1e6,
             compiles, (double)stat_build_wait_ns / 1e6, (unsigned long long)stat_feedback_copies, (unsigned long long)stat_feedback_reads, (unsigned long long)stat_inplace_breaks, roaa_buf, bar_buf, (double)stat_upload_bytes / 1048576.0,
             (unsigned long long)stat_pipe_binds, (unsigned long long)stat_set_binds);
    stat_feedback_copies = stat_feedback_reads = stat_inplace_breaks = stat_upload_bytes = stat_build_wait_ns = stat_pipe_binds = stat_set_binds = 0;
    stat_roaa_draws = stat_roaa_mode1_passes = stat_roaa_mode2_passes = stat_roaa_subpass_switches = 0;
    if (getenv("LARECOMP_LOG_CBUF_BYTES")) {
        LOG("[cbuf] fixed %llu x %.1f KB, dynamic %llu x %.1f KB; copied %.1f MB; in place, patched %llu\n",
            (unsigned long long)stat_cb_n[0], stat_cb_n[0] ? stat_cb_bytes[0] / 1024.0 / stat_cb_n[0] : 0,
            (unsigned long long)stat_cb_n[1], stat_cb_n[1] ? stat_cb_bytes[1] / 1024.0 / stat_cb_n[1] : 0,
            stat_cb_copied / 1048576.0, (unsigned long long)stat_cbwin);
        stat_cb_bytes[0] = stat_cb_bytes[1] = stat_cb_n[0] = stat_cb_n[1] = stat_cb_copied = stat_cbwin = 0;
    }
    {   // (GPU memory in use, every heap, and the game's textures with an image)
        VmaBudget bud[VK_MAX_MEMORY_HEAPS];
        vmaGetHeapBudgets(g_vk.vma, bud);
        const VkPhysicalDeviceMemoryProperties *mp;
        vmaGetMemoryProperties(g_vk.vma, &mp);
        uint64_t used = 0;
        for (uint32_t i = 0; i < mp->memoryHeapCount; i++) used += bud[i].usage;
        extern int vk_texture_count(void);
        size_t n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, ", gpu mem %.0fMB, %d textures", (double)used / 1048576.0, vk_texture_count());
        if (vk_low_ram()) {  // (their guest bytes: in RAM or swap next to the images, unless discarded - textures.c)
            extern uint64_t vk_texture_guest_bytes(uint64_t *discarded);
            uint64_t disc = 0, g = vk_texture_guest_bytes(&disc);
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " (guest %.0fMB, discarded %.0fMB)", g / 1048576.0, disc / 1048576.0);
            static int calls;
            if (calls++ % 10 == 5) {  // (what the GPU memory holds, every ~20 s)
                extern int vk_live_counts(char *out, int cap);
                char vk[768] = "";
                vk_live_counts(vk, sizeof vk);
                LOG("[vk] low RAM: %s\n", vk);
            }
        }
    }
    {
        extern void vk_alias_stats(void);
        vk_alias_stats();
    }
    if (prof) {
        prof_up = prof_up_ns;
        prof_up_ns = 0;
        size_t n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | gpu %.0f cpu exec %.0f draw %.0f (pre %.0f key %.0f dyn %.0f sets %.0f tex %.0f (upload %.0f) vtx %.0f) submit %.0f ms",
                 prof_gpu / 1e6, prof_exec / 1e6, prof_draw / 1e6, prof_pre / 1e6, prof_key / 1e6, prof_dyn / 1e6, prof_sets / 1e6,
                 prof_tex / 1e6, prof_up / 1e6, prof_vtx / 1e6, prof_submit / 1e6);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | sets: driver %.0f cbuf %.0f ms, cache %llu hits %llu misses",
                 prof_dsw / 1e6, prof_cbuf / 1e6, (unsigned long long)prof_set_hits, (unsigned long long)prof_set_miss);
        prof_dsw = prof_cbuf = prof_set_hits = prof_set_miss = 0;
        extern uint64_t prof_tex_checks, prof_tex_samples, prof_tex_full, prof_tex_full_bytes, prof_tex_dyn;
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | tex checks %llu samples %llu full %llu (%.1f MB, dynamic %llu)",
                 (unsigned long long)prof_tex_checks, (unsigned long long)prof_tex_samples, (unsigned long long)prof_tex_full,
                 prof_tex_full_bytes / 1048576.0, (unsigned long long)prof_tex_dyn);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | restarts: in-place %u feedback %u unbound %u targets %u",
                 prof_dirty[0], prof_dirty[1], prof_dirty[2], prof_dirty[3]);
        {
            extern uint64_t g_tex_drain_ns, g_tex_drains;  // (objects.c register_texture, LARECOMP_SLOT_DRAIN=1)
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | slot drains %llu (%.0f ms)",
                     (unsigned long long)__atomic_exchange_n(&g_tex_drains, 0, __ATOMIC_RELAXED),
                     __atomic_exchange_n(&g_tex_drain_ns, 0, __ATOMIC_RELAXED) / 1e6);
        }
        memset(prof_dirty, 0, sizeof prof_dirty);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | pass ends:");
        for (int l = 0; l < 4096; l++)
            if (prof_end_line[l] > 20) { n = strlen(stats_text); snprintf(stats_text + n, sizeof stats_text - n, " %d:%u", l, prof_end_line[l]); }
        memset(prof_end_line, 0, sizeof prof_end_line);
        n = strlen(stats_text);
        snprintf(stats_text + n, sizeof stats_text - n, " | views created %llu | counters gpu %llu | pace %s, %llu frames over", (unsigned long long)prof_views_created,
                 (unsigned long long)stat_counters_gpu, pace_slow ? "30" : "60", (unsigned long long)stat_pace_over);
        stat_counters_gpu = stat_pace_over = 0;
        {
            extern uint64_t prof_vc_hits, prof_vc_bypass, prof_vc_copied, prof_vc_queries, prof_vc_scan_pages, prof_vc_scan_ns;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n,  " | vcache %llu hit %llu in place %.1f MB copied, %llu queries %.2f ms, %llu pages written",
                     (unsigned long long)prof_vc_hits, (unsigned long long)prof_vc_bypass, prof_vc_copied / 1048576.0,
                     (unsigned long long)prof_vc_queries, prof_vc_scan_ns / 1e6, (unsigned long long)prof_vc_scan_pages);
            prof_vc_hits = prof_vc_bypass = prof_vc_copied = prof_vc_queries = prof_vc_scan_pages = prof_vc_scan_ns = 0;
            extern uint64_t prof_tex_watch_skips;
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, " | tex unwritten %llu", (unsigned long long)prof_tex_watch_skips);
            prof_tex_watch_skips = 0;
        }
        pthread_mutex_lock(&wait_tab_lock);
        for (int i = 0; i < 12 && wait_tab[i].why; i++) {
            n = strlen(stats_text);
            snprintf(stats_text + n, sizeof stats_text - n, "%s%s %llux %.0f ms", i ? "," : " | waits:", wait_tab[i].why,
                     (unsigned long long)wait_tab[i].n, wait_tab[i].ns / 1e6);
        }
        memset(wait_tab, 0, sizeof wait_tab);
        pthread_mutex_unlock(&wait_tab_lock);
        prof_views_created = 0;
        prof_tex_checks = prof_tex_samples = prof_tex_full = prof_tex_full_bytes = prof_tex_dyn = 0;
        prof_exec = prof_draw = prof_sets = prof_vtx = prof_submit = prof_pre = prof_key = prof_dyn = prof_tex = prof_up = prof_gpu = 0;
    }
    stat_draws = stat_skipped = stat_passes = stat_dispatches = stat_dchained = stat_flushes = stat_wait_ns = 0;
    {
        extern void vk_texture_trace_tick(void);
        vk_texture_trace_tick();
    }
    return stats_text;
}

// Baked state changes and pass restarts invalidate the last pipeline; dynamic state does not.
static bool pipeline_dirty = true;
static uint64_t vi_gen = 1;

static void st_defaults(void) {
    pipeline_dirty = true;
    vi_gen++;
    memset(&st, 0, sizeof st);
    for (int i = 0; i < 16; i++) {
        st.viewport[i][2] = 1280; st.viewport[i][3] = 720;
        st.scissor[i][2] = 16384; st.scissor[i][3] = 16384;
        st.depth_range[i][1] = 1.0f;
    }
    st.channel_mask = 0xFFFFFFFF;
    st.stencil_mask[0] = st.stencil_mask[1] = 0xFF;
    st.stencil_vmask[0] = st.stencil_vmask[1] = 0xFF;
    st.ds[1] = 1; st.ds[2] = 2;
    st.poly[1] = 1; st.poly[2] = 2;
    for (int i = 0; i < 8; i++) { st.blend[i][1] = 2; st.blend[i][2] = 1; st.blend[i][3] = 2; st.blend[i][4] = 1; st.blend[i][5] = 1; st.blend[i][6] = 1; }
}

#ifdef __ANDROID__
static bool structure_on(void);
static bool qcom_no_switch(void);
static bool cbwin_wanted(void);
static void init_mali_tile_split(void) {
    extern bool vk_async_on(void);
    bool defer = false;
    const char *split_us = getenv("LARECOMP_VK_SPLIT_US");
    mali_tile_stats = vk_compat_parse_env_bool(getenv("LARECOMP_MALI_TILE_SPLIT"), &defer) && vk_driver_is_mali();
    mali_tile_split = mali_tile_stats && defer && !split_us && vk_async_on();
    if (mali_tile_stats) {
        LOG("[mali-tiles] policy=%s explicit_split=%d rendering=%s\n",
            mali_tile_split ? "defer" : "baseline", split_us != NULL, g_vk.dyn_render ? "dynamic" : "classic");
    }
}

static _Atomic bool heap_place_done;  // vk_heap_place has answered: gcopy_mode and gwin_mode are the game's
static bool gmem_miss_log_on(void) {
    static _Atomic int off = -1;
    int v = atomic_load_explicit(&off, memory_order_relaxed);
    if (v < 0) {
        v = getenv("LARECOMP_NO_GMISS") != NULL ? 1 : 0;
        atomic_store_explicit(&off, v, memory_order_relaxed);
    }
    return gcopy_mode && v == 0;
}
#endif

#ifdef __ANDROID__
static void init_pipe_manifest_from_exec(void);
#endif
void vk_exec_init(void) {
    prof = getenv("LARECOMP_VK_PROF") != NULL;
#ifdef __ANDROID__
    extern void vk_memfd_probe(void);
    vk_memfd_probe();  // (LARECOMP_MEMFD_PROBE=1: memfd_probe.c)
    init_mali_tile_split();
    gcopy_mode = !g_vk.host_import && !getenv("LARECOMP_VK_NO_GCOPY");
    if (gcopy_mode) LOG("[vk] no heap import: shader global memory through CPU copies\n");
    bool trim = false;
    mali_transient_trim = vk_compat_parse_env_bool(getenv("LARECOMP_MALI_TRANSIENT_TRIM"), &trim) &&
                          trim && vk_driver_is_mali();
    if (mali_transient_trim) LOG("[mali-ring] periodic trim enabled\n");
    // (for good, without placed memory: the vertex cache and the texture checks fed by write tracking - vc_flush)
    // (nor with an exported file to map there: vk_heap_place turns it on if that fails)
    extern bool vk_heap_file_asked(void);
    if (gcopy_mode && !g_vk.map_placed && !vk_heap_file_asked()) plat_write_tracking_enable(HEAP_BASE, HEAP_BASE + HEAP_MAX);
    structure_on();
    qcom_no_switch();
    cbwin_wanted();
    gmem_miss_log_on();
#ifdef __ANDROID__
    if (vk_shader_pack_init()) {
        VkPrecompileEnv env;
        vk_exec_get_precompile_env(&env);
        shader_pack_set_tag(vk_shader_pack_global(), env.pack_tag);
    }
    init_pipe_manifest_from_exec();
#endif
#endif
    if (prof) {
        prof_up_ns = 0;
        VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = SUBS * 2};
        if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &prof_qp) != VK_SUCCESS) prof_qp = VK_NULL_HANDLE;
    }
    st_defaults();
}

void renderer_texture_scale(NvnTexture *t, float *sx, float *sy);
bool renderer_texture_presented(NvnTexture *t);
bool renderer_texture_first_write(NvnTexture *t);
bool renderer_texture_level_fresh(NvnTexture *t);
bool renderer_texture_frame_fresh(NvnTexture *t);
void renderer_texture_mark_presented(NvnTexture *t);
uint64_t renderer_present_count(void);
void renderer_save_texture_tex(TexBackend *b, const char *path);
static float pass_sx = 1, pass_sy = 1;
static float vp_sx = 1, vp_sy = 1, vp_ox = 0, vp_oy = 0;
static float tex_sc[2][64][2];
static uint32_t tex_wh[2][64][2];

// ================================================================== render passes
static VkFormat pass_color[8], pass_depth, pass_stencil;
static uint32_t pass_ncolor, pass_samples = 1, pass_w, pass_h;
static int debug_pass_no;

// Redundant-state filter: what draw() last set in the current command buffer, so unchanged pipeline binds, dynamic
// state and vertex / index buffer binds are not recorded again (a draw used to issue ~20 vkCmd* calls; most repeat the
// previous draw's). Forgotten (ss_forget) whenever something else may have recorded state: a new command buffer, a new
// render pass (present, ImGui, post-processing and copies all run between game passes) and the clear pipeline.
// Descriptor sets are not filtered: every draw writes new ones (sharing identical sets within a submission was tried:
// a third matched, but comparing them cost more than allocating and writing them on NVIDIA).
// LARECOMP_VK_STATE_FILTER=0: every draw sets everything, as before.
enum { SS_PIPE = 1 << 0, SS_DT = 1 << 1, SS_DW = 1 << 2, SS_DOP = 1 << 3, SS_STEN = 1 << 4, SS_SFACE0 = 1 << 5, SS_SFACE1 = 1 << 6,
       SS_BC = 1 << 7, SS_CULL = 1 << 8, SS_FF = 1 << 9, SS_TOPO = 1 << 10, SS_PRE = 1 << 11, SS_DBE = 1 << 12, SS_DB = 1 << 13,
       SS_VP = 1 << 14, SS_SC = 1 << 15, SS_IB = 1 << 16, SS_SETS = 1 << 17, SS_VI = 1 << 18 };
static struct {
    uint32_t known;  // SS_* bits: the value below is what the command buffer has
    uint32_t vb_known;  // per vertex binding
    VkPipeline pipe;
    VkBool32 dt, dw, sten, pre, dbe;
    VkCompareOp dop;
    uint32_t sface[2][7];  // fail, pass, depth fail, compare, compare mask, write mask, reference
    float bc[4], db[3];
    VkCullModeFlags cull;
    VkFrontFace ff;
    VkPrimitiveTopology topo;
    VkViewport vp;
    VkRect2D sc;
    VkBuffer ib; VkDeviceSize io; VkIndexType it;
    VkBuffer vb[17]; VkDeviceSize vo[17];
    VkPipelineLayout layout; VkDescriptorSet sets[2];  // (SS_SETS: the graphics sets bound and their layout,
    uint32_t ndyn, dyn[64];                             // and their dynamic uniform buffer offsets)
    uint64_t vi_gen;
    uint32_t vi_mask;
} ss;
static int ss_on = -1;
static void ss_forget(void) { ss.known = 0; ss.vb_known = 0; }
static bool ss_enabled(void) {
    if (ss_on < 0) { const char *e = getenv("LARECOMP_VK_STATE_FILTER"); ss_on = !e || atoi(e) != 0; }
    return ss_on;
}
// true: the state must be recorded (and is remembered as known)
static inline bool ss_need(uint32_t bit, bool same) {
    if (ss_on && (ss.known & bit) && same) return false;
    ss.known |= bit;
    return true;
}

// ---- write-backs: GPU results the game's CPU reads from the texture's own memory
// On the Switch a render target's texels land in its memory, and BOTW reads some back on the CPU: the depth bounds
// it reduces on the GPU down to 3x3 (RGBA16F, view-space depth per screen region, read by f_10120fdc4 - shadow
// cascade fitting, most likely). We render into Vulkan images only, so the CPU read stale memory. Tiny color
// targets (one level, unscaled, up to WB_MAX bytes) are copied out at the end of their pass and swizzled into guest
// memory once the GPU is done (cq_resolve_done / each present). LARECOMP_NO_WRITEBACK=1: off;
// LARECOMP_LOG_WRITEBACK=1 (or =<width>): the targets.
static uint64_t wb_max(void) {  // (LARECOMP_WRITEBACK_MAX=<bytes>: a larger limit, for finding other read-backs)
    static uint64_t m;
    if (!m) { const char *e = getenv("LARECOMP_WRITEBACK_MAX"); m = e ? strtoull(e, NULL, 0) : 4096; }
    return m;
}
#define WB_MAX wb_max()
// Linear render targets (NVN flag 0x40, rows nvn_linear_rt_pitch apart; or 0x10, at the texture's stride) are
// written back whatever their size up to a slot: BOTW's terrain height tiles (8 levels of 256x256 R16) are drawn on
// the GPU and read by the CPU's height queries (f_100f841cc) - the feet's placement on the terrain (f_100d1a080) put
// Link and the NPCs into the ground without them. LARECOMP_WB_LINEAR=0: off. Up to 1 MB: a 512x512 RGBA8 linear
// target (1 MB, at 3e8449000 in a 1.9.0 run) the CPU reads to place the ground's fallen leaves was left out at 512 KB -
// it read zeros, and leaf patches came and went on any ground around Link (#168, 2026-11-03).
#define WB_LINEAR_MAX (1024u * 1024)
#define WB_SLOT (WB_MAX > WB_LINEAR_MAX ? WB_MAX : WB_LINEAR_MAX)
// Two pools of slots: WB_SMALL of WB_MAX bytes for the small targets, WB_BIG of WB_SLOT for the linear ones (the terrain
// heights). A 1.9.0 frame queues ~30 write-backs (1x1 to 24x24: exposure, depth bounds, the feet's 1x1 targets) and 32
// slots of 512 KB each - all of them sized for a terrain tile - were full every frame once its previous one was still
// on the GPU: the CPU waited for the GPU ~12 times a second, and the game stuttered (2026-10-27, 8,700 waits in 20
// minutes). Now four frames of small ones fit, in about as much memory as before.
#define WB_SMALL 128
#define WB_BIG 32
#define WB_SLOTS (WB_SMALL + WB_BIG)
typedef struct { uint64_t seq, addr, pitch, off, order; uint32_t wb, hb, bpb, bh, fmt, size; bool busy; } WbEntry;  // (pitch: linear rows, 0: block-linear; off, size: its slot in wb_buf; order: when queued)
static WbEntry wb_ent[WB_SLOTS];
static int wb_next_small, wb_next_big;
static uint64_t wb_order;
static VkBuffer wb_buf;
static VmaAllocation wb_mem;
static uint8_t *wb_ptr;
static pthread_mutex_t wb_lock = PTHREAD_MUTEX_INITIALIZER;
static NvnTexture *wb_pass[8];
static int wb_npass;
static uint64_t stat_wb, stat_wb_dropped;
// The submission of the latest write-back queued: the sync lag's wait covers it (objects.c nvnSyncWait) - the CPU reads
// these right after that wait (the terrain heights the feet stand on, the water's colour), so they must have landed
static _Atomic uint64_t g_wb_seq;
uint64_t vk_last_writeback_seq(void) { return atomic_load(&g_wb_seq); }

static bool wb_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_NO_WRITEBACK") == NULL;
    return on;
}

static bool wb_eligible(NvnTexture *t, TexBackend *b, uint32_t lv) {
    if (!wb_on() || !t || !b || lv || t->depth > 1 || t->levels > 1 || t->layout.layers > 1 || b->samples > 1) return false;
    if (!(b->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || b->width != t->width || b->height != t->height) return false;
    const FormatInfo *fi = t->layout.fmt;
    if (!fi || !fi->bpb || fi->bw != 1 || fi->bh != 1 || fi->bpb == 3) return false;
    static int only = -2;  // LARECOMP_WRITEBACK_FMT=<hex>: only targets of that format (bisecting)
    if (only == -2) only = getenv("LARECOMP_WRITEBACK_FMT") ? (int)strtol(getenv("LARECOMP_WRITEBACK_FMT"), NULL, 16) : -1;
    if (only >= 0 && t->format != (uint32_t)only && tegra_total_size(&t->layout) > 4096) return false;
    static int lin = -1;  // (linear targets too, up to a slot; LARECOMP_WB_LINEAR=0: not)
    if (lin < 0) lin = !getenv("LARECOMP_WB_LINEAR") || atoi(getenv("LARECOMP_WB_LINEAR"));
    {   // LARECOMP_WB_ADDR=<hex>[-<hex>][+...] (bisecting): targets at those addresses (or in those ranges) too, up to
        // a slot
        static uint64_t lo[16], hi[16];
        static int nwant = -1;
        if (nwant < 0) {
            nwant = 0;
            for (const char *e = getenv("LARECOMP_WB_ADDR"); e && *e && nwant < 16;) {
                lo[nwant] = hi[nwant] = strtoull(e, (char **)&e, 16);
                if (*e == '-') hi[nwant] = strtoull(e + 1, (char **)&e, 16);
                nwant++;
                while (*e == ',' || *e == '+') e++;
            }
        }
        for (int i = 0; i < nwant; i++)
            if (t->addr >= lo[i] && t->addr <= hi[i] && tegra_total_size(&t->layout) <= WB_SLOT) return true;
    }
    return t->addr >= HEAP_BASE && tegra_total_size(&t->layout) <= ((lin && (t->flags & 0x50)) ? WB_SLOT : WB_MAX);
}

static void wb_queue_one(NvnTexture *t, bool batch_mode, VkCommandBuffer *pre_copy_cb) {
    TexBackend *b = t->backend;
    pthread_mutex_lock(&wb_lock);
    if (!wb_buf) {
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                 .size = (VkDeviceSize)WB_MAX * WB_SMALL + (VkDeviceSize)WB_SLOT * WB_BIG,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &wb_buf, &wb_mem, &info));
        wb_ptr = info.pMappedData;
    }
    // (the slot by the copy's size: a small one when it fits WB_MAX, a big one else)
    const FormatInfo *qfi = t->layout.fmt;
    LevelLayout ql = tegra_level(&t->layout, 0);  // (wb_apply reads the level's padded blocks: the larger of the two)
    uint64_t qbpb = qfi ? qfi->bpb : 16, need = (uint64_t)t->width * t->height * qbpb, padded = (uint64_t)ql.wb * ql.hb * qbpb;
    bool small = (need > padded ? need : padded) <= WB_MAX;
    int *next = small ? &wb_next_small : &wb_next_big;
    int base = small ? 0 : WB_SMALL, count = small ? WB_SMALL : WB_BIG;
    WbEntry *e = &wb_ent[base + *next];
    if (e->busy) {
        // Every slot still waits for the GPU. Dropped, the target's texels never reached memory: a tower's cutscene
        // draws the region's terrain height tiles (8 levels of 256x256 a tile) in a burst, the heights stayed stale and
        // the terrain sampled from that memory stood up in "curtains" until the area loaded again (2026-10-26). Now the
        // GPU is waited for up to the slot's submission and the slot's write-back lands first. LARECOMP_WB_DROP=1: dropped,
        // as before.
        static int drop = -1;
        if (drop < 0) drop = getenv("LARECOMP_WB_DROP") != NULL;
        stat_wb_dropped++;
        static int nlog;
        if (nlog++ < 40 || !(stat_wb_dropped & 255))
            LOG("[vk] write-back slots full (%llu so far): %s the GPU (submission %llu)\n", (unsigned long long)stat_wb_dropped,
                drop ? "dropped, not waiting for" : "waiting for", (unsigned long long)e->seq);
        if (drop) { pthread_mutex_unlock(&wb_lock); return; }
        uint64_t seq = e->seq;
        pthread_mutex_unlock(&wb_lock);
        if (seq >= vk_pending_seq()) renderer_submit();  // (its copy is in the work being recorded: send it)
        wait_why = "write-back slots full";
        vk_wait_seq(seq);  // (lands the finished write-backs: cq_resolve_done -> wb_apply)
        wb_apply(seq);
        pthread_mutex_lock(&wb_lock);
        e = &wb_ent[base + *next];
        if (e->busy) { pthread_mutex_unlock(&wb_lock); return; }  // (should not happen: still busy after the wait)
    }
    int slot = *next;
    *next = (*next + 1) % count;
    uint64_t off = small ? (uint64_t)slot * WB_MAX : (uint64_t)WB_MAX * WB_SMALL + (uint64_t)slot * WB_SLOT;
    const FormatInfo *fi = t->layout.fmt;
    LevelLayout l = tegra_level(&t->layout, 0);
    extern uint64_t nvn_linear_rt_pitch(uint64_t row_bytes);
    *e = (WbEntry){.seq = submit_seq + 1, .addr = t->addr, .wb = l.wb, .hb = l.hb, .bpb = fi->bpb,
                   .pitch = (t->flags & 0x10) ? t->stride : (t->flags & 0x40) ? nvn_linear_rt_pitch((uint64_t)l.wb * fi->bpb) : 0,
                   .bh = l.block_height_log2, .fmt = t->format, .off = off, .size = small ? WB_MAX : WB_SLOT,
                   .order = ++wb_order, .busy = true};
    atomic_store(&g_wb_seq, e->seq);
    pthread_mutex_unlock(&wb_lock);
    {   // LARECOMP_LOG_WB_FRAME=<n>: every write-back of every n-th frame - size, format, flags, submission (the frame's
        // submissions: nvnSyncWait's [synclag-frame] line), to tell which ones the CPU needs before the next frame
        static int every = -1;
        if (every < 0) every = getenv("LARECOMP_LOG_WB_FRAME") ? atoi(getenv("LARECOMP_LOG_WB_FRAME")) : 0;
        if (every > 0 && renderer_present_count() % (uint64_t)every == 0)
            LOG("[wb-frame] %llu: %ux%u f%#x flags %#x at %llx, submission %llu\n", (unsigned long long)renderer_present_count(),
                t->width, t->height, t->format, t->flags, (unsigned long long)t->addr, (unsigned long long)e->seq);
    }
    VkCommandBuffer cb = vk_cmd();
    if (batch_mode) {
        if (*pre_copy_cb != cb) {
            VkMemoryBarrier2 pre = vk_mali_wb_pre_copy_barrier(&g_mali_bar);
            VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &pre};
            vkCmdPipelineBarrier2(cb, &di);
            *pre_copy_cb = cb;
        }
        VkBufferImageCopy c = {.bufferOffset = (VkDeviceSize)off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               .imageExtent = {t->width, t->height, 1}};
        vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, wb_buf, 1, &c);
        vk_mali_bar_on_wb_read(&g_mali_bar);
        wb_host_barrier_pending = true;
    } else {
        vk_full_barrier(cb);
        VkBufferImageCopy c = {.bufferOffset = (VkDeviceSize)off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               .imageExtent = {t->width, t->height, 1}};
        vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, wb_buf, 1, &c);
        VkMemoryBarrier2 mb = vk_mali_wb_host_read_barrier();
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
    }
    stat_wb++;
    static int nlog;  // LARECOMP_LOG_WRITEBACK=1: the targets written back
    static int lw = -2;  // (=<w> > 1: only targets that wide)
    if (lw == -2) lw = getenv("LARECOMP_LOG_WRITEBACK") ? atoi(getenv("LARECOMP_LOG_WRITEBACK")) : -1;
    static uint64_t seen[256];  // (each target once: address and size)
    uint64_t key = t->addr ^ ((uint64_t)t->width << 48) ^ ((uint64_t)t->height << 36) ^ ((uint64_t)t->format << 58);
    bool fresh = true;
    for (int i = 0; i < nlog && i < 256; i++) if (seen[i] == key) { fresh = false; break; }
    if (lw >= 0 && fresh && (lw <= 1 || (int)t->width == lw) && nlog < 256 && (seen[nlog++] = key, 1))
        LOG("[vk] write-back %ux%u f%#x at %llx (submission %llu)\n", t->width, t->height, t->format,
            (unsigned long long)t->addr, (unsigned long long)e->seq);
}

// (objects.c nvnMemoryPoolFinalize) a memory pool the game gave back: write-backs still queued into its storage don't
// land over reused guest memory. LARECOMP_WB_KEEP_FREED=1: land as before.
void vk_wb_forget(uint64_t lo, uint64_t hi) {
    static int keep = -1;
    if (keep < 0) keep = getenv("LARECOMP_WB_KEEP_FREED") != NULL;
    if (keep || !wb_ptr || hi <= lo) return;
    static uint64_t forgot;
    int n = 0;
    pthread_mutex_lock(&wb_lock);
    for (int i = 0; i < WB_SLOTS; i++) {
        WbEntry *e = &wb_ent[i];
        uint64_t end = e->addr + (e->pitch ? e->pitch * e->hb : (uint64_t)e->wb * e->hb * e->bpb);
        if (e->busy && e->addr < hi && end > lo) e->busy = false, n++;
    }
    pthread_mutex_unlock(&wb_lock);
    if (!n) return;
    uint64_t k = __atomic_add_fetch(&forgot, (uint64_t)n, __ATOMIC_RELAXED);
    static int nlog;
    if (nlog++ < 20 || !(nlog & 255))
        LOG("[vk] write-backs into a finalized memory pool %#llx-%#llx: %d not landed (%llu so far)\n", (unsigned long long)lo,
            (unsigned long long)hi, n, (unsigned long long)k);
}

static void wb_queue_batch(NvnTexture *const *texs, int count) {
    if (!g_vk.mali_narrow_barriers) {
        for (int i = 0; i < count; i++) wb_queue_one(texs[i], false, NULL);
        return;
    }
    VkCommandBuffer pre_copy_cb = VK_NULL_HANDLE;
    for (int i = 0; i < count; i++) wb_queue_one(texs[i], true, &pre_copy_cb);
}

static void wb_apply(uint64_t done) {
    if (!wb_ptr) return;
    pthread_mutex_lock(&wb_lock);
    // In the order they were queued, not the slots': once the 128 small slots wrapped, a target written back twice
    // (a frame's and the next one's, both landed) took the older texels last - the water turned white and Link's feet
    // sank, with the sync lag off too (2026-10-27, 0.2.1 / issue #43: the 32-slot ring was full every frame, and its
    // wait kept them in order)
    int ready[WB_SLOTS], nready = 0;
    for (int i = 0; i < WB_SLOTS; i++) {
        if (!wb_ent[i].busy || wb_ent[i].seq > done) continue;
        int k = nready++;
        for (; k > 0 && wb_ent[ready[k - 1]].order > wb_ent[i].order; k--) ready[k] = ready[k - 1];
        ready[k] = i;
    }
#ifdef __ANDROID__
    bool cbwin_armed = nready > 0 && atomic_load_explicit(&cbwin_retire_armed, memory_order_acquire);
    if (cbwin_armed) cbwin_write_begin();
#endif
    for (int r = 0; r < nready; r++) {
        WbEntry *e = &wb_ent[ready[r]];
        vmaInvalidateAllocation(g_vk.vma, wb_mem, (VkDeviceSize)e->off, e->size);
        if (e->pitch)
            for (uint32_t y = 0; y < e->hb; y++)
                memcpy((uint8_t *)(uintptr_t)(e->addr + y * e->pitch), wb_ptr + (size_t)e->off + (size_t)y * e->wb * e->bpb, (size_t)e->wb * e->bpb);
        else tegra_swizzle(wb_ptr + (size_t)e->off, (uint8_t *)(uintptr_t)e->addr, e->wb, e->hb, 1, e->bpb, e->bh, 0);
        {   // LARECOMP_LOG_WB_NAN=1: the auto exposure's small targets - inf / NaN in them, and a black frame (the
            // 2x2 luminance of the previous image near 0) with the 12x1 parameters and the 1x1 average at that point
            static int on = -1;
            if (on < 0) on = getenv("LARECOMP_LOG_WB_NAN") != NULL;
            static float p12[12][3], p1[3];
            const uint8_t *px = wb_ptr + (size_t)e->off;
            if (on && e->fmt == 0x3f && e->hb == 1 && (e->wb == 12 || e->wb == 1)) {  // R11G11B10F
                for (uint32_t k = 0; k < e->wb; k++) {
                    uint32_t v = ((const uint32_t *)px)[k];
                    uint32_t m[3] = {v & 63, (v >> 11) & 63, (v >> 22) & 31}, x[3] = {(v >> 6) & 31, (v >> 17) & 31, (v >> 27) & 31};
                    for (int ch = 0; ch < 3; ch++) {
                        float mb = ch == 2 ? 32.0f : 64.0f;
                        float f = x[ch] == 31 ? (m[ch] ? NAN : INFINITY) : x[ch] == 0 ? m[ch] / mb * 6.1035156e-05f
                                                                                   : ldexpf(1.0f + m[ch] / mb, (int)x[ch] - 15);
                        if (e->wb == 12) p12[k][ch] = f; else p1[ch] = f;
                        if (!isfinite(f)) {
                            static uint64_t last;
                            if (renderer_present_count() != last) {
                                last = renderer_present_count();
                                LOG("[wb] %ux1 texel %u ch %d not finite, frame %llu\n", e->wb, k, ch, (unsigned long long)last);
                            }
                        }
                    }
                }
            }
            if (on && e->fmt == 0x5 && e->wb == 2 && e->hb == 2) {  // R16F: the previous image's luminance
                const _Float16 *h = (const _Float16 *)px;
                float avg = ((float)h[0] + (float)h[1] + (float)h[2] + (float)h[3]) / 4;
                static uint64_t last;
                uint64_t fr = renderer_present_count();
                if (fr > 1500 && (avg < 0.02f || !isfinite(avg)) && fr - last > 30) {
                    last = fr;
                    LOG("[wb] dark frame %llu: lum2x2 %g %g %g %g | 1x1 %g %g %g\n", (unsigned long long)fr, (double)h[0], (double)h[1],
                        (double)h[2], (double)h[3], p1[0], p1[1], p1[2]);
                    for (int k = 0; k < 12; k++) LOG("[wb]   p12[%d] %g %g %g\n", k, p12[k][0], p12[k][1], p12[k][2]);
                }
            }
        }
        e->busy = false;
    }
#ifdef __ANDROID__
    if (cbwin_armed) cbwin_write_end();
#endif
    pthread_mutex_unlock(&wb_lock);
}

TexBackend *g_dump_sampled;  // (LARECOMP_DUMP_SAMPLED: the texture to dump after the pass)
NvnTexture *g_pass_t0;  // (the open pass's first color target and its layer: LARECOMP_DUMP_AFTER_LAYER)
int g_pass_layer;
static void dump_layers_raw(TexBackend *b) {  // every layer, level 0, as stored (R8 / R16 / RGBA8 / RGBA16F...)
    uint32_t bpp = b->format == VK_FORMAT_R16_UNORM || b->format == VK_FORMAT_R16_SFLOAT ? 2 : b->format == VK_FORMAT_R8_UNORM ? 1
                 : b->format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
    uint32_t nl = b->layers ? b->layers : 1;
    uint32_t lvl = getenv("LARECOMP_DUMP_SAMPLED_LEVEL") ? (uint32_t)atoi(getenv("LARECOMP_DUMP_SAMPLED_LEVEL")) : 0;
    if (lvl >= b->levels) lvl = 0;
    uint32_t w = b->width >> lvl ? b->width >> lvl : 1, h = b->height >> lvl ? b->height >> lvl : 1;
    uint64_t one = (uint64_t)w * h * bpp;
#ifdef __ANDROID__
    vk_mali_rp_flush_clears_for(b->image);
#endif
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkSpan out = vk_readback(one * nl);
    for (uint32_t l = 0; l < nl; l++) {
        VkBufferImageCopy c = {.bufferOffset = out.off + one * l, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lvl, l, 1},
                               .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    }
    renderer_flush();
    vk_readback_ready(one * nl);
    for (uint32_t l = 0; l < nl; l++) {
        char p[128];
        snprintf(p, sizeof p, "build/sampled_%ux%u_L%u.raw", b->width, b->height, l);
        FILE *f = fopen(p, "wb");
        if (f) { fwrite((const uint8_t *)out.ptr + one * l, 1, one, f); fclose(f); }
    }
    LOG("[vk] dumped %u layers of %ux%u vkformat %d (%u bytes a texel)\n", nl, b->width, b->height, (int)b->format, bpp);
}
// (diagnosis) LARECOMP_WATCH_TEXADDR's texture, every layer of every level, as stored: build/watch_L<layer>_lv<level>.raw,
// when the file dump_watch appears next to the data folder (adb can write there: touch files/dump_watch) - its contents
// at the moment something looks wrong on screen (the terrain height atlas after a tower's cutscene). Checked every 30
// frames; the file's change time, so each touch dumps once.
void vk_dump_watch_frame(void) {
    extern uint64_t nvn_watch_texaddr(void);
    extern NvnTexture *vk_texture_at(uint64_t addr);
    static uint64_t n;
    static time_t last;
    uint64_t wa = nvn_watch_texaddr();
    if (!wa || ++n % 30) return;
    struct stat sb;
    if (stat("../dump_watch", &sb) || sb.st_mtime == last) return;
    last = sb.st_mtime;
    NvnTexture *t = vk_texture_at(wa);
    TexBackend *b = t ? t->backend : NULL;
    if (!b || !b->image) { LOG("[vk] dump_watch: no texture at %llx\n", (unsigned long long)wa); return; }
#ifdef __ANDROID__
    vk_mali_rp_flush_clears_for(b->image);
#endif
    uint32_t bpp = b->format == VK_FORMAT_R16_UNORM || b->format == VK_FORMAT_R16_SFLOAT ? 2 : b->format == VK_FORMAT_R8_UNORM ? 1
                 : b->format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
    uint32_t nl = b->layers ? b->layers : 1;
    for (uint32_t lv = 0; lv < b->levels; lv++) {
        uint32_t w = b->width >> lv ? b->width >> lv : 1, h = b->height >> lv ? b->height >> lv : 1;
        uint64_t one = (uint64_t)w * h * bpp;
        VkCommandBuffer cb = vk_cmd();
        vk_end_pass();
        vk_full_barrier(cb);
        VkSpan out = vk_readback(one * nl);
        for (uint32_t l = 0; l < nl; l++) {
            VkBufferImageCopy c = {.bufferOffset = out.off + one * l, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, l, 1},
                                   .imageExtent = {w, h, 1}};
            vkCmdCopyImageToBuffer(vk_cmd(), b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
        }
        renderer_flush();
        vk_readback_ready(one * nl);
        for (uint32_t l = 0; l < nl; l++) {
            char p[128];
            snprintf(p, sizeof p, "build/watch_L%u_lv%u.raw", l, lv);
            FILE *f = fopen(p, "wb");
            if (f) { fwrite((const uint8_t *)out.ptr + one * l, 1, one, f); fclose(f); }
        }
    }
    LOG("[vk] dump_watch frame %llu: %ux%u, %u layers, %u levels, vkformat %d (%u bytes a texel)\n",
        (unsigned long long)renderer_present_count(), b->width, b->height, nl, b->levels, (int)b->format, bpp);
}
#ifdef __ANDROID__
static MaliDeferredClearTable g_mali_dclears;
static inline void mali_dclear_publish_count(void) {
    atomic_store_explicit(&g_mali_dclears_pending, g_mali_dclears.count, memory_order_release);
}
static MaliActivePassImgs g_mali_active_pass;
static uint32_t g_mali_pass_draws;
static uint32_t g_mali_pass_store_none_mask;
static uint64_t g_mali_last_fs_code;
static int g_exec_depth;
static bool g_mali_ct_lclear;

typedef struct { uint64_t code; uint32_t out_mask; uint8_t valid; } MaliFsMetaEnt;
#define MALI_FS_META_CAP 4096u
static MaliFsMetaEnt g_mali_fs_meta[MALI_FS_META_CAP];

typedef struct { uint64_t code; bool reads_tex_or_gmem; uint8_t valid; } MaliVsMetaEnt;
#define MALI_VS_META_CAP 2048u
static MaliVsMetaEnt g_mali_vs_meta[MALI_VS_META_CAP];
static uint64_t g_mali_last_vs_code;
#endif
static void vk_end_pass_at(int line);
static void save_texture_raw(TexBackend *b, const char *path);
static TexBackend *pass_dump_b;  // (debug frame) the color target the open pass draws into
static uint32_t pass_dump_layer = ~0u;  // (a depth-only pass: its depth target's layer, dumped as red)
void vk_end_pass(void) { vk_end_pass_at(0); }
#define vk_end_pass() vk_end_pass_at(__LINE__)
static int nfg_composite;  // S2NFG: 1 the draw being recorded is the scene's composite, 2 it is in the open pass
static TexBackend *nfg_final;  // (2) the image it draws into
static void vk_end_pass_at(int line) {
    if (!in_pass) return;
    if (prof && line < 4096) prof_end_line[line]++;
    gp_current = NULL;
    vk_end_rendering(vk_cmd());
    in_pass = false;
    if (nfg_composite == 2) nfg_composite = 0, vk_nfg_scene(nfg_final);
    pass_roaa_mode = VK_RP_ROAA_NONE;
    pass_subpass = 0;
    vk_mali_bar_on_pass_end(&g_mali_bar, pass_had_nonfrag_store);
    pass_had_nonfrag_store = false;
#ifdef __ANDROID__
    if (g_vk.mali_rp_merge_opt || g_vk.mali_rp_store_opt) {
        g_mali_pass_draws = 0;
        g_mali_pass_store_none_mask = 0;
        g_mali_last_fs_code = 0;
        mali_active_pass_reset(&g_mali_active_pass);
    }
#endif
    {   extern TexBackend *g_dump_sampled;
        if (g_dump_sampled) { TexBackend *db = g_dump_sampled; g_dump_sampled = NULL; dump_layers_raw(db); }
    }
    {   // LARECOMP_DUMP_AFTER_LAYER=<n>: the watched texture's layers (level 0) right after the first pass into layer n
        extern NvnTexture *g_pass_t0; extern int g_pass_layer;
        extern uint64_t nvn_watch_texaddr(void);
        static int want = -2;
        if (want == -2) want = getenv("LARECOMP_DUMP_AFTER_LAYER") ? atoi(getenv("LARECOMP_DUMP_AFTER_LAYER")) : -1;
        uint64_t wa = want >= 0 ? nvn_watch_texaddr() : 0;
        if (wa && g_pass_t0 && g_pass_t0->addr == wa && g_pass_layer == want && g_pass_t0->backend) {
            LOG("[vk] after the first pass into layer %d (frame %llu):\n", want, (unsigned long long)renderer_present_count());
            want = -1;
            dump_layers_raw((TexBackend *)g_pass_t0->backend);
        }
    }
    wb_queue_batch(wb_pass, wb_npass);
    wb_npass = 0;
    {   // (diagnosis) LARECOMP_DEBUG_WAIT_PASSES=<first>-<last>: in debug frames, the GPU finishes the work so far
        // after each of those passes (numbered from 0 each frame) - what the pass dumps do, without the dumps
        static int wa = -2, wz;
        if (wa == -2) {
            wa = -1;
            const char *e = getenv("LARECOMP_DEBUG_WAIT_PASSES");
            if (e && sscanf(e, "%d-%d", &wa, &wz) != 2) wa = -1;
        }
        static uint64_t wframe = ~0ull;
        static int wno;
        if (g_debug_frame && wa >= 0) {
            if (wframe != renderer_present_count()) wframe = renderer_present_count(), wno = 0;
            if (wno >= wa && wno <= wz) renderer_flush();
            wno++;
        }
    }
    // (the pass's own first color target: by now st.rt may already name the next pass's)
    static int nodump = -1;  // LARECOMP_DEBUG_NO_PASSES=1: the draw log alone (each dump waits for the GPU: timing changes)
    if (nodump < 0) nodump = getenv("LARECOMP_DEBUG_NO_PASSES") != NULL;
    if (g_debug_frame && pass_dump_b && !nodump) {
        char path[256];
        static uint64_t debug_pass_frame = ~0ull;
        static int multi = -1;
        if (multi < 0) multi = getenv("LARECOMP_DEBUG_FRAMES") != NULL;
        if (multi && renderer_present_count() != debug_pass_frame) { debug_pass_frame = renderer_present_count(); debug_pass_no = 0; }
        if (multi) snprintf(path, sizeof path, "build/pass_%llu_%03d.png", (unsigned long long)debug_pass_frame, debug_pass_no++);
        else snprintf(path, sizeof path, "build/pass_%03d.png", debug_pass_no++);
        TexBackend *b = pass_dump_b;
        pass_dump_b = NULL;
        extern uint32_t vk_dump_depth_layer;
        vk_dump_depth_layer = pass_dump_layer;
        renderer_save_texture_tex(b, path);
        vk_dump_depth_layer = ~0u;
        static int raw = -1;
        if (raw < 0) raw = getenv("LARECOMP_DEBUG_RAW_PASSES") != NULL;
        if (raw && pass_dump_layer == ~0u) save_texture_raw(b, path);
    }
}

static uint32_t level_extent(uint32_t v, uint32_t lv) { v >>= lv; return v ? v : 1; }
static int rt_kind(uint32_t f);

// The frame the 3D scene's G-buffer was last drawn in (a pass of 3+ scene-sized targets with depth): widescreen.c
// keeps the title screen and loading screens - no scene - at 16:9
static volatile uint64_t g_scene_frame;
uint64_t vk_scene_frame(void) { return g_scene_frame; }
bool vk_gcopy_mode(void) {
#ifdef __ANDROID__
    return atomic_load_explicit(&gcopy_mode, memory_order_relaxed);
#else
    return false;
#endif
}

static VkRect2D scissor_rect(void);
static NvnTexture *inplace_tex[4];  // (targets this draw samples in place while writing them: resolve_feedback)
static int ninplace;
static int nfeedback;  // (the copies it samples instead: resolve_feedback)
static void snapshots_invalidate_for(NvnTexture *t, const char *why);
// No submissions in the middle of a frame (LARECOMP_VK_CHUNK_US, LARECOMP_VK_SPLIT_US) while a menu is up (inventory, map,
// pause: hle/framepace.c framepace_in_menu): each one has the vertex cache read the game's memory again (vc_flush), and
// by then the game was writing its next frame's text - the menus' letters were those of other words, a frame at a time
// (Galaxy Tab A9+, 2026-11-13: none in 640 frames without them; the map's flickering buttons, #304 too). In the world
// they keep the GPU busy while the frame is still being translated. LARECOMP_MENU_CHUNKS=1: kept in menus too.
static bool no_chunks_now(void) {
    static int keep = -1;
    if (keep < 0) keep = getenv("LARECOMP_MENU_CHUNKS") && atoi(getenv("LARECOMP_MENU_CHUNKS"));
    extern bool framepace_in_menu(void);
    return !keep && framepace_in_menu();
}
#ifdef __ANDROID__

static void mali_fs_meta_put(uint64_t code, uint32_t out_mask) {
    if (!code) return;
    uint32_t h = (uint32_t)((code * 0x9E3779B97F4A7C15ull) >> 52);
    for (uint32_t p = 0; p < 8; p++) {
        uint32_t s = (h + p) & (MALI_FS_META_CAP - 1u);
        if (!g_mali_fs_meta[s].valid || g_mali_fs_meta[s].code == code) {
            g_mali_fs_meta[s] = (MaliFsMetaEnt){code, out_mask, 1};
            return;
        }
    }
    g_mali_fs_meta[h & (MALI_FS_META_CAP - 1u)] = (MaliFsMetaEnt){code, out_mask, 1};
}

static bool mali_fs_meta_get(uint64_t code, uint32_t *out_mask) {
    if (!code) return false;
    uint32_t h = (uint32_t)((code * 0x9E3779B97F4A7C15ull) >> 52);
    for (uint32_t p = 0; p < 8; p++) {
        uint32_t s = (h + p) & (MALI_FS_META_CAP - 1u);
        const MaliFsMetaEnt *e = &g_mali_fs_meta[s];
        if (!e->valid) return false;
        if (e->code == code) {
            *out_mask = e->out_mask;
            return true;
        }
    }
    return false;
}

static void mali_fs_meta_reset(void) {
    memset(g_mali_fs_meta, 0, sizeof g_mali_fs_meta);
}

static void mali_vs_meta_put(uint64_t code, bool reads_tex_or_gmem) {
    if (!code) return;
    uint32_t h = (uint32_t)((code * 0x9E3779B97F4A7C15ull) >> 53);
    for (uint32_t p = 0; p < 8; p++) {
        uint32_t s = (h + p) & (MALI_VS_META_CAP - 1u);
        if (!g_mali_vs_meta[s].valid || g_mali_vs_meta[s].code == code) {
            g_mali_vs_meta[s] = (MaliVsMetaEnt){code, reads_tex_or_gmem, 1};
            return;
        }
    }
    g_mali_vs_meta[h & (MALI_VS_META_CAP - 1u)] = (MaliVsMetaEnt){code, reads_tex_or_gmem, 1};
}

static bool mali_vs_meta_get(uint64_t code, bool *reads_out) {
    if (!code) return false;
    uint32_t h = (uint32_t)((code * 0x9E3779B97F4A7C15ull) >> 53);
    for (uint32_t p = 0; p < 8; p++) {
        uint32_t s = (h + p) & (MALI_VS_META_CAP - 1u);
        const MaliVsMetaEnt *e = &g_mali_vs_meta[s];
        if (!e->valid) return false;
        if (e->code == code) {
            *reads_out = e->reads_tex_or_gmem;
            return true;
        }
    }
    return false;
}

static void mali_vs_meta_reset(void) {
    memset(g_mali_vs_meta, 0, sizeof g_mali_vs_meta);
}

typedef struct { uint64_t rt_sig, vs_code, fs_code; uint8_t valid; } MaliRoaaHintEnt;
#define MALI_ROAA_HINT_CAP 2048u
static MaliRoaaHintEnt g_mali_roaa_hint[MALI_ROAA_HINT_CAP];

static uint64_t mali_roaa_rt_sig(uint32_t nc, const VkFormat pcolor[8], VkFormat pdepth, uint32_t samples) {
    uint64_t h = 0xcbf29ce484222325ull;
    h = (h ^ nc) * 0x100000001B3ull;
    h = (h ^ (uint64_t)(uintptr_t)st.rt.depth) * 0x100000001B3ull;
    h = (h ^ (uint64_t)pdepth ^ ((uint64_t)samples << 32)) * 0x100000001B3ull;
    for (uint32_t i = 0; i < nc && i < 8; i++) {
        h = (h ^ (uint64_t)(uintptr_t)st.rt.color[i]) * 0x100000001B3ull;
        h = (h ^ (uint64_t)pcolor[i]) * 0x100000001B3ull;
    }
    return h ? h : 1;
}

static void mali_roaa_hint_put(uint64_t rt_sig, uint64_t vs_code, uint64_t fs_code) {
    if (!rt_sig || !vs_code || !fs_code) return;
    uint32_t h = (uint32_t)(((rt_sig ^ vs_code * 31ull ^ fs_code * 131ull) * 0x9E3779B97F4A7C15ull) >> 53);
    for (uint32_t p = 0; p < 8; p++) {
        uint32_t s = (h + p) & (MALI_ROAA_HINT_CAP - 1u);
        MaliRoaaHintEnt *e = &g_mali_roaa_hint[s];
        if (!e->valid || (e->rt_sig == rt_sig && e->vs_code == vs_code && e->fs_code == fs_code)) {
            *e = (MaliRoaaHintEnt){rt_sig, vs_code, fs_code, 1};
            return;
        }
    }
    g_mali_roaa_hint[h & (MALI_ROAA_HINT_CAP - 1u)] = (MaliRoaaHintEnt){rt_sig, vs_code, fs_code, 1};
}

static bool mali_roaa_hint_has(uint64_t rt_sig, uint64_t vs_code, uint64_t fs_code) {
    if (!rt_sig || !vs_code || !fs_code) return false;
    uint32_t h = (uint32_t)(((rt_sig ^ vs_code * 31ull ^ fs_code * 131ull) * 0x9E3779B97F4A7C15ull) >> 53);
    for (uint32_t p = 0; p < 8; p++) {
        uint32_t s = (h + p) & (MALI_ROAA_HINT_CAP - 1u);
        const MaliRoaaHintEnt *e = &g_mali_roaa_hint[s];
        if (!e->valid) return false;
        if (e->rt_sig == rt_sig && e->vs_code == vs_code && e->fs_code == fs_code) return true;
    }
    return false;
}

static void mali_roaa_hint_reset(void) {
    memset(g_mali_roaa_hint, 0, sizeof g_mali_roaa_hint);
}

static void mali_dclear_materialize(const MaliDeferredClear *e) {
    if (!e || !e->image) return;
    VkImageAspectFlags aspect = e->has_color ? VK_IMAGE_ASPECT_COLOR_BIT : e->image_aspect;
    VkFormat vfmt = e->has_color ? e->view_format : e->image_format;
    static const VkComponentMapping idm = {0};
    TexBackend *tb = (TexBackend *)e->tex_backend;
    VkImageView v = tb ? vk_image_view(tb, VK_IMAGE_VIEW_TYPE_2D, vfmt, e->mip_level, 1, e->array_layer, 1, idm, aspect)
                       : vk_create_temp_view(e->image, vfmt, e->mip_level, e->array_layer, aspect);
    if (!v) return;
    if (in_pass) {
        vk_end_pass();
        st.rt_dirty = true;
    }
    VkCommandBuffer cb = vk_cmd();
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo da = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo sa = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    bool has_d = false, has_s = false;
    VkFormat colors[1] = {VK_FORMAT_UNDEFINED};
    VkFormat ds_fmt = VK_FORMAT_UNDEFINED;
    if (e->has_color) {
        colors[0] = vfmt;
        ca = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                         .imageView = v,
                                         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                         .clearValue.color = e->color};
    } else {
        ds_fmt = vfmt;
        if (e->image_aspect & VK_IMAGE_ASPECT_DEPTH_BIT) {
            has_d = true;
            da = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = v,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = e->has_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                                             .storeOp = e->has_depth ? VK_ATTACHMENT_STORE_OP_STORE
                                                                     : (g_vk.mali_rp_store_opt ? VK_ATTACHMENT_STORE_OP_NONE
                                                                                               : VK_ATTACHMENT_STORE_OP_STORE),
                                             .clearValue.depthStencil.depth = e->depth_val};
        }
        if (e->image_aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
            has_s = true;
            sa = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = v,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = e->has_stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                                             .storeOp = e->has_stencil ? VK_ATTACHMENT_STORE_OP_STORE
                                                                       : (g_vk.mali_rp_store_opt ? VK_ATTACHMENT_STORE_OP_NONE
                                                                                                 : VK_ATTACHMENT_STORE_OP_STORE),
                                             .clearValue.depthStencil.stencil = e->stencil_val};
        }
    }
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = {{0, 0}, {e->extent_w, e->extent_h}},
                          .layerCount = 1,
                          .colorAttachmentCount = e->has_color ? 1u : 0u,
                          .pColorAttachments = e->has_color ? &ca : NULL,
                          .pDepthAttachment = has_d ? &da : NULL,
                          .pStencilAttachment = has_s ? &sa : NULL};
    if (vk_begin_rendering(cb, &ri, e->has_color ? colors : NULL, ds_fmt, e->samples)) {
        vk_end_rendering(cb);
        stat_passes++;
    }
    if (!tb) vk_defer_view(v);
}

bool vk_mali_rp_pop_color_clear_sub(VkImage img, uint32_t mip, uint32_t layer, VkClearColorValue *out_color) {
    bool ok = mali_dclear_pop_color_sub(&g_mali_dclears, img, mip, layer, out_color);
    if (ok) mali_dclear_publish_count();
    return ok;
}

void vk_mali_rp_forget_image(VkImage img) {
    if (g_mali_dclears.count <= 0 || !img) return;
    mali_dclear_forget_image(&g_mali_dclears, img);
    mali_dclear_publish_count();
}

void vk_mali_rp_flush_clears_for(VkImage img) {
    if (g_mali_dclears.count <= 0 || !img) return;
    MaliDeferredClear e;
    bool did = false;
    while (mali_dclear_pop_for_image(&g_mali_dclears, img, &e)) {
        if (!did) {
            if (in_pass) {
                vk_end_pass();
                st.rt_dirty = true;
            }
            vk_full_barrier(vk_cmd());
            did = true;
        }
        mali_dclear_materialize(&e);
    }
    if (did) {
        mali_dclear_publish_count();
        vk_full_barrier(vk_cmd());
    }
}

static void vk_mali_rp_flush_all_clears(void) {
    if (g_mali_dclears.count <= 0) return;
    MaliDeferredClear e;
    bool did = false;
    while (mali_dclear_pop_any(&g_mali_dclears, &e)) {
        if (!did) {
            if (in_pass) {
                vk_end_pass();
                st.rt_dirty = true;
            }
            vk_full_barrier(vk_cmd());
            did = true;
        }
        mali_dclear_materialize(&e);
    }
    if (did) {
        mali_dclear_publish_count();
        vk_full_barrier(vk_cmd());
    }
}

static void mali_prepare_rt_scales(void) {
    NvnTexture *all[9];
    int n = 0;
    for (int i = 0; i < st.rt.ncolor && i < 8; i++)
        if (st.rt.color[i]) all[n++] = st.rt.color[i];
    if (st.rt.depth) all[n++] = st.rt.depth;
    for (int i = 0; i < n; i++) {
        if (!renderer_texture_scalable(all[i])) continue;
        for (int k = 0; k < n; k++)
            if (all[k]->width == all[i]->width && all[k]->height == all[i]->height)
                vk_make_scalable_like(all[k], all[i]);
        break;
    }
}

static bool mali_rt_check_dims(uint32_t *w_out, uint32_t *minw_out, uint32_t *minh_out, float *sx_out, float *sy_out) {
    uint32_t w = 0, minw = UINT32_MAX, minh = UINT32_MAX;
    float rsx = 1.0f, rsy = 1.0f;
    for (int i = 0; i < st.rt.ncolor && i < 8; i++) {
        NvnTexture *t = st.rt.color[i];
        if (!t) continue;
        // Read existing backend extents only; calling vk_tex(..., true) here would mark unowned
        // write-back attachments gpu_owned before begin_pass() uploads their initial guest contents.
        TexBackend *b = t->backend;
        if (!b || !b->image) return false;
        uint32_t lv = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 1) ? st.rt.cview[i].base_level : 0;
        uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
        if (!w) { renderer_texture_scale(t, &rsx, &rsy); w = ew; }
        if (ew < minw) minw = ew;
        if (eh < minh) minh = eh;
    }
    if (st.rt.depth && renderer_format_is_depth(st.rt.depth->format)) {
        TexBackend *b = st.rt.depth->backend;
        if (!b || !b->image) return false;
        uint32_t lv = st.rt.has_dview && (st.rt.dview.setmask & 1) ? st.rt.dview.base_level : 0;
        uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
        if (!w) { renderer_texture_scale(st.rt.depth, &rsx, &rsy); w = ew; }
        if (ew < minw) minw = ew;
        if (eh < minh) minh = eh;
    }
    if (!w || minw == UINT32_MAX) return false;
    *w_out = w;
    *minw_out = minw;
    *minh_out = minh;
    *sx_out = rsx;
    *sy_out = rsy;
    return true;
}

static bool mali_rt_scissor_covers(uint32_t minw, uint32_t minh, float rsx, float rsy, uint32_t ew, uint32_t eh) {
    if (minw != ew || minh != eh) return false;
    // Temporarily evaluate scissor_rect() against the candidate render target extent and scale
    // before begin_pass() initializes pass_w/pass_h/vp_s*.
    uint32_t spw = pass_w, sph = pass_h;
    float spsx = pass_sx, spsy = pass_sy, s0 = vp_sx, s1 = vp_sy, s2 = vp_ox, s3 = vp_oy;
    pass_w = minw; pass_h = minh;
    pass_sx = rsx; pass_sy = rsy;
    vp_sx = rsx; vp_sy = rsy; vp_ox = 0; vp_oy = 0;
    VkRect2D rc = scissor_rect();
    pass_w = spw; pass_h = sph;
    pass_sx = spsx; pass_sy = spsy;
    vp_sx = s0; vp_sy = s1; vp_ox = s2; vp_oy = s3;
    return rc.offset.x == 0 && rc.offset.y == 0 && rc.extent.width == ew && rc.extent.height == eh;
}

static bool mali_try_defer_rt_clear(int index, const float *color_raw, uint32_t mask,
                                    bool want_d, float dval, bool want_s, uint32_t sval, uint32_t smask) {
    if (!g_vk.mali_rp_merge_opt || (in_pass && !st.rt_dirty)) return false;

    NvnTexture *t = NULL;
    const NvnTextureView *tv = NULL;
    bool has_v = false;
    if (index >= 0) {
        if (index >= st.rt.ncolor || index >= 8 || !st.rt.color[index] || (mask & 0xF) != 0xF) return false;
        t = st.rt.color[index];
        tv = &st.rt.cview[index];
        has_v = st.rt.has_cview[index] != 0;
    } else {
        t = st.rt.depth;
        if (!t || !renderer_format_is_depth(t->format)) return false;
        tv = &st.rt.dview;
        has_v = st.rt.has_dview != 0;
    }

    uint32_t lv = has_v && (tv->setmask & 1) ? tv->base_level : 0;
    uint32_t ly = has_v && (tv->setmask & 2) ? tv->min_layer : 0;
    uint32_t nly = (has_v && (tv->setmask & 2) && tv->num_layers) ? tv->num_layers : 1;
    if (nly != 1) return false;

    TexBackend *b = t->backend;
    if (!b || !b->image || !b->gpu_owned || b->skip || b->samples > 1 || b->depth > 1 ||
        (b->base_type != VK_IMAGE_VIEW_TYPE_2D && b->base_type != VK_IMAGE_VIEW_TYPE_2D_ARRAY) ||
        lv >= b->levels || ly >= b->layers ||
        b->bc_vf != VK_FORMAT_UNDEFINED || b->astc_bw != 0 || wb_eligible(t, b, lv))
        return false;

    if (index >= 0 && has_v && (tv->setmask & 4) && vk_format(t->format) != b->format &&
        rt_kind(tv->format) != rt_kind(t->format))
        return false;

    bool set_d = false, set_s = false;
    if (index < 0) {
        set_d = want_d && (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);
        if (want_d && !set_d) return false;
        set_s = want_s && renderer_format_has_stencil(t->format) && (b->aspect & VK_IMAGE_ASPECT_STENCIL_BIT);
        if (want_s && (!set_s || (smask & 0xFF) != 0xFF)) return false;
        if (!set_d && !set_s) return false;
    }

    mali_prepare_rt_scales();
    uint32_t w = 0, minw = 0, minh = 0;
    float rsx = 1.0f, rsy = 1.0f;
    if (!mali_rt_check_dims(&w, &minw, &minh, &rsx, &rsy)) return false;
    b = t->backend;
    if (!b || !b->image || lv >= b->levels || ly >= b->layers) return false;

    uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
    if (!mali_rt_scissor_covers(minw, minh, rsx, rsy, ew, eh)) return false;

    if (lv) vk_tex_upload_for_mips(t);
    (void)renderer_texture_first_write(t);
    (void)renderer_texture_level_fresh(t);
    (void)renderer_texture_frame_fresh(t);

    VkFormat vf = b->format;
    if (index >= 0 && has_v && (tv->setmask & 4) && vk_format(t->format) == b->format) {
        vf = vk_format(tv->format);
        if (b->fixed_fmt && vf != b->format && vf != b->view_alt) vf = b->format;
    }

    VkClearColorValue cc = {0};
    if (index >= 0 && color_raw) memcpy(&cc, color_raw, 16);
    int rc = mali_dclear_upsert_tex(&g_mali_dclears, b->image, b, vf, b->format, b->aspect, lv, ly, ew, eh,
                                    (VkSampleCountFlagBits)(b->samples ? b->samples : 1),
                                    index >= 0, &cc, set_d, dval, set_s, sval);
    if (rc == MALI_DCLEAR_CONFLICT) {
        vk_mali_rp_flush_clears_for(b->image);
        rc = mali_dclear_upsert_tex(&g_mali_dclears, b->image, b, vf, b->format, b->aspect, lv, ly, ew, eh,
                                    (VkSampleCountFlagBits)(b->samples ? b->samples : 1),
                                    index >= 0, &cc, set_d, dval, set_s, sval);
    } else if (rc == MALI_DCLEAR_FULL) {
        vk_mali_rp_flush_all_clears();
        rc = mali_dclear_upsert_tex(&g_mali_dclears, b->image, b, vf, b->format, b->aspect, lv, ly, ew, eh,
                                    (VkSampleCountFlagBits)(b->samples ? b->samples : 1),
                                    index >= 0, &cc, set_d, dval, set_s, sval);
    }
    mali_dclear_publish_count();
    return rc == MALI_DCLEAR_OK;
}

static bool mali_try_defer_clear_texture(NvnTexture *t, const NvnTextureView *tv, bool has_v,
                                         const int32_t rg[6], const float color[4], uint32_t mask,
                                         bool *out_full_whole) {
    if (!g_vk.mali_rp_merge_opt) return false;
    uint32_t lv = has_v && (tv->setmask & 1) ? tv->base_level : 0;
    uint32_t ly = has_v && (tv->setmask & 2) ? tv->min_layer : 0;
    uint32_t nly = (has_v && (tv->setmask & 2) && tv->num_layers) ? tv->num_layers : 1;
    uint32_t gw = level_extent(t->width ? t->width : 1, lv);
    uint32_t gh = level_extent(t->height ? t->height : 1, lv);
    bool full_xy = (rg[3] <= 0 || rg[4] <= 0) ||
                   (rg[0] <= 0 && rg[1] <= 0 && (int64_t)rg[0] + rg[3] >= (int64_t)gw &&
                    (int64_t)rg[1] + rg[4] >= (int64_t)gh);
    bool full_z = rg[2] == 0 && (rg[5] <= 1);
    bool whole = full_xy && full_z && (mask & 0xF) == 0xF && nly == 1;
    if (out_full_whole) *out_full_whole = whole;
    if (!whole || renderer_format_is_depth(t->format)) return false;

    TexBackend *b = t->backend;
    if (!b || !b->image || !b->gpu_owned || b->skip || b->samples > 1 || b->depth > 1 ||
        (b->base_type != VK_IMAGE_VIEW_TYPE_2D && b->base_type != VK_IMAGE_VIEW_TYPE_2D_ARRAY) ||
        lv >= b->levels || ly >= b->layers ||
        b->bc_vf != VK_FORMAT_UNDEFINED || b->astc_bw != 0 || wb_eligible(t, b, lv))
        return false;
    if (has_v && (tv->setmask & 4) && vk_format(t->format) != b->format &&
        rt_kind(tv->format) != rt_kind(t->format))
        return false;
    if (lv) vk_tex_upload_for_mips(t);
    (void)renderer_texture_first_write(t);
    (void)renderer_texture_level_fresh(t);
    (void)renderer_texture_frame_fresh(t);

    if (in_pass && !st.rt_dirty && mali_active_pass_conflicts(&g_mali_active_pass, b->image)) {
        vk_end_pass();
        st.rt_dirty = true;
    }

    VkFormat vf = b->format;
    if (has_v && (tv->setmask & 4) && vk_format(t->format) == b->format) {
        vf = vk_format(tv->format);
        if (b->fixed_fmt && vf != b->format && vf != b->view_alt) vf = b->format;
    }
    uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
    VkClearColorValue cc = {0};
    memcpy(&cc, color, 16);
    int rc = mali_dclear_upsert_tex(&g_mali_dclears, b->image, b, vf, b->format, b->aspect, lv, ly, ew, eh,
                                    (VkSampleCountFlagBits)(b->samples ? b->samples : 1),
                                    true, &cc, false, 0.0f, false, 0);
    if (rc == MALI_DCLEAR_CONFLICT) {
        vk_mali_rp_flush_clears_for(b->image);
        rc = mali_dclear_upsert_tex(&g_mali_dclears, b->image, b, vf, b->format, b->aspect, lv, ly, ew, eh,
                                    (VkSampleCountFlagBits)(b->samples ? b->samples : 1),
                                    true, &cc, false, 0.0f, false, 0);
    } else if (rc == MALI_DCLEAR_FULL) {
        vk_mali_rp_flush_all_clears();
        rc = mali_dclear_upsert_tex(&g_mali_dclears, b->image, b, vf, b->format, b->aspect, lv, ly, ew, eh,
                                    (VkSampleCountFlagBits)(b->samples ? b->samples : 1),
                                    true, &cc, false, 0.0f, false, 0);
    }
    mali_dclear_publish_count();
    return rc == MALI_DCLEAR_OK;
}

static uint8_t mali_lookahead_pass_ops(VkRenderingAttachmentInfo ca[8], VkRenderingAttachmentInfo *da,
                                       VkRenderingAttachmentInfo *sa, bool has_d, bool has_s,
                                       bool can_roaa, uint64_t roaa_rt_sig,
                                       bool need_narrow, bool *pass_needs_nonfrag_out) {
    g_mali_pass_store_none_mask = 0;
    if (pass_needs_nonfrag_out) *pass_needs_nonfrag_out = need_narrow;
    if (!g_cur_rec) return VK_RP_ROAA_NONE;
    bool do_store = g_vk.mali_rp_store_opt;
    bool need_roaa = g_vk.classic_roaa && can_roaa && roaa_rt_sig != 0;
    if (!do_store && !need_roaa && !need_narrow) return VK_RP_ROAA_NONE;

    static int nodt = -1;
    if (nodt < 0) nodt = getenv("LARECOMP_NO_DEPTH_TEST") != NULL;
    static int always_restart = -1;
    if (always_restart < 0) always_restart = getenv("LARECOMP_VK_PASS_RESTART") != NULL;
    static int fence_flush = -1;
    if (fence_flush < 0) fence_flush = getenv("LARECOMP_FENCE_FLUSH") ? 1 : 0;

    uint32_t cand_mask = 0;
    if (do_store) {
        for (uint32_t i = 0; i < pass_ncolor && i < 8; i++)
            if (ca[i].imageView && ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) cand_mask |= 1u << i;
        if (has_d && da->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) cand_mask |= 1u << 8;
        if (has_s && sa->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) cand_mask |= 1u << 9;
    }
    if (!cand_mask && !need_roaa && !need_narrow) return VK_RP_ROAA_NONE;

    uint32_t sim_written = 0;
    uint32_t sim_chmask = st.channel_mask;
    uint8_t sim_ds[8];
    memcpy(sim_ds, st.ds, sizeof sim_ds);
    uint32_t sim_smask[2] = {st.stencil_mask[0], st.stencil_mask[1]};
    NvnProgram *sim_prog = st.program;
    uint32_t sim_draws = 0;
    bool hit_end = false;
    bool store_done = !cand_mask;
    bool store_hit_end = false;
    bool roaa_found_lr = false;
    uint32_t roaa_prefix_draws = 0;
    bool needs_nonfrag = false;

    const CmdRec *q = (const CmdRec *)g_cur_rec;
    for (int step = 0; step < 2048 && q; step++) {
        switch (q->op) {
        case CMD_END:
            if (g_exec_depth == 0) {
                hit_end = true;
                if (!store_done) store_hit_end = true;
            }
            goto scan_a_done;
        case CMD_JUMP:
            q = (const CmdRec *)(uintptr_t)q->x[0];
            continue;
        case CMD_CALL:
            goto scan_a_done;
        case CMD_SET_RENDER_TARGETS: {
            if (always_restart) { hit_end = true; if (!store_done) store_hit_end = true; goto scan_a_done; }
            const struct { uint64_t tex[8]; NvnTextureView views[8]; uint8_t has_view[8]; uint64_t depth;
                           NvnTextureView dview; uint8_t has_dview; } *rt = (const void *)q->extra;
            RtState cand;
            memset(&cand, 0, sizeof cand);
            cand.ncolor = (int)q->x[0] > 8 ? 8 : (int)q->x[0];
            for (int i = 0; i < cand.ncolor; i++) {
                cand.color[i] = (NvnTexture *)(uintptr_t)rt->tex[i];
                cand.cview[i] = rt->views[i];
                cand.has_cview[i] = rt->has_view[i];
            }
            cand.depth = (NvnTexture *)(uintptr_t)rt->depth;
            cand.dview = rt->dview;
            cand.has_dview = rt->has_dview;
            if (memcmp(&st.rt, &cand, sizeof cand) != 0) {
                hit_end = true;
                if (!store_done) store_hit_end = true;
                goto scan_a_done;
            }
            break;
        }
        case CMD_COPY_TEXTURE_TO_TEXTURE:
        case CMD_DOWNSAMPLE: {
            const TexRefRec *t = (const TexRefRec *)q->extra;
            if (t[0].tex && t[1].tex) {
                hit_end = true;
                if (!store_done) store_hit_end = true;
                goto scan_a_done;
            }
            break;
        }
        case CMD_COPY_BUFFER_TO_TEXTURE: {
            const TexRefRec *dst = (const TexRefRec *)q->extra;
            if (dst->tex && q->x[0]) {
                hit_end = true;
                if (!store_done) store_hit_end = true;
                goto scan_a_done;
            }
            break;
        }
        case CMD_COPY_TEXTURE_TO_BUFFER: {
            const TexRefRec *src = (const TexRefRec *)q->extra;
            if (src->tex && q->x[3] >= HEAP_BASE) {
                hit_end = true;
                if (!store_done) store_hit_end = true;
                goto scan_a_done;
            }
            break;
        }
        case CMD_COPY_BUFFER_TO_BUFFER:
            hit_end = true;
            if (!store_done) store_hit_end = true;
            goto scan_a_done;
        case CMD_DISPATCH:
            if ((uint32_t)q->x[0] && (uint32_t)q->x[1] && (uint32_t)q->x[2] && sim_prog) {
                hit_end = true;
                if (!store_done) store_hit_end = true;
                goto scan_a_done;
            }
            break;
        case CMD_CLEAR_TEXTURE: {
            const struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } *ct =
                (const void *)q->extra;
            NvnTexture *t = (NvnTexture *)(uintptr_t)ct->tex;
            if (step == 0) {
                if (!store_done && ca[0].imageView) sim_written |= 1u;
                hit_end = true;
                if (!store_done) store_hit_end = true;
                goto scan_a_done;
            }
            bool conflicts = false;
            if (t && t == st.rt.depth) conflicts = true;
            for (int i = 0; i < st.rt.ncolor && !conflicts; i++)
                if (t && st.rt.color[i] == t) conflicts = true;
            if (!g_vk.mali_rp_merge_opt || conflicts) {
                hit_end = true;
                if (!store_done) store_hit_end = true;
                goto scan_a_done;
            }
            break;
        }
        case CMD_BIND_PROGRAM:
            sim_prog = (NvnProgram *)(uintptr_t)q->x[0];
            break;
        case CMD_BIND_CHANNEL_MASK:
            memcpy(&sim_chmask, q->extra, 4);
            break;
        case CMD_BIND_DEPTH_STENCIL:
            memcpy(sim_ds, q->extra, 8);
            break;
        case CMD_SET_STENCIL: {
            int face = (int)q->x[0];
            if (q->x[6] == 1) {
                for (int f = 0; f < 2; f++)
                    if (face & (1 << f)) sim_smask[f] = (uint32_t)q->x[1];
            }
            break;
        }
        case CMD_FENCE_SYNC:
            if (fence_flush) { hit_end = true; if (!store_done) store_hit_end = true; goto scan_a_done; }
            break;
        case CMD_CLEAR_COLOR: {
            if (!store_done) {
                bool folded = false;
                for (int k = 0; k < nlclear; k++)
                    if (lclear[k].rec == q && (lclear[k].aspects & 1)) { folded = true; break; }
                int idx = (int)q->x[0];
                if (!folded && idx >= 0 && idx < (int)pass_ncolor && idx < 8 && ca[idx].imageView && (q->x[2] & 0xF)) {
                    sim_written |= 1u << (uint32_t)idx;
                    if ((sim_written & cand_mask) == cand_mask) {
                        store_done = true;
                        store_hit_end = true;
                        if ((!need_roaa || roaa_found_lr) && (!need_narrow || needs_nonfrag)) { hit_end = true; goto scan_a_done; }
                    }
                }
            }
            break;
        }
        case CMD_CLEAR_DEPTH_STENCIL: {
            if (!store_done) {
                uint32_t folded_asp = 0;
                for (int k = 0; k < nlclear; k++)
                    if (lclear[k].rec == q) folded_asp |= lclear[k].aspects;
                if (has_d && q->x[0] != 0 && !(folded_asp & 1)) sim_written |= 1u << 8;
                if (has_s && st.rt.depth && renderer_format_has_stencil(st.rt.depth->format) && (q->x[2] & 0xFF) != 0 &&
                    !(folded_asp & 2))
                    sim_written |= 1u << 9;
                if ((sim_written & cand_mask) == cand_mask) {
                    store_done = true;
                    store_hit_end = true;
                    if ((!need_roaa || roaa_found_lr) && (!need_narrow || needs_nonfrag)) { hit_end = true; goto scan_a_done; }
                }
            }
            break;
        }
        case CMD_DRAW_ARRAYS:
        case CMD_DRAW_ELEMENTS: {
            if (need_narrow && !needs_nonfrag) {
                bool vs_reads = true;
                if (!sim_prog || (sim_prog->stage_mask & ~3u) || !(sim_prog->stage_mask & 1u) ||
                    !mali_vs_meta_get(sim_prog->stages[0].code_addr, &vs_reads) || vs_reads)
                    needs_nonfrag = true;
            }
            if (!sim_prog || !(sim_prog->stage_mask & 1) || !(sim_prog->stage_mask & 2)) {
                if (need_narrow && needs_nonfrag && store_done && (!need_roaa || roaa_found_lr)) {
                    hit_end = true;
                    goto scan_a_done;
                }
                break;
            }
            if (!store_done || (step > 0 && pass_dup_null)) {
                uint32_t dw_bits = 0;
                uint32_t fs_out = ~0u;
                if ((!store_done && (cand_mask & 0xFFu)) || pass_dup_null) {
                    (void)mali_fs_meta_get(sim_prog->stages[1].code_addr, &fs_out);
                    if (!store_done && (cand_mask & 0xFFu)) {
                        for (uint32_t i = 0; i < pass_ncolor && i < 8; i++) {
                            if ((cand_mask & (1u << i)) && ((fs_out >> (i * 4)) & 0xF) &&
                                ((sim_chmask >> (i * 4)) & 0xF))
                                dw_bits |= 1u << i;
                        }
                    }
                }
                if (!store_done && (cand_mask & (1u << 8)) && vk_mali_depth_state_writes(sim_ds[0] && !nodt, sim_ds[1] != 0))
                    dw_bits |= 1u << 8;
                if (!store_done && (cand_mask & (1u << 9))) {
                    uint32_t ops = (uint32_t)sim_ds[5] | ((uint32_t)sim_ds[6] << 8) | ((uint32_t)sim_ds[7] << 16);
                    if (vk_mali_stencil_state_writes(sim_ds[3] != 0, ops, sim_smask[0], sim_smask[1]))
                        dw_bits |= 1u << 9;
                }
                if (step > 0 && pass_dup_null) {
                    uint32_t dup_hit = 0;
                    for (uint32_t i = 0; i < pass_ncolor && i < 8; i++)
                        if ((pass_dup_null & (1u << i)) && st.rt.color[i] &&
                            ((fs_out >> (i * 4)) & 0xF) && ((sim_chmask >> (i * 4)) & 0xF))
                            dup_hit |= 1u << i;
                    if (dup_hit) {
                        hit_end = true;
                        if (!store_done) store_hit_end = true;
                        goto scan_a_done;
                    }
                }
                if (!store_done) {
                    sim_written |= dw_bits;
                    if ((sim_written & cand_mask) == cand_mask) {
                        store_done = true;
                        store_hit_end = true;
                    }
                }
            }
            if (need_roaa && !roaa_found_lr) {
                if (mali_roaa_hint_has(roaa_rt_sig, sim_prog->stages[0].code_addr, sim_prog->stages[1].code_addr))
                    roaa_found_lr = true;
                else
                    roaa_prefix_draws++;
            }
            sim_draws++;
            if (store_done && (!need_roaa || roaa_found_lr) && (!need_narrow || needs_nonfrag)) {
                hit_end = true;
                goto scan_a_done;
            }
            if (sim_draws >= MALI_RP_MAX_DRAWS_PER_PASS) goto scan_a_done;
            break;
        }
        case CMD_DRAW_ARRAYS_INDIRECT:
        case CMD_DRAW_ELEMENTS_INDIRECT:
        case CMD_DRAW_TEXTURE:
        case CMD_DISPATCH_INDIRECT:
        default:
            if (q->op == CMD_DRAW_ARRAYS_INDIRECT || q->op == CMD_DRAW_ELEMENTS_INDIRECT ||
                q->op == CMD_DRAW_TEXTURE || q->op == CMD_DISPATCH_INDIRECT || q->op == CMD_RESOLVE_DEPTH)
                goto scan_a_done;
            break;
        }
        q = q->size ? (const CmdRec *)((const uint8_t *)q + q->size) : NULL;
    }

scan_a_done:
    if (pass_needs_nonfrag_out) *pass_needs_nonfrag_out = need_narrow ? (!hit_end || needs_nonfrag) : false;
    if (cand_mask) {
        if (!store_hit_end && !hit_end) sim_written = cand_mask;
        for (uint32_t i = 0; i < pass_ncolor && i < 8; i++) {
            if (!(cand_mask & (1u << i))) continue;
            ca[i].storeOp = vk_mali_choose_store_op(ca[i].loadOp, ((sim_written >> i) & 1) != 0);
            if (ca[i].storeOp == VK_ATTACHMENT_STORE_OP_NONE) g_mali_pass_store_none_mask |= 1u << i;
        }
        if (cand_mask & (1u << 8)) {
            da->storeOp = vk_mali_choose_store_op(da->loadOp, (sim_written & (1u << 8)) != 0);
            if (da->storeOp == VK_ATTACHMENT_STORE_OP_NONE) g_mali_pass_store_none_mask |= 1u << 8;
        }
        if (cand_mask & (1u << 9)) {
            sa->storeOp = vk_mali_choose_store_op(sa->loadOp, (sim_written & (1u << 9)) != 0);
            if (sa->storeOp == VK_ATTACHMENT_STORE_OP_NONE) g_mali_pass_store_none_mask |= 1u << 9;
        }
    }
    if (!need_roaa || !roaa_found_lr) return VK_RP_ROAA_NONE;
    return roaa_prefix_draws == 0 ? VK_RP_ROAA_SINGLE : VK_RP_ROAA_SPLIT2;
}
#endif
static void begin_pass_ex(bool cur_draw_has_lr) {
    if (in_pass && !st.rt_dirty) return;
    pipeline_dirty = true;
    vk_end_pass();
    if (st.rt.depth && st.rt.ncolor >= 3 && st.rt.color[0] && vk_texture_scale_group(st.rt.color[0]) == RS_SCENE) {
        g_scene_frame = renderer_present_count();
        static float last_w, last_h;  // (LARECOMP_LOG_SCENE=1: the game's dynamic resolution, the G-buffer's size)
        static int log_scene = -1;
        if (log_scene < 0) log_scene = getenv("LARECOMP_LOG_SCENE") != NULL;
        if (log_scene && (st.viewport[0][2] != last_w || st.viewport[0][3] != last_h))
            LOG("[scene] frame %llu: viewport %.0f x %.0f of %u x %u\n", (unsigned long long)g_scene_frame, st.viewport[0][2],
                st.viewport[0][3], st.rt.color[0]->width, st.rt.color[0]->height);
        last_w = st.viewport[0][2], last_h = st.viewport[0][3];
    }
#ifdef __ANDROID__
    {   // LARECOMP_VK_ASYNC: the GPU starts on a frame while the render thread still translates the rest of it - a
        // submission at a pass boundary (no pass split: on a tiler that would store and reload its tiles) once
        // LARECOMP_VK_CHUNK_US of translation has gone by. Translating a whole frame and then running it on the GPU
        // (~6 + ~11 ms) was the frame's critical path: the game waits on the previous frame's fence.
        extern bool vk_async_on(void);
        static long chunk = -1;
        if (chunk < 0) {
            // (not on Qualcomm's driver: its render thread is slow - ~12 ms a frame in the copy mode - so the GPU sat
            // idle between the chunks, and the game, timing its frames on the GPU from start to end, saw the gaps as
            // GPU time and stayed at 30 even indoors; a whole frame at once, it chose 60 there)
            extern bool vk_driver_is_qualcomm(void);
            const char *e = getenv("LARECOMP_VK_CHUNK_US");
            chunk = e ? atol(e) : vk_driver_is_qualcomm() ? 0 : 2000;
        }
        extern int vk_ab(const char *what);
        long ch = chunk > 0 && AB("chunk") == 1 ? 500 : chunk;
        {   // LARECOMP_VK_FIRST_PART=<draws> (0 off, the default): the frame's first submission goes out at the first pass
            // boundary after that many draws. BOTW waits for frame N's GPU before it submits N+1, so how soon the GPU
            // starts on a frame is set by its first part; Peanuts Native cut its parts to 150 draws (Thor, BOTW field
            // 47.6 -> 52.7 fps). Only at pass boundaries: a split inside a pass makes Turnip draw the larger parts in GMEM,
            // and a pass reading its own attachment goes wrong (Peanuts 0e3f5d8f, shrine interiors). Under
            // LARECOMP_AB=<n>:firstpart it is on (150 if unset) in the odd stretches only.
            static long first = -1;
            if (first < 0) {
                const char *e = getenv("LARECOMP_VK_FIRST_PART");
                first = e ? atol(e) : 0;
            }
            long f = first;
            int fab = AB("firstpart");
            if (fab >= 0) f = fab == 1 ? (first > 0 ? first : 150) : 0;
            if (f > 0 && !frame_part_done && frame_draws >= (unsigned)f && vk_async_on() && !no_chunks_now()) {
                static int logged;
                if (!logged++) LOG("[vk] first part: submitted after %u draws (LARECOMP_VK_FIRST_PART=%ld)\n", frame_draws, f);
                frame_part_done = true;
                submit_profiled_split(GP_FIRST_PART);
                ch = 0;
            }
        }
        if (ch > 0 && vk_async_on() && last_submit_ns && SDL_GetTicksNS() - last_submit_ns > (uint64_t)ch * 1000 && !no_chunks_now())
            submit_profiled_split(GP_PASS_CHUNK);
    }
#endif
    if (dl_on == 2) renderer_flush();  // (LARECOMP_VK_DEVLOST_TRACE=2: each pass its own submission)
#ifdef __ANDROID__
    vk_bc_shadows_resolve(st.rt.color, st.rt.cview, st.rt.has_cview, st.rt.ncolor);  // (BC textures drawn into before: decoded, unless this pass draws on)
#endif
    st.rt_dirty = false;
    pass_had_nonfrag_store = false;
    VkCommandBuffer cb = vk_cmd();
    {
        NvnTexture *t0n = st.rt.ncolor ? st.rt.color[0] : NULL;
        dl_note("pass %d color %ux%u fmt %#x depth %p", st.rt.ncolor, t0n ? t0n->width : 0, t0n ? t0n->height : 0, t0n ? t0n->format : 0,
                (void *)st.rt.depth);
    }
    GpAttachments *row = NULL;
    if (g_gpuprof_frame) {
        int index = gp_n;
        NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        gp_mark(cb, "pass: %d color %ux%u fmt %#x, depth %s", st.rt.ncolor, t0 ? t0->width : 0, t0 ? t0->height : 0,
                t0 ? t0->format : 0, st.rt.depth ? "yes" : "no");
        if (gp_n == index + 1) row = gp_attachment_row(index);
    }
    {   // one scale for the pass: attachments the size of a scaled one are scaled too (BOTW's G-buffer mixes
        // targets the scaling rule takes and ones it does not; the unscaled ones got only part of the pass)
        NvnTexture *all[9];
        int n = 0;
        for (int i = 0; i < st.rt.ncolor && i < 8; i++) if (st.rt.color[i]) all[n++] = st.rt.color[i];
        if (st.rt.depth) all[n++] = st.rt.depth;
        for (int i = 0; i < n; i++) {
            if (!renderer_texture_scalable(all[i])) continue;
            for (int k = 0; k < n; k++)
                if (all[k]->width == all[i]->width && all[k]->height == all[i]->height) vk_make_scalable_like(all[k], all[i]);
            break;
        }
    }
    VkRenderingAttachmentInfo ca[8], da = {0}, sa = {0};
    uint32_t w = 0, minw = UINT32_MAX, minh = UINT32_MAX;  // w: first attachment seen
    pass_ncolor = (uint32_t)st.rt.ncolor;
    pass_samples = 1;
    {   extern NvnTexture *g_pass_t0; extern int g_pass_layer;
        g_pass_t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        g_pass_layer = st.rt.ncolor && st.rt.has_cview[0] && (st.rt.cview[0].setmask & 2) ? st.rt.cview[0].min_layer : 0;
        if (st.rt.ncolor && st.rt.has_cview[0] && (st.rt.cview[0].setmask & 1) && st.rt.cview[0].base_level) g_pass_layer = -1;  // (mips: not these)
    }
    wb_npass = 0;
    uint32_t unowned_slots = 0, unowned_wb = 0;
    uint32_t att_ew[8] = {0}, att_eh[8] = {0};
    memset(pass_color_view, 0, sizeof pass_color_view);
    memset(pass_color_tex, 0, sizeof pass_color_tex);
    memset(pass_att_w, 0, sizeof pass_att_w);
    memset(pass_att_h, 0, sizeof pass_att_h);
    for (int i = 0; i < st.rt.ncolor; i++) {
        NvnTexture *t = st.rt.color[i];
        ca[i] = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        pass_color[i] = VK_FORMAT_UNDEFINED;
        if (!t) continue;
        uint32_t lv = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 1) ? st.rt.cview[i].base_level : 0;
        TexBackend *b0 = t->backend;
        bool was_unowned = !b0 || !b0->gpu_owned;
        for (int j = 0; !was_unowned && unowned_slots && j < i && j < 8; j++)
            if (st.rt.color[j] == t && ((unowned_slots >> j) & 1)) was_unowned = true;
        if (was_unowned && i < 8) unowned_slots |= 1u << i;
        if (lv) vk_tex_upload_for_mips(t);
        VkFormat vf = VK_FORMAT_UNDEFINED;  // the attachment's format and extent
        uint32_t ew = 0, eh = 0;
        VkImageView v = VK_NULL_HANDLE;
#ifdef __ANDROID__
        TexBackend *ba = t->backend;
        if (!ba) { (void)renderer_is_gpu_owned(t); ba = t->backend; }
        if (st.rt.has_cview[i])  // (a decoded BC texture drawn into as blocks: its shadow image)
            v = vk_bc_shadow_view(t, &st.rt.cview[i], &vf, &ew, &eh);
        if (!v && ba && ba->bc_astc_mode != VK_BC_ASTC_NONE) {
            // ASTC images lack COLOR_ATTACHMENT_BIT; non-shadow draws/clears cannot target them directly.
            static int nlog;
            if (nlog++ < 4) LOG("[vk] target %ux%u (nvn %#x) drawn into without BC shadow: skipped (ASTC mode %u)\n",
                                t->width, t->height, t->format, ba->bc_astc_mode);
            continue;
        }
        if (v) vk_tex(t, true);
#endif
        renderer_mark_gpu_owned(t);
        bool bc_shadow = v != VK_NULL_HANDLE;
        if (!v) v = vk_view(t, &st.rt.cview[i], st.rt.has_cview[i], true, TEXTYPE_2D);
        TexBackend *b = t->backend;
        if (!v) continue;
        if (!vf) {
            bool view_fmt = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 4);
            if (view_fmt && vk_format(t->format) != b->format && rt_kind(st.rt.cview[i].format) != rt_kind(t->format)) {
                // Through a view of another output type (the draws' shaders follow it: rt_format) into an image made
                // in another format (ASTC / BC decoded, no shadow): outputs of the wrong type are undefined - not drawn.
                static int nlog;
                if (nlog++ < 4) LOG("[vk] target %ux%u (nvn %#x) drawn into as nvn %#x: not drawn (image format %d)\n",
                                    t->width, t->height, t->format, st.rt.cview[i].format, b->format);
                continue;
            }
            vf = vk_view_format(t, b, st.rt.has_cview[i] ? &st.rt.cview[i] : NULL);
            ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
        }
        ca[i].imageView = v;
        if (i < 8) {
            att_ew[i] = ew; att_eh[i] = eh;
            pass_color_view[i] = v;
            pass_color_tex[i] = t;
            pass_att_w[i] = ew;
            pass_att_h[i] = eh;
        }
        ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        bool fresh = (int)renderer_texture_level_fresh(t) | (int)renderer_texture_frame_fresh(t);  // both: each marks its state
        if ((renderer_texture_first_write(t) || fresh) && !bc_shadow) {  // (a shadow holds the blocks: bc_shadow_fill)
            ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca[i].clearValue.color.float32[3] = fresh ? 0.0f : 1.0f;
        }
        pass_color[i] = vf;
        if (wb_eligible(t, b, lv)) {
            if (!(st.rt.has_cview[i] && ((st.rt.cview[i].setmask & ~3u) || st.rt.cview[i].min_layer)))
                wb_pass[wb_npass++] = t;  // (a view of its level 0 / layer 0 only)
            if (was_unowned && i < 8) unowned_wb |= 1u << i;
        }
        if (!w) { renderer_texture_scale(t, &pass_sx, &pass_sy); w = ew; }
        if (ew < minw) minw = ew;
        if (eh < minh) minh = eh;
        pass_samples = b->samples;
    }
    // The same image in two color slots: only the one the draws write stays bound. BOTW's G-buffer binds its albedo and
    // normals targets twice each (slots 1/2, 3/4), writing one slot of each pair (channel mask f0f0f0ff); a tiler keeps
    // a copy per slot and stores both at the end of the pass - on Qualcomm's driver the masked slot's stale copy landed
    // last: no albedo, Link a black silhouette, the scene only fog. (A later draw writing a dropped slot: a new pass.)
    pass_dup_null = 0;
    for (int i = 1; i < st.rt.ncolor; i++)
        for (int j = 0; j < i && ca[i].imageView; j++) {
            if (ca[j].imageView != ca[i].imageView) continue;
            bool wi = (st.channel_mask >> (i * 4)) & 0xF, wj = (st.channel_mask >> (j * 4)) & 0xF;
            int drop = wj || !wi ? i : j;
            ca[drop].imageView = VK_NULL_HANDLE;
            pass_color[drop] = VK_FORMAT_UNDEFINED;
            if (drop < 8) {
                pass_color_view[drop] = VK_NULL_HANDLE;
                pass_color_tex[drop] = NULL;
                pass_att_w[drop] = 0;
                pass_att_h[drop] = 0;
            }
            pass_dup_null |= 1u << drop;
        }
    pass_depth = pass_stencil = VK_FORMAT_UNDEFINED;
    bool has_d = false, has_s = false;
    if (st.rt.depth) {
        renderer_mark_gpu_owned(st.rt.depth);
        VkImageView v = vk_view(st.rt.depth, &st.rt.dview, st.rt.has_dview, true, TEXTYPE_2D);
        TexBackend *b = st.rt.depth->backend;
        if (v && renderer_format_is_depth(st.rt.depth->format)) {
            VkRenderingAttachmentInfo a = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v,
                                           .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                           .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
            if (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { da = a; has_d = true; pass_depth = b->format; }
            if (b->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { sa = a; has_s = true; pass_stencil = b->format; }
            uint32_t lv = st.rt.has_dview && (st.rt.dview.setmask & 1) ? st.rt.dview.base_level : 0;
            uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
            if (!w) { renderer_texture_scale(st.rt.depth, &pass_sx, &pass_sy); w = ew; }
            if (ew < minw) minw = ew;
            if (eh < minh) minh = eh;
            if (!pass_ncolor) pass_samples = b->samples;
        }
    }
    if (!w) { pass_sx = pass_sy = 1; minw = minh = 16; }
    pass_w = minw; pass_h = minh;
#ifdef __ANDROID__
    if (g_vk.mali_rp_merge_opt && g_mali_dclears.count > 0) {
        VkImage mat_imgs[9];
        int nmat = 0;
        bool consumed = false;
        for (uint32_t i = 0; i < pass_ncolor && i < 8; i++) {
            if (!ca[i].imageView || !st.rt.color[i] || !st.rt.color[i]->backend) continue;
            VkImage img = ((TexBackend *)st.rt.color[i]->backend)->image;
            uint32_t clv = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 1) ? st.rt.cview[i].base_level : 0;
            uint32_t cly = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 2) ? st.rt.cview[i].min_layer : 0;
            VkClearColorValue cc = {0};
            bool need_mat = false;
            if (mali_dclear_consume_color(&g_mali_dclears, img, clv, cly, pass_color[i], minw, minh,
                                          &cc, &need_mat)) {
                ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                ca[i].clearValue.color = cc;
                consumed = true;
            } else if (need_mat && nmat < 9) {
                mat_imgs[nmat++] = img;
            }
        }
        if ((has_d || has_s) && st.rt.depth && st.rt.depth->backend) {
            VkImage img = ((TexBackend *)st.rt.depth->backend)->image;
            uint32_t dlv = st.rt.has_dview && (st.rt.dview.setmask & 1) ? st.rt.dview.base_level : 0;
            uint32_t dly = st.rt.has_dview && (st.rt.dview.setmask & 2) ? st.rt.dview.min_layer : 0;
            VkFormat dsf = has_d ? pass_depth : pass_stencil;
            bool got_d = false, got_s = false, need_mat = false;
            float dval = 0.0f;
            uint32_t sval = 0;
            mali_dclear_consume_ds(&g_mali_dclears, img, dlv, dly, dsf, minw, minh, has_d, has_s,
                                   &got_d, &dval, &got_s, &sval, &need_mat);
            if (got_d) {
                da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                da.clearValue.depthStencil.depth = dval;
                consumed = true;
            }
            if (got_s) {
                sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                sa.clearValue.depthStencil.stencil = sval;
                consumed = true;
            }
            if (need_mat && nmat < 9) mat_imgs[nmat++] = img;
        }
        if (nmat > 0) {
            for (int k = 0; k < nmat; k++) vk_mali_rp_flush_clears_for(mat_imgs[k]);
            cb = vk_cmd();
        } else if (consumed) {
            mali_dclear_publish_count();
        }
    }
#endif
    // A pass that begins with clears of whole attachments (BOTW's G-buffer, its light buffers): their load operations
    // clear instead. Loaded and then cleared by vkCmdClearAttachments, a tiler read each attachment from memory into
    // every bin first, for nothing. Only the clears right at the start, one after another (the same scissor), each over
    // the whole render area with every channel, and none while copy aliases wait for a write (alias_before_write runs
    // at each clear). From TOTKRecompAndroid (GPU 18.4 -> 18.1 ms there). LARECOMP_NO_CLEAR_LOAD=1: off;
    // LARECOMP_AB=<n>:clrload, side 0: as before.
    nlclear = 0;
    uint32_t cleared_at_load = 0;
    {
        static int off = -1;
        if (off < 0) off = getenv("LARECOMP_NO_CLEAR_LOAD") != NULL;
        const CmdRec *q = g_cur_rec;
        if (!off && AB("clrload") != 0 && !naliases && q && (q->op == CMD_CLEAR_COLOR || q->op == CMD_CLEAR_DEPTH_STENCIL) &&
            w && minw != UINT32_MAX) {
            float s0 = vp_sx, s1 = vp_sy, s2 = vp_ox, s3 = vp_oy;
            vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
            VkRect2D rc = scissor_rect();
            vp_sx = s0; vp_sy = s1; vp_ox = s2; vp_oy = s3;
            bool whole = rc.offset.x == 0 && rc.offset.y == 0 && rc.extent.width >= minw && rc.extent.height >= minh;
            uint32_t done = 0;  // (colour slots bits 0-7, depth 8, stencil 9: one clear each)
            for (int k = 0; whole && k < 16 && q->size; k++) {
                uint32_t asp = 0;
                if (q->op == CMD_CLEAR_COLOR) {
                    int idx = (int)q->x[0];
                    if (idx < 0 || idx >= (int)pass_ncolor || !ca[idx].imageView || (q->x[2] & 0xF) != 0xF || (done >> idx & 1)) break;
                    ca[idx].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    memcpy(ca[idx].clearValue.color.float32, q->extra, 16);
                    done |= 1u << idx;
                    asp = 1;
                } else if (q->op == CMD_CLEAR_DEPTH_STENCIL) {
                    bool dz = q->x[0] != 0 && has_d && !(done >> 8 & 1);
                    bool sz = has_s && st.rt.depth && renderer_format_has_stencil(st.rt.depth->format) && q->x[2] != 0 &&
                              (q->x[2] & 0xFF) == 0xFF && !(done >> 9 & 1);
                    if (q->x[0] != 0 && !dz) break;  // (a depth clear it can't take: left to vkCmdClearAttachments, and the rest)
                    if (dz) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil.depth = q->f[0]; done |= 1u << 8; asp |= 1; }
                    if (sz) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil.stencil = (uint32_t)q->x[1]; done |= 1u << 9; asp |= 2; }
                    if (!asp) break;
                } else break;
                lclear[nlclear].rec = q, lclear[nlclear].aspects = asp, nlclear++;
                q = (const CmdRec *)((const uint8_t *)q + q->size);
            }
            // The clear scanner distinguishes depth and stencil; feedback tracks their shared image.
            cleared_at_load = (done & 0xffu) | ((done >> 8) ? 1u << 8 : 0);
        }
#ifdef __ANDROID__
        if (g_mali_ct_lclear && g_vk.mali_rp_merge_opt && q && q->op == CMD_CLEAR_TEXTURE &&
            !nlclear && !naliases && pass_ncolor == 1 && ca[0].imageView && w && minw != UINT32_MAX) {
            const struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } *ct =
                (const void *)q->extra;
            ca[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            memcpy(ca[0].clearValue.color.float32, ct->color, 16);
            lclear[0].rec = q;
            lclear[0].aspects = 1;
            nlclear = 1;
        }
#endif
    }
    if (unowned_wb) {
        for (uint32_t i = 0; i < pass_ncolor && i < 8; i++) {
            if (!((unowned_wb >> i) & 1) || !ca[i].imageView) continue;
            if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && att_ew[i] <= minw && att_eh[i] <= minh) continue;
            if (vk_tex_upload_for_load(st.rt.color[i])) {
                vk_mali_bar_on_nonfrag_prod(&g_mali_bar);
                bool armed_inplace = false;
                for (int k = 0; k < ninplace; k++) armed_inplace |= inplace_tex[k] == st.rt.color[i];
                if (!armed_inplace) snapshots_invalidate_for(st.rt.color[i], "cpu-upload");
            }
        }
    }
    uint8_t roaa_mode = VK_RP_ROAA_NONE;
    bool pass_needs_nonfrag = false;
#ifdef __ANDROID__
    bool pass_can_roaa = false;
    uint64_t roaa_rt_sig = 0;
    if (g_vk.classic_roaa && pass_samples == 1 && pass_ncolor > 0 && pass_ncolor <= 8 &&
        !(st.rt.color[0] && renderer_texture_presented(st.rt.color[0]))) {
        uint32_t max_ia = g_vk.props.limits.maxPerStageDescriptorInputAttachments < g_vk.props.limits.maxDescriptorSetInputAttachments
                        ? g_vk.props.limits.maxPerStageDescriptorInputAttachments
                        : g_vk.props.limits.maxDescriptorSetInputAttachments;
        if (pass_ncolor <= max_ia) {
            pass_can_roaa = true;
            for (uint32_t i = 0; i < pass_ncolor; i++) {
                if (!ca[i].imageView) continue;
                if (!pass_color_tex[i] || !vk_tex_can_input_att(pass_color_tex[i]) ||
                    pass_att_w[i] != minw || pass_att_h[i] != minh || pass_color[i] == VK_FORMAT_UNDEFINED) {
                    pass_can_roaa = false;
                    break;
                }
            }
            if (pass_can_roaa)
                roaa_rt_sig = mali_roaa_rt_sig(pass_ncolor, pass_color,
                                               pass_depth != VK_FORMAT_UNDEFINED ? pass_depth : pass_stencil,
                                               pass_samples);
        }
    }
    bool need_narrow = g_vk.mali_narrow_barriers && !g_mali_bar.nonfrag_hazard && g_mali_bar.unseen_by_nonfrag;
    pass_needs_nonfrag = need_narrow;
    if (g_vk.mali_rp_store_opt || (g_vk.classic_roaa && pass_can_roaa && !cur_draw_has_lr) || need_narrow) {
        if (g_cur_rec)
            roaa_mode = mali_lookahead_pass_ops(ca, &da, &sa, has_d, has_s,
                                                pass_can_roaa && !cur_draw_has_lr, roaa_rt_sig,
                                                need_narrow, &pass_needs_nonfrag);
        else
            g_mali_pass_store_none_mask = 0;
    }
    if (cur_draw_has_lr && pass_can_roaa) roaa_mode = VK_RP_ROAA_SINGLE;
#else
    (void)cur_draw_has_lr;
#endif
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {minw, minh}}, .layerCount = 1,
                          .colorAttachmentCount = pass_ncolor, .pColorAttachments = ca,
                          .pDepthAttachment = has_d ? &da : NULL, .pStencilAttachment = has_s ? &sa : NULL};
    {   // A destroyed view reaching the driver (#176, Mali: a crash in vkCmdBeginRendering after ~30 min): say which
        // (textures.c vk_view_is_dead; LARECOMP_CHECK_VIEWS=0 off)
        extern bool vk_view_is_dead(VkImageView v);
        static int nlog;
        int bad = -1;
        for (uint32_t i = 0; i < pass_ncolor && bad < 0; i++) if (vk_view_is_dead(ca[i].imageView)) bad = (int)i;
        if (bad < 0 && has_d && vk_view_is_dead(da.imageView)) bad = 8;
        if (bad < 0 && has_s && vk_view_is_dead(sa.imageView)) bad = 9;
        if (bad >= 0) {
            NvnTexture *t = bad < 8 ? st.rt.color[bad] : st.rt.depth;
            TexBackend *b = t ? t->backend : NULL;
            if (nlog++ < 50)
                LOG("[vk] DEAD VIEW in a pass: slot %d tex %p addr %llx %ux%u nvn %#x backend %p image %p frame %llu\n", bad,
                    (void *)t, t ? (unsigned long long)t->addr : 0ull, t ? t->width : 0, t ? t->height : 0, t ? t->format : 0,
                    (void *)b, b ? (void *)b->image : NULL, (unsigned long long)vk_frame_counter());
        }
    }
    {
        static int no_barrier = -1;  // (LARECOMP_VK_NO_PASS_BARRIER=1: none - unsafe, a measurement of what it costs)
        if (no_barrier < 0) no_barrier = getenv("LARECOMP_VK_NO_PASS_BARRIER") != NULL;
        extern int vk_ab(const char *what);
        if (!no_barrier && AB("nobarrier") != 1) {
            cb = vk_cmd();
            if (!g_vk.mali_narrow_barriers) {
                vk_full_barrier(cb);  // passes, copies and dispatches see each other's results
            } else {
                VkMemoryBarrier2 mb;
                MaliPassBarrierPlan bp = vk_mali_bar_pass_entry_plan(&g_mali_bar, pass_needs_nonfrag, &mb);
                if (bp == MALI_BAR_FULL) {
                    vk_full_barrier(cb);
                } else if (bp == MALI_BAR_NARROW_FRAG) {
                    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
                    vkCmdPipelineBarrier2(cb, &di);
                    stat_bar_narrow++;
                } else {
                    stat_bar_elided++;
                }
            }
        }
    }
    vk_pass_ring_note(pass_dup_null, nfeedback, ninplace);  // (a crash report's last passes: rpcompat.c)
    if (!vk_begin_rendering_ex2(cb, &ri, pass_color, pass_depth != VK_FORMAT_UNDEFINED ? pass_depth : pass_stencil,
                                (VkSampleCountFlagBits)pass_samples, roaa_mode, true)) {
        return;
    }
    memset(pass_cview_vk, 0, sizeof pass_cview_vk);
    for (uint32_t i = 0; i < pass_ncolor && i < 8; i++) pass_cview_vk[i] = ca[i].imageView;
#ifdef __ANDROID__
    if (mali_tile_stats) {
        unsigned colors = 0, loads = 0;
        for (uint32_t i = 0; i < pass_ncolor; i++) {
            if (!ca[i].imageView) continue;
            colors++;
            loads += ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        mali_mrt_pass = colors >= 3 && has_d;
        mali_pass_feedback = false;
        if (mali_mrt_pass) {
            atomic_fetch_add_explicit(&mali_tiles.mrt_passes, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&mali_tiles.mrt_color_loads, loads, memory_order_relaxed);
        }
    }
#endif
    pass_roaa_mode = roaa_mode;
    pass_subpass = 0;
    if (roaa_mode == VK_RP_ROAA_SINGLE) stat_roaa_mode1_passes++;
    else if (roaa_mode == VK_RP_ROAA_SPLIT2) stat_roaa_mode2_passes++;
    if (g_debug_frame) pass_dump_b = st.rt.ncolor && st.rt.color[0] ? st.rt.color[0]->backend : NULL;
    pass_dump_layer = ~0u;
    if (g_debug_frame && !pass_dump_b && st.rt.depth && st.rt.depth->backend) {  // depth only (shadow maps)
        pass_dump_b = st.rt.depth->backend;
        pass_dump_layer = st.rt.has_dview && (st.rt.dview.setmask & 2) ? st.rt.dview.min_layer : 0;
    }
    {   extern uint64_t nvn_watch_texaddr(void);
        uint64_t wa = nvn_watch_texaddr();
        for (int i = 0; wa && i < st.rt.ncolor; i++)
            if (st.rt.color[i] && st.rt.color[i]->addr <= wa && wa < st.rt.color[i]->addr + tegra_total_size(&st.rt.color[i]->layout))
                LOG("[watch] frame %llu: render target %d %ux%ux%u fmt %#x target %u at %llx (%p) view %d setmask %#x layer %u+%u level %u\n",
                    (unsigned long long)renderer_present_count(), i, st.rt.color[i]->width, st.rt.color[i]->height,
                    st.rt.color[i]->depth, st.rt.color[i]->format, st.rt.color[i]->target, (unsigned long long)st.rt.color[i]->addr,
                    (void *)st.rt.color[i], st.rt.has_cview[i], st.rt.cview[i].setmask, st.rt.cview[i].min_layer,
                    st.rt.cview[i].num_layers, st.rt.cview[i].base_level);
    }
    ss_forget();  // (whatever ran between the passes may have set its own state)
    in_pass = true;
    pass_written = cleared_at_load;
    pass_att_used = 0;
    gp_current = row;
    if (row) gp_attachments_begin(row, &ri, pass_color, pass_depth, pass_stencil, pass_samples, pass_dup_null, nlclear);
#ifdef __ANDROID__
    if (g_vk.mali_rp_merge_opt) {
        for (uint32_t i = 0; i < pass_ncolor && i < 8; i++)
            if (ca[i].imageView && ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) pass_written |= 1u << i;
        if ((has_d && da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) || (has_s && sa.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR))
            pass_written |= 1u << 8;
        g_mali_pass_draws = 0;
        VkImage aimgs[MALI_ACTIVE_PASS_ATT_MAX];
        int n_a = 0;
        for (uint32_t i = 0; i < pass_ncolor && i < 8 && n_a < MALI_ACTIVE_PASS_ATT_MAX; i++)
            if (ca[i].imageView && st.rt.color[i] && st.rt.color[i]->backend)
                aimgs[n_a++] = ((TexBackend *)st.rt.color[i]->backend)->image;
        if ((has_d || has_s) && st.rt.depth && st.rt.depth->backend && n_a < MALI_ACTIVE_PASS_ATT_MAX)
            aimgs[n_a++] = ((TexBackend *)st.rt.depth->backend)->image;
        mali_active_pass_begin(&g_mali_active_pass, aimgs, n_a);
    }
#endif
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    stat_passes++;
}
static void begin_pass(void) { begin_pass_ex(false); }

static void pass_size(int *w, int *h) {
    *w = *h = 0;
    for (int i = 0; i < st.rt.ncolor && !*w; i++)
        if (st.rt.color[i]) { *w = (int)st.rt.color[i]->width; *h = (int)st.rt.color[i]->height; }
    if (!*w && st.rt.depth) { *w = (int)st.rt.depth->width; *h = (int)st.rt.depth->height; }
    *w = (int)lroundf(*w * pass_sx);
    *h = (int)lroundf(*h * pass_sy);
}

static bool g_wide_backdrop;  // (this draw is a layout pane showing a target widened to the window: cbuf_info, scissor_rect)
static bool g_off_layout;  // (this draw is a menu layout's pane placed past the 16:9 screen's sides: scissor_rect)
extern void widescreen_map_seen(void);
extern bool widescreen_map_open(float wide);
extern bool widescreen_map_centred(float wide);
extern bool widescreen_center_map(void);

static VkRect2D scissor_rect(void) {
    int w, h;
    pass_size(&w, &h);
    if (!w) return (VkRect2D){{0, 0}, {pass_w, pass_h}};
    int x = st.scissor[0][0], y = st.scissor[0][1], sw = st.scissor[0][2], sh = st.scissor[0][3];
    float sx = vp_sx, sy = vp_sy, ox = vp_ox, oy = vp_oy;
    {   // The minimap group up top (widescreen.c widescreen_hud_top) and narrow world HUD edge anchors
        // (widescreen_hud_anchor): move scissors alongside their panes in guest target coordinates before scaling.
        extern float widescreen_hud_top(float x, float y);
        extern float widescreen_hud_anchor(float x, float y);
        NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        if (t0 && vk_texture_scale_group(t0) == RS_OUT && sw < 16384 && sh < 16384 &&
            !(x <= 0 && y <= 0 && x + sw >= (int)t0->width && y + sh >= (int)t0->height)) {
            float k = t0->height / 720.0f;  // (target pixels a layout unit)
            float lx = (x + sw * 0.5f - t0->width * 0.5f) / k, ly = (t0->height * 0.5f - (y + sh * 0.5f)) / k;
            float dy = widescreen_hud_top(lx, ly) + widescreen_hud_anchor(lx, ly);
            if (dy != 0) y -= (int)lroundf(dy * k);
        }
    }
    {   // Widescreen (1.8.2): the HUD's camera widens with the scene's (widescreen.c rt_persp_update), which puts the 16:9
        // layout in the centred 16:9 part of the wide final image - a scissor of part of that image (the minimap's) goes
        // there too: scaled straight across, it cut the minimap's left half off
        extern bool widescreen_ui_centred(void);
        NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        if (t0 && !ox && !oy && fabsf(sx - sy) > 0.01f * sy && !(x <= 0 && y <= 0 && x + sw >= (int)t0->width && y + sh >= (int)t0->height) &&
            widescreen_ui_centred() && vk_texture_scale_group(t0) == RS_OUT) {
            // (and moves with the HUD's panes out to the edge: widescreen_hud_shift, in 1280-wide layout units)
            extern float widescreen_hud_shift(float x, float y);
            extern float widescreen_factor(void);
            float k = t0->width / 1280.0f, g = widescreen_factor();
            x += (int)lroundf(widescreen_hud_shift(((float)x + sw * 0.5f - t0->width * 0.5f) / k,
                                                   (t0->height * 0.5f - (y + sh * 0.5f)) / (t0->height / 720.0f)) * k);
            if (widescreen_map_open(g)) {  // (the map's clips spread out with its stretched terrain: width for wide, height for tall)
                if (g > 1.001f) {
                    if (widescreen_map_centred(g)) {}  // (centred at 16:9: nothing spread)
                    else {
                    float c = (x + sw * 0.5f - t0->width * 0.5f) * g;
                    sw = (int)lroundf(sw * g), x = (int)lroundf(t0->width * 0.5f + c - sw * 0.5f);
                    }
                } else if (g < 0.999f && !widescreen_center_map()) {
                    float c = (y + sh * 0.5f - t0->height * 0.5f) / g;
                    sh = (int)lroundf(sh / g), y = (int)lroundf(t0->height * 0.5f + c - sh * 0.5f);
                }
            }
            float u = fminf(sx, sy);
            ox = ((float)w - t0->width * u) * 0.5f, oy = ((float)h - t0->height * u) * 0.5f;
            sx = sy = u;
        }
    }
    if (sx != 1 || sy != 1 || ox != 0 || oy != 0) {
        double x0 = floor(x * (double)sx + ox), y0 = floor(y * (double)sy + oy);
        double x1 = ceil(((double)x + sw) * sx + ox), y1 = ceil(((double)y + sh) * sy + oy);
        if (sw >= 16384) x1 = 1e9;
        if (sh >= 16384) y1 = 1e9;
        if (x1 > 1e9) x1 = 1e9;
        if (y1 > 1e9) y1 = 1e9;
        x = (int)x0; y = (int)y0; sw = (int)(x1 - x0); sh = (int)(y1 - y0);
    }
    if (x < 0) { sw += x; x = 0; }
    if (y < 0) { sh += y; y = 0; }
    if (w > (int)pass_w) w = (int)pass_w;
    if (h > (int)pass_h) h = (int)pass_h;
    {   // ... and in the menus (pause, map) their layouts' panes and text stay in the 16:9 screen's part: pieces it
        // never shows (a black box right of the inventory's item description, the pages sliding in and out). The panes
        // as wide as the layout (the bars across the top and bottom) and the pictures of the world reach past it
        // (g_off_layout, draw_). Not behind a rune or weapon picker: the HUD is out at the screen's edges
        extern bool widescreen_ui_centred(void);
        extern bool widescreen_in_menu(void);
        extern bool widescreen_picker(void);
        extern float widescreen_factor(void);
        NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        float g = widescreen_factor();
        if (t0 && g_off_layout && g > 1.001f && widescreen_ui_centred() && widescreen_in_menu() && !widescreen_picker() &&
            !widescreen_map_open(g) && vk_texture_scale_group(t0) == RS_OUT) {
            int b0 = (int)floorf(w * (1 - 1 / g) * 0.5f), b1 = w - b0;
            if (x < b0) { sw -= b0 - x; x = b0; }
            if (x + sw > b1) sw = b1 - x;
        }
    }
    if (x >= w || y >= h) { x = y = 0; sw = sh = 0; }
    if (x + sw > w) sw = w - x;
    if (y + sh > h) sh = h - y;
    if (sw < 0) sw = 0;
    if (sh < 0) sh = 0;
    return (VkRect2D){{x, y}, {(uint32_t)sw, (uint32_t)sh}};
}

static void apply_scissor(void) {
    VkRect2D r = scissor_rect();
    if (!ss_need(SS_SC, !memcmp(&r, &ss.sc, sizeof r))) return;
    ss.sc = r;
    vkCmdSetScissor(vk_cmd(), 0, 1, &r);
}

// Metal convention (y up in NDC, origin top-left) through a negative-height viewport.
static void set_viewport(float x, float y, float w, float h, float zn, float zf) {
    if (w <= 0) w = 1;
    if (h == 0) h = 1;
    VkViewport vp = {x, y + h, w, -h, fminf(fmaxf(zn, 0), 1), fminf(fmaxf(zf, 0), 1)};
    if (!ss_need(SS_VP, !memcmp(&vp, &ss.vp, sizeof vp))) return;
    ss.vp = vp;
    vkCmdSetViewport(vk_cmd(), 0, 1, &vp);
}

// ================================================================== clears
static VkPipelineLayout pc_layout(void) {  // push constants only (clears)
    static VkPipelineLayout l;
    if (!l) {
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1,
                                         .pPushConstantRanges = &r};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l));
    }
    return l;
}

static const VkDynamicState DYN[] = {
    VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
    VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE};
// (the last two are extended dynamic state 2's: without it, pipeline state - PipeKey.prim_restart, depth bias always on;
// without extended dynamic state at all, the eight before them too - PipeKey.fx, clear_pipeline)
#define NDYN_CORE 7  // (Vulkan 1.0's, the first ones above)
#define NDYN (!g_vk.eds ? NDYN_CORE : sizeof DYN / sizeof DYN[0] - (g_vk.eds2 ? 0 : 2))

// Fixed-function state that isn't part of a pipeline is set explicitly on every bind (it persists across pipelines).
static void dyn_defaults(VkCommandBuffer cb) {
    vkCmdSetDepthBias(cb, 0, 0, 0);
    if (g_vk.eds2) vkCmdSetDepthBiasEnable(cb, VK_FALSE);
    float bc[4] = {0, 0, 0, 0};
    vkCmdSetBlendConstants(cb, bc);
    vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    vkCmdSetCullMode(cb, VK_CULL_MODE_NONE);
    vkCmdSetFrontFace(cb, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    vkCmdSetDepthTestEnable(cb, VK_FALSE);
    vkCmdSetDepthWriteEnable(cb, VK_FALSE);
    vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
    vkCmdSetStencilTestEnable(cb, VK_FALSE);
    vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP,
                      VK_COMPARE_OP_ALWAYS);
    if (g_vk.eds2) vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
}

typedef struct { uint64_t key; VkPipeline pipe; } PipeEnt;
#define CLEAR_TAB 256
static PipeEnt clear_tab[CLEAR_TAB];

static VkPipeline clear_pipeline(int index, int kind, uint32_t mask, bool depth, bool stencil) {
    uint64_t key = 0xcbf29ce484222325ull;
#define MIX(v) do { uint64_t v_ = (uint64_t)(v); for (int b_ = 0; b_ < 8; b_++) { key ^= (v_ >> (b_ * 8)) & 0xFF; key *= 0x100000001B3ull; } } while (0)
    MIX(index); MIX(kind); MIX(mask); MIX(depth); MIX(stencil); MIX(pass_ncolor); MIX(pass_depth); MIX(pass_stencil); MIX(pass_samples);
    MIX(pass_roaa_mode); MIX(pass_subpass);
    for (uint32_t i = 0; i < pass_ncolor; i++) MIX(pass_color[i]);
    uint32_t slot = (uint32_t)key & (CLEAR_TAB - 1);
    for (int p = 0; p < CLEAR_TAB; p++, slot = (slot + 1) & (CLEAR_TAB - 1)) {
        if (clear_tab[slot].key == key) return clear_tab[slot].pipe;
        if (!clear_tab[slot].key) break;
    }
    char fsname[32];
    if (index >= 0) snprintf(fsname, sizeof fsname, "clear.frag.%c%d", kind == 1 ? 'i' : kind == 2 ? 'u' : 'f', index);
    else snprintf(fsname, sizeof fsname, "clear.frag.none");
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vk_builtin_shader("clear.vert"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = vk_builtin_shader(fsname), .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = (VkSampleCountFlagBits)pass_samples};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba[8] = {0};
    for (uint32_t i = 0; i < pass_ncolor; i++)
        if ((int)i == index) cba[i].colorWriteMask = mask & 0xF;
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = pass_ncolor, .pAttachments = cba};
#ifdef VK_EXT_rasterization_order_attachment_access
    if (g_vk.classic_roaa && g_vk.roaa_color && vk_rp_subpass_is_roaa(pass_roaa_mode, pass_subpass))
        cb.flags |= VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;
#endif
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = NDYN, .pDynamicStates = DYN};
    if (!g_vk.eds) {  // (no extended dynamic state: as clear() sets them)
        ds.depthTestEnable = ds.depthWriteEnable = depth;
        ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        ds.stencilTestEnable = stencil;
        ds.front = ds.back = (VkStencilOpState){VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS};
    }
    VkPipelineRenderingCreateInfo rinfo = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = pass_ncolor,
                                           .pColorAttachmentFormats = pass_color, .depthAttachmentFormat = pass_depth,
                                           .stencilAttachmentFormat = pass_stencil};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rinfo, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = pc_layout()};
    if (!g_vk.dyn_render) {  // (no dynamic rendering: against a compatible render pass, rpcompat.c)
        VkRenderPass crp = vk_rp_compat_ex2(pass_ncolor, pass_color, pass_depth, pass_stencil, ms.rasterizationSamples,
                                            pass_roaa_mode, true);
        if (!crp) return VK_NULL_HANDLE;
        pi.pNext = rinfo.pNext, pi.renderPass = crp, pi.subpass = pass_subpass;
    }
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p) != VK_SUCCESS) LOG("[vk] clear pipeline failed\n");
    if (!p) return VK_NULL_HANDLE;
    clear_tab[slot].key = key;
    clear_tab[slot].pipe = p;
    return p;
}

#ifdef __ANDROID__
static void mali_check_store_none_write(uint32_t write_mask, const char *where) {
    if (!g_vk.mali_rp_store_opt || !in_pass) return;
    uint32_t bad = write_mask & g_mali_pass_store_none_mask;
    if (bad) {
        static int nlog;
        if (nlog++ < 20)
            LOG("[mali-rp] INVARIANT VIOLATION (%s): wrote mask %#x against STORE_OP_NONE mask %#x\n",
                where, write_mask, g_mali_pass_store_none_mask);
    }
}

static uint32_t mali_draw_store_write_mask(uint32_t draw_w) {
    static int nodt = -1;
    if (nodt < 0) nodt = getenv("LARECOMP_NO_DEPTH_TEST") != NULL;
    uint32_t actual_w = draw_w & 0xFFu;
    if (pass_depth != VK_FORMAT_UNDEFINED && vk_mali_depth_state_writes(st.ds[0] && !nodt, st.ds[1] != 0))
        actual_w |= 1u << 8;
    if (pass_stencil != VK_FORMAT_UNDEFINED) {
        uint32_t ops = (uint32_t)st.ds[5] | ((uint32_t)st.ds[6] << 8) | ((uint32_t)st.ds[7] << 16);
        if (vk_mali_stencil_state_writes(st.ds[3] != 0, ops, st.stencil_mask[0], st.stencil_mask[1]))
            actual_w |= 1u << 9;
    }
    return actual_w;
}
#endif

static void clear(int index, int kind, const void *color, uint32_t mask, bool depth, float dval, bool stencil, uint32_t sval,
                  uint32_t smask) {
#ifdef __ANDROID__
    if (g_vk.mali_rp_store_opt && in_pass && !st.rt_dirty && g_mali_pass_store_none_mask) {
        uint32_t cw = 0;
        if (index >= 0 && index < 8 && (mask & 0xF)) cw |= 1u << (uint32_t)index;
        if (index < 0) {
            if (depth && pass_depth != VK_FORMAT_UNDEFINED) cw |= 1u << 8;
            if (stencil && pass_stencil != VK_FORMAT_UNDEFINED && (smask & 0xFF)) cw |= 1u << 9;
        }
        if (cw & g_mali_pass_store_none_mask) st.rt_dirty = true;
    }
#endif
    begin_pass();
    if (!in_pass) return;
    for (int i = 0; i < nlclear; i++) {  // (done by the pass's load operations: begin_pass - each once)
        if (lclear[i].rec != g_cur_rec) continue;
        uint32_t asp = lclear[i].aspects;
        lclear[i].rec = NULL;
        if (index >= 0 && (asp & 1)) return;
        if (index < 0) {
            if (asp & 1) depth = false;
            if (asp & 2) stencil = false;
            if (!depth && !stencil) return;
        }
    }
#ifdef __ANDROID__
    if (g_vk.mali_rp_store_opt) {
        uint32_t cw = 0;
        if (index >= 0 && index < 8 && (mask & 0xF)) cw |= 1u << (uint32_t)index;
        if (index < 0) {
            if (depth && pass_depth) cw |= 1u << 8;
            if (stencil && pass_stencil && (smask & 0xFF)) cw |= 1u << 9;
        }
        mali_check_store_none_write(cw, "clear");
    }
#endif
    VkCommandBuffer cb = vk_cmd();
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    VkRect2D rect = scissor_rect();
    if (!rect.extent.width || !rect.extent.height) return;
    if (index >= 0 && (index >= (int)pass_ncolor || pass_color[index] == VK_FORMAT_UNDEFINED)) return;
    uint32_t written = index >= 0 && (mask & 0xF) ? 1u << index : 0;
    if ((depth && pass_depth) || (stencil && pass_stencil && (smask & 0xFF))) written |= 1u << 8;
    bool simple = (index < 0 || (mask & 0xF) == 0xF) && (!stencil || (smask & 0xFF) == 0xFF);
    if (simple) {
        VkClearAttachment a[2];
        uint32_t n = 0;
        if (index >= 0) {
            a[n] = (VkClearAttachment){.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = (uint32_t)index};
            memcpy(a[n].clearValue.color.float32, color, 16);
            n++;
        }
        VkImageAspectFlags dsa = (depth && pass_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (stencil && pass_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (dsa) a[n++] = (VkClearAttachment){.aspectMask = dsa, .clearValue.depthStencil = {dval, sval}};
        VkClearRect cr = {rect, 0, 1};
        if (n) {
            vkCmdClearAttachments(cb, n, a, 1, &cr);
            if (gp_current)
                for (uint32_t i = 0; i < n; ++i) gp_attachments_clear(gp_current, rect, &a[i]);
            pass_written |= written;
        }
        return;
    }
    VkPipeline p = clear_pipeline(index, kind, mask, depth, stencil);
    if (!p) return;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    ss_forget();  // (its own pipeline and state: the next draw sets everything again)
    dyn_defaults(cb);
    if (depth) { vkCmdSetDepthTestEnable(cb, VK_TRUE); vkCmdSetDepthWriteEnable(cb, VK_TRUE); }
    if (stencil) {
        vkCmdSetStencilTestEnable(cb, VK_TRUE);
        vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE,
                          VK_COMPARE_OP_ALWAYS);
        vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, smask);
        vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, sval);
    }
    int w, h;
    pass_size(&w, &h);
    VkViewport vp = {0, 0, (float)(w ? w : (int)pass_w), (float)(h ? h : (int)pass_h), 0, 1};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &rect);
    float pc[8] = {0};
    if (color) memcpy(pc, color, 16);
    pc[4] = dval;
    vkCmdPushConstants(cb, pc_layout(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    ss.known &= ~SS_SETS;  // (another layout: the draws' sets are bound again)
    vkCmdDraw(cb, 3, 1, 0, 0);
    pass_written |= written;
}

// ================================================================== programs
#define MAX_BIND 96
#ifdef __ANDROID__
// Reflection is immutable once a program is published. Partition its bindings once, rather than scanning both
// stages twice per draw. Only metadata is reused: live buffers, texture views and UBO contents are still resolved.
typedef struct { uint8_t regular[MAX_BIND], deferred[MAX_BIND]; int nregular, ndeferred; } DescriptorPlan;
static void descriptor_plan(const VkBindingInfo *binds, int count, uint32_t set, DescriptorPlan *plan) {
    plan->nregular = plan->ndeferred = 0;
    for (int i = 0; i < count; i++) {
        const VkBindingInfo *b = &binds[i];
        if (b->set != set) continue;
        int ubo = b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        if (((b->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b->type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) && b->binding >= 32) ||
            (ubo && b->binding < 17) || b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            plan->regular[plan->nregular++] = (uint8_t)i;
        else if (ubo &&
                 (b->binding == 18 || b->binding == 19 || b->binding == GMAP_BUFFER_INDEX || b->binding == CBPATCH_BUFFER_INDEX))
            plan->deferred[plan->ndeferred++] = (uint8_t)i;
    }
}
#endif
#ifdef __ANDROID__
typedef struct { uint64_t vs_h, fs_h, key_h; uint32_t nv, nf; } PwProgId;
static _Atomic int pw_env = -2;  // -2 unread, -1 unset, 0 forced off, 1 forced on
static bool prewarm_enabled(void) {
    int e = atomic_load_explicit(&pw_env, memory_order_relaxed);
    if (e == -2) {
        const char *v = getenv("LARECOMP_PIPE_PREWARM");
        e = (v && *v) ? (atoi(v) != 0) : -1;
        atomic_store_explicit(&pw_env, e, memory_order_relaxed);
    }
    return e >= 0 ? e != 0 : __atomic_load_n(&g_settings.pipe_prewarm, __ATOMIC_RELAXED);
}
#endif
typedef struct Prog {
    ShaderInfo *vi, *fi;
    uint64_t code[2], cmax[2];  // guest addresses retained for translation and diagnostics
    size_t const_bytes[2];
    ShaderKey vkey, fkey;
    VkShaderModule vs, fs;
    VkBindingInfo binds[MAX_BIND];
    int nbinds;
#ifdef __ANDROID__
    DescriptorPlan descriptor_plans[2];
    PwProgId pw_id;
#endif
    VkDescriptorSetLayout set_layout[2];
    VkPipelineLayout layout;
    bool vs_uses_vid;
    uint32_t fs_out_mask;  // fi->out_mask: the render targets the fragment shader writes (read by every draw; in
                           // ShaderInfo it sits 1.4 KB in, past the 64 textures - a cache miss each draw, ~7% of the
                           // render thread on the POCO F7 Ultra: draw_writes)
    uint64_t fs_hash;      // hmix(code[1] + 0x30, 0x200) computed once on creation (immutable guest shader bytes)
    uint8_t fs_gather;     // (up_fix) the fragment stage's first gathered texture: 1 none, 2 + its slot
    _Atomic int state;  // 0 building, 1 ready, 2 failed
    _Atomic int urgent; // 1: synchronous draw waiting on this program
    uint32_t bump_frame; // (prog_bump) the frame its queued job last moved to the queue head
    uint64_t meta_h1[2], meta_h2[2];
    bool meta_key_ok[2];
    uint8_t fetch_n, fetch_slot[4], fetch_att[4];  // (LARECOMP_FEEDBACK_INPUT_ATT: fragment textures read as input attachments)
    uint8_t evict;      // (prog_evict, vk_exec_reset) 1: to be freed, 2: kept - a pipeline of its still building
    uint32_t used_s;    // when a draw last used it (g_exec_s), and that submission (prog_evict)
    uint64_t used_seq;
    struct Prog *ivar;       // (draw_) the variant for the integer texture slots ivar_mask last named
    uint32_t ivar_mask[4];   // (vkey / fkey tex_uint, tex_sint)
#ifdef __ANDROID__
    uint64_t vs_spv_hash, fs_spv_hash;
    uint32_t vs_nwords, fs_nwords;
#endif
} Prog;

static VkPipelineLayout make_layout(Prog *p, int nsets, VkShaderStageFlags s0, VkShaderStageFlags s1) {
#ifdef __ANDROID__
    for (int set = 0; set < nsets; set++) descriptor_plan(p->binds, p->nbinds, (uint32_t)set, &p->descriptor_plans[set]);
#endif
    p->set_layout[0] = vk_set_layout(p->binds, p->nbinds, 0, s0);
    if (nsets > 1) p->set_layout[1] = vk_set_layout(p->binds, p->nbinds, 1, s1);
    VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = (uint32_t)nsets,
                                     .pSetLayouts = p->set_layout};
    VkPipelineLayout l;
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l));
    return l;
}

static void save_glsl(const char *src, uint64_t addr, const char *suffix) {
    if (!getenv("LARECOMP_SAVE_MSL")) return;
#ifdef __ANDROID__
    char path[1100];  // (in the data folder, where adb reads it: <external files>/build/glsl)
    snprintf(path, sizeof path, "%s/build", rt_data_root());
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/build/glsl", rt_data_root());
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/build/glsl/%llx_%s.glsl", rt_data_root(), (unsigned long long)addr, suffix);
#else
    mkdir("build/glsl", 0755);
    char path[256];
    snprintf(path, sizeof path, "build/glsl/%llx_%s.glsl", (unsigned long long)addr, suffix);
#endif
    FILE *f = fopen(path, "w");
    if (f) { fputs(src, f); fclose(f); }
}

#ifdef __ANDROID__
// LARECOMP_SHADER_SUBST=<folder>: a translated shader replaced by <folder>/<code address>_<vs|fs>.glsl when there is
// one (the names build/glsl uses), for measuring a hand-edited variant in the game (GPU times, LARECOMP_SHADER_STATS)
static void subst_glsl(ShaderInfo *si, uint64_t addr, const char *suffix) {
    const char *dir = getenv("LARECOMP_SHADER_SUBST");
    if (!dir || !si || !si->msl) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%llx_%s.glsl", dir, (unsigned long long)addr, suffix);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = n > 0 ? malloc((size_t)n + 1) : NULL;
    if (s && fread(s, 1, (size_t)n, f) == (size_t)n) {
        s[n] = 0;
        free(si->msl);
        si->msl = s;
        LOG("[shader] %s substituted\n", path);
    } else free(s);
    fclose(f);
}
#endif

// Persist Maxwell translation metadata (.smeta) beside .spv so warm restarts skip maxwell_translate and shaderc (LARECOMP_META_CACHE=0: off).
#ifdef __ANDROID__
static pthread_once_t meta_cache_env_once = PTHREAD_ONCE_INIT;
static bool meta_cache_env_on;
static void init_meta_cache_env(void) {
    const char *e = getenv("LARECOMP_META_CACHE");
    meta_cache_env_on = !(e && atoi(e) == 0) &&
                        !getenv("LARECOMP_VK_NO_SPIRV_CACHE") && !getenv("LARECOMP_SAVE_MSL") &&
                        !getenv("LARECOMP_DUMP_FS") && !getenv("LARECOMP_SHADER_SUBST") &&
                        !getenv("LARECOMP_SHADER_PATCH");
}
#endif

static bool meta_cache_on(void) {
#ifdef __ANDROID__
    pthread_once(&meta_cache_env_once, init_meta_cache_env);
    return meta_cache_env_on && !maxwell_dbg_code && !maxwell_dbg_vs;
#else
    return false;
#endif
}

// Pair-keyed .smeta support for MW_PERF_VSTRIM (LARECOMP_VSTRIM_META=0: rollback to async-only under VSTRIM).
static bool vstrim_meta_on(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) {
        const char *e = getenv("LARECOMP_VSTRIM_META");
        v = (!e || atoi(e) != 0) ? 1 : 0;
        atomic_store_explicit(&on, v, memory_order_relaxed);
    }
    return v != 0;
}

static bool prog_meta_allowed(const Prog *p) {
    return meta_cache_on() && !p->fkey.emulate_linear_inputs && !p->fetch_n &&
           (!(p->vkey.perf & MW_PERF_VSTRIM) || vstrim_meta_on());
}

static bool prog_compute_vs_meta_key(const Prog *p, uint32_t vs_tf, uint32_t fs_tf, uint64_t *out_h1, uint64_t *out_h2) {
    uint64_t vs_h1 = 0, vs_h2 = 0;
    if (!mw_stage_key((const uint8_t *)(uintptr_t)p->code[0], p->cmax[0], p->const_bytes[0], STAGE_VERTEX, &p->vkey,
                      vs_tf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &vs_h1, &vs_h2))
        return false;
    if (!(p->vkey.perf & MW_PERF_VSTRIM)) {
        *out_h1 = vs_h1;
        *out_h2 = vs_h2;
        return true;
    }
    ShaderKey fs_pre = p->fkey;
    fs_pre.vs_out_mask = 0;
    uint64_t fs_pre_h1 = 0, fs_pre_h2 = 0;
    if (!mw_stage_key((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1], p->const_bytes[1], STAGE_FRAGMENT, &fs_pre,
                      fs_tf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &fs_pre_h1, &fs_pre_h2))
        return false;
    return mw_vstrim_pair_key(vs_h1, vs_h2, fs_pre_h1, fs_pre_h2, out_h1, out_h2);
}

static bool prog_meta_exists(uint64_t h1, uint64_t h2) {
    ShaderPack *pk = vk_shader_pack_global();
    if (pk) {
        if (shader_pack_has(pk, SHADER_PACK_KIND_SMETA_V6, h1, h2)) return true;
        if (!vk_shader_pack_allow_loose_fallback()) return false;
    }
    return mw_meta_exists("cache/spirv", h1);
}

static bool prog_meta_peek_stage(uint64_t h1, uint64_t h2, int stage, uint32_t *out_mask, uint64_t *out_spv_hash) {
    ShaderPack *pk = vk_shader_pack_global();
    if (pk) {
        if (shader_pack_peek_smeta(pk, h1, h2, (uint8_t)stage, out_mask, out_spv_hash)) return true;
        if (!vk_shader_pack_allow_loose_fallback()) return false;
    }
    return mw_meta_peek_stage("cache/spirv", h1, h2, stage, out_mask, out_spv_hash);
}

static ShaderInfo *prog_meta_load(uint64_t h1, uint64_t h2, int stage, uint64_t *out_spv_hash,
                                  bool *out_vs_uses_vid, uint8_t *out_fs_gather) {
    ShaderPack *pk = vk_shader_pack_global();
    if (pk) {
        size_t sz = 0;
        uint8_t *raw = shader_pack_load(pk, SHADER_PACK_KIND_SMETA_V6, h1, h2, &sz, NULL, NULL);
        if (raw) {
            ShaderInfo *si = mw_meta_decode(raw, sz, h1, h2, stage, out_spv_hash, out_vs_uses_vid, out_fs_gather);
            free(raw);
            if (si) return si;
        }
        if (!vk_shader_pack_allow_loose_fallback()) return NULL;
        ShaderInfo *loose = mw_meta_load("cache/spirv", h1, h2, stage, out_spv_hash, out_vs_uses_vid, out_fs_gather);
        if (loose) {
            enum { MW_BUF_CAP = sizeof(MwMetaHdr) + 64 * sizeof(MwMetaTex) };
            uint8_t mbuf[MW_BUF_CAP];
            bool vid = out_vs_uses_vid ? *out_vs_uses_vid : false;
            uint8_t gat = out_fs_gather ? *out_fs_gather : 0;
            size_t msz = mw_meta_encode(h1, h2, stage, loose, *out_spv_hash, vid, gat, mbuf, sizeof mbuf);
            if (msz) shader_pack_store(pk, SHADER_PACK_KIND_SMETA_V6, (uint8_t)stage, h1, h2,
                                       loose->out_mask, *out_spv_hash, mbuf, msz, false);
        }
        return loose;
    }
    return mw_meta_load("cache/spirv", h1, h2, stage, out_spv_hash, out_vs_uses_vid, out_fs_gather);
}

static bool prog_meta_store(uint64_t h1, uint64_t h2, int stage, const ShaderInfo *si,
                            uint64_t spv_hash, bool vs_uses_vid, uint8_t fs_gather) {
    ShaderPack *pk = vk_shader_pack_global();
    if (pk) {
        enum { MW_BUF_CAP = sizeof(MwMetaHdr) + 64 * sizeof(MwMetaTex) };
        uint8_t mbuf[MW_BUF_CAP];
        size_t msz = mw_meta_encode(h1, h2, stage, si, spv_hash, vs_uses_vid, fs_gather, mbuf, sizeof mbuf);
        if (!msz) return false;
        return shader_pack_store(pk, SHADER_PACK_KIND_SMETA_V6, (uint8_t)stage, h1, h2,
                                 si->out_mask, spv_hash, mbuf, msz, false);
    }
    vk_shader_cache_ensure_dirs();
    return mw_meta_store("cache/spirv", h1, h2, stage, si, spv_hash, vs_uses_vid, fs_gather);
}

#ifdef __ANDROID__
// Verify both .smeta headers and both target .spv binaries exist before taking the synchronous inline path.
static bool prog_inline_warm_ready(const Prog *p, uint32_t fs_tf, uint32_t *out_vs_mask,
                                   uint64_t *out_fs_h1, uint64_t *out_fs_h2) {
    uint32_t vs_out_mask = 0;
    uint64_t vs_spv_h = 0, fs_spv_h = 0, fs_h1 = 0, fs_h2 = 0;
    if (!prog_meta_peek_stage(p->meta_h1[0], p->meta_h2[0], STAGE_VERTEX, &vs_out_mask, &vs_spv_h))
        return false;
    if (!vk_spirv_has_cached(vs_spv_h)) return false;
    ShaderKey fs_key = p->fkey;
    fs_key.vs_out_mask = vs_out_mask;
    if (!mw_stage_key((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1], p->const_bytes[1], STAGE_FRAGMENT, &fs_key,
                      fs_tf, HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &fs_h1, &fs_h2))
        return false;
    if (!prog_meta_peek_stage(fs_h1, fs_h2, STAGE_FRAGMENT, NULL, &fs_spv_h)) return false;
    if (!vk_spirv_has_cached(fs_spv_h)) return false;
    *out_vs_mask = vs_out_mask;
    *out_fs_h1 = fs_h1;
    *out_fs_h2 = fs_h2;
    return true;
}
#endif

static pthread_once_t trans_env_once = PTHREAD_ONCE_INIT;
static uint32_t trans_env_tf;
#ifdef __ANDROID__
static bool trans_qcom_local, trans_cb_reach;
static unsigned trans_gmiss_stages = ~0u;
#endif
static void init_trans_env(void) {
    uint32_t tf = 0;
    if (getenv("LARECOMP_NO_VS_SNAP") != NULL) tf |= MW_TF_NO_VS_SNAP;
    if (getenv("LARECOMP_FS_SNAP") != NULL) tf |= MW_TF_FS_SNAP;
    if (getenv("LARECOMP_NO_GATHER_SNAP") != NULL) tf |= MW_TF_NO_GATHER_SNAP;
    if (getenv("LARECOMP_NO_BANK2") != NULL) tf |= MW_TF_NO_BANK2;
    if (getenv("LARECOMP_NO_DISCARD") != NULL) tf |= MW_TF_NO_DISCARD;
    if (getenv("LARECOMP_NO_STEP_CLAMP") != NULL) tf |= MW_TF_NO_STEP_CLAMP;
    if (getenv("LARECOMP_NO_UNORM_ROUND") != NULL) tf |= MW_TF_NO_UNORM_ROUND;
#ifdef __ANDROID__
    if (getenv("LARECOMP_VK_INT32") != NULL) tf |= MW_TF_NO_INT64;
    if (!getenv("LARECOMP_BRX_ALL_LABELS")) tf |= MW_TF_BRX_WINDOW;
    if (!getenv("LARECOMP_DYN_STACKS")) tf |= MW_TF_STATIC_STACKS;
    if (!getenv("LARECOMP_NO_STRUCT_SKIPS")) tf |= MW_TF_STRUCT_SKIPS;
    trans_qcom_local = getenv("LARECOMP_QCOM_LOCAL") != NULL;
    const char *reach = getenv("LARECOMP_CB_REACH");
    trans_cb_reach = reach && !strcmp(reach, "1");
    if (!getenv("LARECOMP_BITWISE_HALF")) tf |= MW_TF_NATIVE_HALF;
    if (!getenv("LARECOMP_SAFE_MATH")) tf |= MW_TF_FAST_MINMAX;
    if (getenv("LARECOMP_VK_OPT") != NULL) tf |= MW_TF_VK_OPT;
    if (getenv("LARECOMP_GMISS_STAGES"))
        trans_gmiss_stages = (unsigned)strtoul(getenv("LARECOMP_GMISS_STAGES"), NULL, 0);
#else
    if (getenv("LARECOMP_VK_OPT") != NULL) tf |= MW_TF_VK_OPT;
#endif
    trans_env_tf = tf;
}

// (Arm erratum 3787671, Mali r42-r47: shader.h maxwell_cb1_opaque) hide `(x << c0) >> c1` in cbuf 1 jump-table reads.
// On by default on Arm proprietary r42-r47; LARECOMP_CB1_OPAQUE=0/1 overrides on any GPU.
static bool cb1_opaque_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_CB1_OPAQUE");
        if (e && *e) on = atoi(e) != 0;
        else {
#ifdef __ANDROID__
            extern int vk_driver_arm_major(void);
            int r = vk_driver_arm_major();
            on = r >= 42 && r <= 47;
#else
            on = 0;
#endif
        }
        if (on) LOG("[vk] Mali r42-r47 erratum 3787671 workaround: cbuf 1 offsets opaque (%s)\n", e && *e ? "LARECOMP_CB1_OPAQUE" : "driver default");
    }
    return on != 0;
}

// (maxwell_finite_position, shader.h) LARECOMP_FINITE_POSITION=1: on (any GPU). Off by default.
static bool finite_position_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_FINITE_POSITION");
        on = e ? atoi(e) != 0 : 0;
        if (on) LOG("[vk] shaders: vertex positions with a NaN moved out of the view (LARECOMP_FINITE_POSITION)\n");
    }
    return on != 0;
}

static uint32_t current_trans_flags(int stage) {
    pthread_once(&trans_env_once, init_trans_env);
    uint32_t tf = trans_env_tf;
#ifdef __ANDROID__
    if (!g_vk.shader_int64 || __atomic_load_n(&g_settings.shader_int32, __ATOMIC_RELAXED)) tf |= MW_TF_NO_INT64;
    if (gcopy_mode || gwin_mode) tf |= MW_TF_GMEM_MAP_ALL;
    if (gmem_miss_log_on()) tf |= MW_TF_GMEM_MISS_LOG;
    if (stage == STAGE_VERTEX && trans_cb_reach) tf |= MW_TF_CB_REACH;
    if (structure_on()) tf |= MW_TF_STRUCTURED;
    if (qcom_no_switch()) {
        tf |= MW_TF_NO_SWITCH;
        if (!trans_qcom_local) tf |= MW_TF_NO_LOCAL_STRUCT;
    }
    if (cbwin_wanted()) tf |= MW_TF_CB_WINDOW;
    if (cb1_opaque_on()) tf |= MW_TF_CB1_OPAQUE;
    if (finite_position_on()) tf |= MW_TF_FINITE_POS;
    uint32_t api = g_vk.api ? g_vk.api : VK_API_VERSION_1_3;
    if (api < VK_API_VERSION_1_2) tf |= MW_TF_API_11;
    else if (api < VK_API_VERSION_1_3) tf |= MW_TF_API_12;
    if ((unsigned)stage < 32u && ((trans_gmiss_stages >> stage) & 1u)) tf |= MW_TF_GMISS_STAGE;
#else
    if (cb1_opaque_on()) tf |= MW_TF_CB1_OPAQUE;
    if (finite_position_on()) tf |= MW_TF_FINITE_POS;
    (void)stage;
#endif
    return tf;
}

static void compile_program_from_spirv(Prog *p, uint32_t *sv, size_t nv, uint32_t *sf, size_t nf, bool from_meta) {
    if (!sv || !sf || atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        free(sv);
        free(sf);
        signal_build_done(&p->state, 2);
        return;
    }
#ifdef __ANDROID__
    if (prewarm_enabled()) {
        p->pw_id.nv = (uint32_t)nv;
        p->pw_id.nf = (uint32_t)nf;
        uint64_t vh = pw_hash_words(0xcbf29ce484222325ull, sv, nv * sizeof *sv);
        p->pw_id.vs_h = vh ? vh : 1;
        p->pw_id.fs_h = pw_hash_words(0xcbf29ce484222325ull, sf, nf * sizeof *sf);
        _Static_assert(offsetof(ShaderKey, local_read_slot) == 88, "ShaderKey prefix before local_read_slot must stay 88 bytes");
        _Static_assert(sizeof(ShaderKey) == 112, "ShaderKey size unexpected");
        size_t vk_len = (p->vkey.local_read_slot[0] || p->vkey.tex_uint || p->vkey.tex_sint) ? sizeof p->vkey : offsetof(ShaderKey, local_read_slot);
        size_t fk_len = (p->fkey.local_read_slot[0] || p->fkey.tex_uint || p->fkey.tex_sint) ? sizeof p->fkey : offsetof(ShaderKey, local_read_slot);
        uint64_t kh = pw_hash_words(0xcbf29ce484222325ull, &p->vkey, vk_len);
        p->pw_id.key_h = pw_hash_words(kh, &p->fkey, fk_len);
    }
#endif
    p->nbinds = vk_reflect(sv, nv, p->binds, MAX_BIND);
    p->nbinds += vk_reflect(sf, nf, p->binds + p->nbinds, MAX_BIND - p->nbinds);
    p->vs = vk_module(sv, nv);
    p->fs = vk_module(sf, nf);
    free(sv);
    free(sf);
    if (!p->vs || !p->fs) {
        if (p->vs) vkDestroyShaderModule(g_vk.dev, p->vs, NULL);
        if (p->fs) vkDestroyShaderModule(g_vk.dev, p->fs, NULL);
        p->vs = p->fs = VK_NULL_HANDLE;
        signal_build_done(&p->state, 2);
        return;
    }
#ifdef __ANDROID__
    {   // Dynamic uniform buffers: every draw copies its constant buffers to a new place in transient memory, and with
        // the offsets inside the sets hardly any set matched the previous draw's - one allocated and written per stage
        // per draw (Qualcomm's driver: ~18% of the render thread). With the offsets given at bind time (stage_set),
        // draws of the same buffers and textures share their sets. The game's constant buffers first, then the
        // runtime's tables, up to the device's limit. LARECOMP_NO_DYN_UBO=1: off.
        static _Atomic int off = -1;
        int is_off = atomic_load_explicit(&off, memory_order_relaxed);
        if (is_off < 0) {
            is_off = getenv("LARECOMP_NO_DYN_UBO") != NULL;
            atomic_store_explicit(&off, is_off, memory_order_relaxed);
        }
        uint32_t lim = is_off ? 0 : g_vk.props.limits.maxDescriptorSetUniformBuffersDynamic, used = 0;
        if (lim > 64) lim = 64;  // (draw_'s offset arrays)
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < p->nbinds && used < lim; i++) {
                VkBindingInfo *b = &p->binds[i];
                bool game = b->binding >= 1 && b->binding < 17;
                if (b->type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || game != (pass == 0)) continue;
                b->type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                used++;
            }
    }
#endif
    p->layout = make_layout(p, 2, VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT);
    atomic_fetch_add(&stat_compiles, 1);
    atomic_fetch_add(&live_programs, 1);
    bool ok = p->vs && p->fs;
    if (from_meta && ok) atomic_fetch_add_explicit(&stat_meta_hits, 1, memory_order_relaxed);
    signal_build_done(&p->state, ok ? 1 : 2);
}

static void compile_program(void *arg) {
    Prog *p = arg;
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        if (p->vi) { free(p->vi->msl); p->vi->msl = NULL; }
        if (p->fi) { free(p->fi->msl); p->fi->msl = NULL; }
        signal_build_done(&p->state, 2);
        return;
    }
    BENCH_BUILD();
    size_t nv = 0, nf = 0;
    uint64_t vs_spv_h = 0, fs_spv_h = 0;
    uint32_t *sv = vk_glsl_to_spirv_ex(p->vi->msl, STAGE_VERTEX, "vs", &nv, &vs_spv_h);
    uint32_t *sf = sv ? vk_glsl_to_spirv_ex(p->fi->msl, STAGE_FRAGMENT, "fs", &nf, &fs_spv_h) : NULL;
    // Translation metadata and Vulkan modules remain cached, but their source is no longer needed.
    free(p->vi->msl); p->vi->msl = NULL;
    free(p->fi->msl); p->fi->msl = NULL;
    if (sv && sf && !atomic_load_explicit(&jobs_abort, memory_order_acquire) && meta_cache_on() && vs_spv_h && fs_spv_h) {
        if (p->meta_key_ok[0])
            prog_meta_store(p->meta_h1[0], p->meta_h2[0], STAGE_VERTEX, p->vi, vs_spv_h, p->vs_uses_vid, 0);
        if (p->meta_key_ok[1])
            prog_meta_store(p->meta_h1[1], p->meta_h2[1], STAGE_FRAGMENT, p->fi, fs_spv_h, false, p->fs_gather);
    }
#ifdef __ANDROID__
    p->vs_spv_hash = vs_spv_h;
    p->fs_spv_hash = fs_spv_h;
    p->vs_nwords = (uint32_t)nv;
    p->fs_nwords = (uint32_t)nf;
#endif
    compile_program_from_spirv(p, sv, nv, sf, nf, false);
}

static uint64_t hmix(uint64_t h, const void *p, size_t n);  // (below; fragment shader hash + LARECOMP_DUMP_FS)

#ifdef __ANDROID__
// The structured control flow (maxwell_structured) unless LARECOMP_NO_STRUCTURE - and not on Qualcomm's own driver,
// whose shader compiler crashed on it inside vkCreateGraphicsPipelines (libllvm-qgl, 2026-10-16: the overworld) -
// LARECOMP_STRUCTURE=1 there anyway
static pthread_once_t structure_once = PTHREAD_ONCE_INIT;
static bool structure_cached;
static void init_structure_on(void) {
    extern bool vk_driver_is_qualcomm(void);
    structure_cached = !getenv("LARECOMP_NO_STRUCTURE") && (!vk_driver_is_qualcomm() || getenv("LARECOMP_STRUCTURE"));
    if (!structure_cached && vk_driver_is_qualcomm())
        LOG("[vk] Qualcomm's driver: shaders keep their branch state machine (its compiler)\n");
}
static bool structure_on(void) {
    pthread_once(&structure_once, init_structure_on);
    return structure_cached;
}
#endif

// Qualcomm's driver with the structured control flow (LARECOMP_STRUCTURE=1): its compiler crashed on a shader whose
// structured form has a GLSL switch (a jump table) - those keep their state machine there. LARECOMP_QCOM_SWITCH=1: not.
static pthread_once_t qcom_switch_once = PTHREAD_ONCE_INIT;
static bool qcom_switch_cached;
static void init_qcom_no_switch(void) {
    extern bool vk_driver_is_qualcomm(void);
    qcom_switch_cached = vk_driver_is_qualcomm() && !getenv("LARECOMP_QCOM_SWITCH");
}
static bool qcom_no_switch(void) {
    pthread_once(&qcom_switch_once, init_qcom_no_switch);
    return qcom_switch_cached;
}

#ifdef __ANDROID__
static bool cbwin_wanted(void);  // (below gmem_placed)
#endif

// [translator-id begin] What decides a translation's result besides the translator itself (benchmark_commit.cmake hashes
// it): a change up to the end mark makes every player's shaders be translated again. Set a new maxwell_* switch here too,
// not only in vk_exec_prepare_maxwell_globals.
static void translate_program(void *arg) {
    Prog *p = arg;
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        signal_build_done(&p->state, 2);
        return;
    }
    pthread_mutex_lock(&translate_lock);
    uint32_t vs_tf = current_trans_flags(STAGE_VERTEX), fs_tf = current_trans_flags(STAGE_FRAGMENT);
    maxwell_gmem_base = HEAP_BASE;
    maxwell_gmem_size = HEAP_MAX;
#ifdef __ANDROID__
    maxwell_no_int64 = (vs_tf & MW_TF_NO_INT64) != 0;
    maxwell_gmem_map_all = gcopy_mode || gwin_mode;
    maxwell_gmem_miss_log = gmem_miss_log_on();
    if (getenv("LARECOMP_GMISS_STAGES"))  // (a test: which stages log misses - 1 vertex, 2 fragment, 32 compute)
        maxwell_gmem_miss_stages = (unsigned)strtoul(getenv("LARECOMP_GMISS_STAGES"), NULL, 0);
    maxwell_brx_window = !getenv("LARECOMP_BRX_ALL_LABELS");
    maxwell_static_stacks = !getenv("LARECOMP_DYN_STACKS");
    maxwell_structured = structure_on();
    maxwell_struct_skips = !getenv("LARECOMP_NO_STRUCT_SKIPS");
    maxwell_no_switch = qcom_no_switch();
    maxwell_no_local_struct = qcom_no_switch() && !getenv("LARECOMP_QCOM_LOCAL");
    maxwell_native_half = !getenv("LARECOMP_BITWISE_HALF");
    maxwell_fast_minmax = !getenv("LARECOMP_SAFE_MATH");
    maxwell_cb_window = cbwin_wanted();
    maxwell_cb_reach = (vs_tf & MW_TF_CB_REACH) != 0;
#endif
    maxwell_cb1_opaque = cb1_opaque_on();
    maxwell_finite_position = finite_position_on();
    p->vi = maxwell_translate_bounded((const uint8_t *)(uintptr_t)p->code[0], p->cmax[0], p->const_bytes[0], STAGE_VERTEX, &p->vkey);
    if (p->vi->msl) {
        p->fkey.vs_out_mask = p->vi->out_mask;
        p->fi = maxwell_translate_bounded((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1], p->const_bytes[1], STAGE_FRAGMENT, &p->fkey);
        p->fs_out_mask = p->fi ? p->fi->out_mask : 0;
        if (p->fi && p->fi->msl && p->fi->linear_input_mask) {
            p->vkey.linear_output_mask = p->fi->linear_input_mask;
            maxwell_free(p->vi);
            p->vi = maxwell_translate_bounded((const uint8_t *)(uintptr_t)p->code[0], p->cmax[0],
                                              p->const_bytes[0], STAGE_VERTEX, &p->vkey);
        }
    }
    pthread_mutex_unlock(&translate_lock);
    if (!p->vi->msl) {
        LOG("[shader] VS translate failed: %s (code %llx)\n", p->vi->error, (unsigned long long)p->code[0]);
        signal_build_done(&p->state, 2);
        return;
    }
    if (!p->fi->msl) {
        LOG("[shader] FS translate failed: %s\n", p->fi->error);
        signal_build_done(&p->state, 2);
        return;
    }
    if (p->vkey.perf & MW_PERF_VSTRIM) maxwell_trim_outputs(p->vi, p->fi->attr_mask);  // (what the fragment shader reads)
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        free(p->vi->msl); p->vi->msl = NULL;
        free(p->fi->msl); p->fi->msl = NULL;
        signal_build_done(&p->state, 2);
        return;
    }
#ifdef __ANDROID__
    {   // LARECOMP_DUMP_FS=<fs hash, as [gpuprof] / [fshash] print it>: that fragment shader's GLSL (and its vertex
        // shader's) to build/fs_<hash>.glsl, for looking at a slow one
        const char *want = getenv("LARECOMP_DUMP_FS");
        uint64_t h = hmix(1469598103934665603ull, (const void *)(uintptr_t)(p->code[1] + 0x30), 0x200);
        bool hit = false;  // (several: "+"-separated)
        for (const char *e = want; e && *e && !hit;) {
            hit = strtoull(e, (char **)&e, 16) == h;
            while (*e == '+' || *e == ',') e++;
        }
        if (hit) {
            char path[96];  // (one file per vertex shader: an effect's fragment shader is shared by many)
            snprintf(path, sizeof path, "build/fs_%016llx_vs%llx.glsl", (unsigned long long)h, (unsigned long long)p->code[0]);
            FILE *f = fopen(path, "wb");
            if (f) {
                fprintf(f, "// fragment shader %016llx (code %llx)\n%s\n// ---- vertex shader (code %llx)\n%s\n",
                        (unsigned long long)h, (unsigned long long)p->code[1], p->fi->msl, (unsigned long long)p->code[0], p->vi->msl);
                fclose(f);
                LOG("[shader] dumped %s\n", path);
            }
        }
    }
    subst_glsl(p->vi, p->code[0], "vs");
    subst_glsl(p->fi, p->code[1], "fs");
    {   // LARECOMP_SHADER_PATCH=<file> (diagnosis): lines "<fs hash> <vs|fs> <old text>\t<new text>" - every first
        // occurrence of the old text replaced in that stage of the programs with that fragment shader. The effects
        // that share one (BOTW's particles) each have their own vertex shader, at addresses that change from frame to
        // frame: LARECOMP_SHADER_SUBST's files can't name them.
        const char *pf = getenv("LARECOMP_SHADER_PATCH");
        FILE *f = pf ? fopen(pf, "rb") : NULL;
        uint64_t h = f ? hmix(1469598103934665603ull, (const void *)(uintptr_t)(p->code[1] + 0x30), 0x200) : 0;
        char line[1024];
        while (f && fgets(line, sizeof line, f)) {
            unsigned long long lh;
            char st[4];
            int at = 0;
            if (sscanf(line, "%llx %3s %n", &lh, st, &at) != 2 || lh != h || !at) continue;
            char *from = line + at, *tab = strchr(from, '\t'), *to;
            if (!tab) continue;
            *tab = 0, to = tab + 1;
            to[strcspn(to, "\r\n")] = 0;
            ShaderInfo *si = !strcmp(st, "vs") ? p->vi : p->fi;
            char *hit = strstr(si->msl, from);
            if (!hit) { LOG("[shader] patch %llx %s: \"%s\" not found\n", lh, st, from); continue; }
            size_t nf = strlen(from), nt = strlen(to), n = strlen(si->msl);
            char *s = malloc(n - nf + nt + 1);
            memcpy(s, si->msl, (size_t)(hit - si->msl));
            memcpy(s + (hit - si->msl), to, nt);
            strcpy(s + (hit - si->msl) + nt, hit + nf);
            free(si->msl);
            si->msl = s;
            LOG("[shader] patch %llx %s (code %llx): \"%s\" -> \"%s\"\n", lh, st, (unsigned long long)p->code[0], from, to);
        }
        if (f) fclose(f);
    }
#endif
    p->vs_uses_vid = strstr(p->vi->msl, "gl_VertexIndex") != NULL;
    const char *gather = strstr(p->fi->msl, "textureGather(t");
    int gather_slot = gather ? atoi(gather + 15) : -1;
    p->fs_gather = gather_slot >= 0 && gather_slot < p->fi->ntex && gather_slot < 64 ? (uint8_t)(2 + gather_slot) : 1;
    if (p->fetch_n) {  // (LARECOMP_FEEDBACK_INPUT_ATT: the variant - those textures read as input attachments)
        char why[200];
        char *g = glsl_input_att(p->fi->msl, p->fetch_slot, p->fetch_att, p->fetch_n, why, sizeof why);
        if (!g) {
            LOG("[shader] fs %llx: not readable as input attachments: %s\n", (unsigned long long)p->code[1], why);
            signal_build_done(&p->state, 2);
            return;
        }
        free(p->fi->msl);
        p->fi->msl = g;
    }
    save_glsl(p->vi->msl, p->code[0], "vs");
    save_glsl(p->fi->msl, p->code[1], "fs");
    // (input-attachment variants: never stored under stage/pair keys; MW_PERF_VSTRIM uses pair-keyed VS .smeta)
    if (prog_meta_allowed(p)) {
        p->meta_key_ok[0] = prog_compute_vs_meta_key(p, vs_tf, fs_tf, &p->meta_h1[0], &p->meta_h2[0]);
        p->meta_key_ok[1] = mw_stage_key((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1], p->const_bytes[1],
                                          STAGE_FRAGMENT, &p->fkey, fs_tf,
                                          HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID, &p->meta_h1[1], &p->meta_h2[1]);
    }
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        free(p->vi->msl); p->vi->msl = NULL;
        free(p->fi->msl); p->fi->msl = NULL;
        signal_build_done(&p->state, 2);
        return;
    }
    run_job_ex(compile_program, p, atomic_load_explicit(&p->urgent, memory_order_relaxed) != 0);
}
// [translator-id end]

static bool prog_load_from_meta_cache(Prog *p, bool have_fs_key, uint32_t expected_vs_out_mask, uint64_t opt_fs_h1,
                                      uint64_t opt_fs_h2) {
    ShaderInfo *vi = NULL, *fi = NULL;
    uint32_t *sv = NULL, *sf = NULL;
    size_t nv = 0, nf = 0;
    uint64_t vs_spv_h = 0, fs_spv_h = 0;
    bool vs_uses_vid = false;
    uint8_t fs_gather = 1;

    if (!p->meta_key_ok[0]) {
        p->meta_key_ok[0] = prog_compute_vs_meta_key(p, current_trans_flags(STAGE_VERTEX),
                                                     current_trans_flags(STAGE_FRAGMENT),
                                                     &p->meta_h1[0], &p->meta_h2[0]);
    }
    if (p->meta_key_ok[0])
        vi = prog_meta_load(p->meta_h1[0], p->meta_h2[0], STAGE_VERTEX, &vs_spv_h, &vs_uses_vid, NULL);
    if (vi) {
        uint64_t fs_h1 = 0, fs_h2 = 0;
        bool fs_key_ok = false;
        if (have_fs_key && vi->out_mask == expected_vs_out_mask) {
            fs_h1 = opt_fs_h1;
            fs_h2 = opt_fs_h2;
            fs_key_ok = true;
        } else {
            ShaderKey fkey = p->fkey;
            fkey.vs_out_mask = vi->out_mask;
            fs_key_ok = mw_stage_key((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1], p->const_bytes[1], STAGE_FRAGMENT,
                                     &fkey, current_trans_flags(STAGE_FRAGMENT), HEAP_BASE, HEAP_MAX, MW_META_BUILD_ID,
                                     &fs_h1, &fs_h2);
        }
        if (fs_key_ok) {
            fi = prog_meta_load(fs_h1, fs_h2, STAGE_FRAGMENT, &fs_spv_h, NULL, &fs_gather);
            if (fi) {
                sv = vk_spirv_load_cached(vs_spv_h, &nv);
                sf = sv ? vk_spirv_load_cached(fs_spv_h, &nf) : NULL;
                            if (sv && sf) {
                    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
                        free(sv);
                        free(sf);
                        maxwell_free(vi);
                        maxwell_free(fi);
                        return false;
                    }
                    p->meta_key_ok[1] = true;
                    p->meta_h1[1] = fs_h1;
                    p->meta_h2[1] = fs_h2;
                    p->vi = vi;
                    p->fi = fi;
                    p->fkey.vs_out_mask = vi->out_mask;
                    p->fs_out_mask = fi->out_mask;
                    p->vs_uses_vid = vs_uses_vid;
                    p->fs_gather = fs_gather;
#ifdef __ANDROID__
                    p->vs_spv_hash = vs_spv_h;
                    p->fs_spv_hash = fs_spv_h;
                    p->vs_nwords = (uint32_t)nv;
                    p->fs_nwords = (uint32_t)nf;
#endif
                    compile_program_from_spirv(p, sv, nv, sf, nf, true);
                    return true;
                }
            }
        }
    }
    free(sv);
    free(sf);
    maxwell_free(vi);
    maxwell_free(fi);
    return false;
}

static void prog_fast_or_translate(void *arg) {
    Prog *p = arg;
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        signal_build_done(&p->state, 2);
        return;
    }
    BENCH_BUILD();
    if (prog_load_from_meta_cache(p, false, 0, 0, 0)) return;
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        signal_build_done(&p->state, 2);
        return;
    }
    atomic_fetch_add_explicit(&stat_meta_misses, 1, memory_order_relaxed);
    run_translate_ex(translate_program, p, atomic_load_explicit(&p->urgent, memory_order_relaxed) != 0);
}

static VkObjectCache prog_cache;
static _Atomic size_t program_keys;
static Prog *last_prog;  // (get_program's: the previous draw's - file scope, cleared when programs are freed)

static Prog *prog_used(Prog *p) {
    p->used_s = g_exec_s, p->used_seq = vk_pending_seq();
    return p;
}

static Prog *get_program(NvnProgram *np, ShaderKey *vkey, ShaderKey *fkey, bool urgent) {
    if (!(np->stage_mask & 1) || !(np->stage_mask & 2)) return NULL;
    // (the previous draw's program and keys again - most draws: no hashing; the code addresses are part of it, as
    // the program object can be reused for other code)
    static NvnProgram *last_np;
    static uint64_t last_code[2];
    static ShaderKey last_vkey, last_fkey;
    if (last_prog && np == last_np && last_code[0] == np->stages[0].code_addr && last_code[1] == np->stages[1].code_addr &&
        !memcmp(vkey, &last_vkey, sizeof *vkey) && !memcmp(fkey, &last_fkey, sizeof *fkey)) {
        if (urgent && !atomic_load_explicit(&last_prog->state, memory_order_acquire))
            atomic_store_explicit(&last_prog->urgent, 1, memory_order_relaxed);
        return prog_used(last_prog);
    }
    last_np = np, last_code[0] = np->stages[0].code_addr, last_code[1] = np->stages[1].code_addr;
    last_vkey = *vkey, last_fkey = *fkey;
    uint64_t h = prog_cache_key_hash(np->stages[0].code_addr, np->stages[1].code_addr, vkey, fkey);
    VkObjectEntry *entry = vk_object_slot(&prog_cache, h);
    if (entry->object) {
        Prog *hit_p = entry->object;
        if (urgent && !atomic_load_explicit(&hit_p->state, memory_order_acquire))
            atomic_store_explicit(&hit_p->urgent, 1, memory_order_relaxed);
        return prog_used(last_prog = hit_p);
    }
    atomic_store(&program_keys, prog_cache.count);
    Prog *p = calloc(1, sizeof *p);
    if (urgent) atomic_store_explicit(&p->urgent, 1, memory_order_relaxed);
    last_prog = prog_used(p);
    entry->object = p;
    for (int i = 0; i < 2; i++) {
        p->code[i] = np->stages[i].code_addr;
        p->cmax[i] = np->stages[i].const_offset ? np->stages[i].const_offset : 0x10000;
        p->const_bytes[i] = np->stages[i].const_offset ? np->stages[i].const_size : 0;
    }
    p->fs_hash = p->code[1] ? hmix(1469598103934665603ull, (const void *)(uintptr_t)(p->code[1] + 0x30), 0x200) : 0;
    p->vkey = *vkey;
    p->fkey = *fkey;
#ifdef __ANDROID__
    // Proprietary Mali G1-Ultra r54p1: native noperspective corrupted the UI color
    // interpolation in 64-pixel regions. Use the equivalent weighted varying for every
    // affected graphics program, comparing exact translated GLSL in the SPIR-V cache.
    p->fkey.emulate_linear_inputs = vk_driver_is_mali() && strstr(g_vk.props.deviceName, "Mali-G1-Ultra") &&
            maxwell_screen_linear_mask((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1]);
#endif
    // For emulate_linear_inputs pairs the emitted vertex code depends on translated fragment inputs,
    // so standalone/pair metadata cache is skipped; MW_PERF_VSTRIM uses deterministic (VS, FS) pair keys.
    if (prog_meta_allowed(p)) {
        uint32_t vs_tf = current_trans_flags(STAGE_VERTEX), fs_tf = current_trans_flags(STAGE_FRAGMENT);
        p->meta_key_ok[0] = prog_compute_vs_meta_key(p, vs_tf, fs_tf, &p->meta_h1[0], &p->meta_h2[0]);
        if (p->meta_key_ok[0] && prog_meta_exists(p->meta_h1[0], p->meta_h2[0])) {
#ifdef __ANDROID__
            // Try inline SPIR-V meta load only when both .smeta headers and both .spv binaries exist on disk
            // (bounded for regular draws, direct on urgent keep draws); cold .spv misses dispatch async.
            if (g_vk.pipe_cache_ctrl && g_vk.pcache && !sync_shaders() && !g_inline_steal) {
                uint64_t frame = renderer_present_count();
                if (!urgent) warm_inline_budget_refresh(frame);
                if (urgent || vk_warm_budget_allow(&warm_budget, frame)) {
                    WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, p->code[1]);
                    uint64_t bench_t0 = bench_clock();
                    uint64_t t0 = plat_now_ns();
                    uint32_t vs_out_mask = 0;
                    uint64_t fs_h1 = 0, fs_h2 = 0;
                    bool hit = prog_inline_warm_ready(p, fs_tf, &vs_out_mask, &fs_h1, &fs_h2) &&
                               prog_load_from_meta_cache(p, true, vs_out_mask, fs_h1, fs_h2);
                    uint64_t dt = plat_now_ns() - t0;
                    if (!urgent) vk_warm_budget_account(&warm_budget, frame, dt);
                    account_build_wait(dt);
                    if (hit && bench_t0) {
                        bench_elapsed(BP_BUILD_NS, bench_t0);
                        bench_record(BP_BUILDS, 1);
                    }
                    vk_wd_leave(wm);
                    if (hit) {
                        if (atomic_load_explicit(&p->state, memory_order_acquire) == 1)
                            atomic_fetch_add_explicit(&stat_warm_prog_hits, 1, memory_order_relaxed);
                        return p;
                    }
                    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
                        signal_build_done(&p->state, 2);
                        return p;
                    }
                    atomic_fetch_add_explicit(&stat_meta_misses, 1, memory_order_relaxed);
                    render_dispatch_program(translate_program, p, urgent, true, p->code[1]);
                    return p;
                }
            }
            urgent |= vk_compile_lock_on();  // (before the pipelines: run_job_ex)
#endif
            render_dispatch_program(prog_fast_or_translate, p, urgent, false, p->code[1]);
            return p;
        }
        atomic_fetch_add_explicit(&stat_meta_misses, 1, memory_order_relaxed);
    }
    render_dispatch_program(translate_program, p, urgent, true, p->code[1]);
    return p;
}

static uint64_t g_cur_fs_hash;

// (LARECOMP_FEEDBACK_INPUT_ATT) base's variant that reads its fragment textures slot[0..n) as input attachments of the
// colour targets att[0..n): in prog_cache under a hash of its own, always translated (no .smeta), never urgent.
static Prog *get_program_fetch(Prog *base, const uint8_t slot[4], const uint8_t att[4], int n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 2; i++) { uint64_t a = base->code[i]; for (int k = 0; k < 8; k++) { h ^= (a >> (k * 8)) & 0xFF; h *= 0x100000001B3ull; } }
    h = hash_words(h, &base->vkey, sizeof base->vkey);
    for (int i = 0; i < 8; i++) { h ^= base->fkey.rt_kind[i]; h *= 0x100000001B3ull; }
#ifdef __ANDROID__
    if (base->fkey.no_ds_write) { h ^= 0xE1; h *= 0x100000001B3ull; }
#endif
    h = (h ^ 0x1F3D5B79A4C6E8F1ull) * 0x100000001B3ull;  // (a variant's)
    for (int i = 0; i < n; i++) h = (h ^ ((uint64_t)slot[i] | (uint64_t)att[i] << 8 | (uint64_t)(i + 1) << 16)) * 0x100000001B3ull;
    if (!h) h = 1;
    VkObjectEntry *entry = vk_object_slot(&prog_cache, h);
    if (entry->object) {
        Prog *hit = entry->object;
        if (hit->fetch_n != n || memcmp(hit->fetch_slot, slot, (size_t)n) || memcmp(hit->fetch_att, att, (size_t)n) ||
            hit->code[0] != base->code[0] || hit->code[1] != base->code[1])
            return NULL;
        return prog_used(hit);
    }
    Prog *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    entry->object = p;
    prog_used(p);
    for (int i = 0; i < 2; i++) p->code[i] = base->code[i], p->cmax[i] = base->cmax[i], p->const_bytes[i] = base->const_bytes[i];
    p->vkey = base->vkey;
    p->fkey = base->fkey;
    p->fetch_n = (uint8_t)n;
    memcpy(p->fetch_slot, slot, (size_t)n);
    memcpy(p->fetch_att, att, (size_t)n);
    char pairs[64] = "";
    for (int i = 0, l = 0; i < n && l < (int)sizeof pairs; i++)
        l += snprintf(pairs + l, sizeof pairs - (size_t)l, "%s%u->%u", i ? ", " : "", slot[i], att[i]);
    LOG("[vk] fs %016llx (code %llx): a variant reading %d texture%s as input attachment%s (slot->colour: %s)\n",
        (unsigned long long)g_cur_fs_hash, (unsigned long long)p->code[1], n, n > 1 ? "s" : "", n > 1 ? "s" : "", pairs);
    render_dispatch_program(translate_program, p, false, true, p->code[1]);
    return p;
}

// ================================================================== vertex formats / fixed function tables
static int attr_kind(uint32_t fmt) {
    switch (fmt) {
    case 0x03: case 0x08: case 0x0B: case 0x0F: case 0x14: case 0x17: case 0x1B: case 0x20: case 0x23:
    case 0x27: case 0x2C: case 0x2F: case 0x3E:
        return 2;
    case 0x04: case 0x09: case 0x0C: case 0x10: case 0x15: case 0x18: case 0x1C: case 0x21: case 0x24:
    case 0x28: case 0x2D: case 0x30:
        return 1;
    default: return 0;
    }
}

static VkFormat vertex_format(uint32_t f) {
    switch (f) {
    case 0x01: return VK_FORMAT_R8_UNORM;
    case 0x02: return VK_FORMAT_R8_SNORM;
    case 0x03: return VK_FORMAT_R8_UINT;
    case 0x04: return VK_FORMAT_R8_SINT;
    case 0x05: return VK_FORMAT_R16_SFLOAT;
    case 0x06: return VK_FORMAT_R16_UNORM;
    case 0x07: return VK_FORMAT_R16_SNORM;
    case 0x08: return VK_FORMAT_R16_UINT;
    case 0x09: return VK_FORMAT_R16_SINT;
    case 0x0A: return VK_FORMAT_R32_SFLOAT;
    case 0x0B: return VK_FORMAT_R32_UINT;
    case 0x0C: return VK_FORMAT_R32_SINT;
    case 0x0D: return VK_FORMAT_R8G8_UNORM;
    case 0x0E: return VK_FORMAT_R8G8_SNORM;
    case 0x0F: return VK_FORMAT_R8G8_UINT;
    case 0x10: return VK_FORMAT_R8G8_SINT;
    case 0x11: return VK_FORMAT_R16G16_SFLOAT;
    case 0x12: return VK_FORMAT_R16G16_UNORM;
    case 0x13: return VK_FORMAT_R16G16_SNORM;
    case 0x14: return VK_FORMAT_R16G16_UINT;
    case 0x15: return VK_FORMAT_R16G16_SINT;
    case 0x16: return VK_FORMAT_R32G32_SFLOAT;
    case 0x17: return VK_FORMAT_R32G32_UINT;
    case 0x18: return VK_FORMAT_R32G32_SINT;
    case 0x19: return VK_FORMAT_R8G8B8_UNORM;
    case 0x1A: return VK_FORMAT_R8G8B8_SNORM;
    case 0x1B: return VK_FORMAT_R8G8B8_UINT;
    case 0x1C: return VK_FORMAT_R8G8B8_SINT;
    case 0x1D: return VK_FORMAT_R16G16B16_SFLOAT;
    case 0x1E: return VK_FORMAT_R16G16B16_UNORM;
    case 0x1F: return VK_FORMAT_R16G16B16_SNORM;
    case 0x20: return VK_FORMAT_R16G16B16_UINT;
    case 0x21: return VK_FORMAT_R16G16B16_SINT;
    case 0x22: return VK_FORMAT_R32G32B32_SFLOAT;
    case 0x23: return VK_FORMAT_R32G32B32_UINT;
    case 0x24: return VK_FORMAT_R32G32B32_SINT;
    case 0x25: return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x26: return VK_FORMAT_R8G8B8A8_SNORM;
    case 0x27: return VK_FORMAT_R8G8B8A8_UINT;
    case 0x28: return VK_FORMAT_R8G8B8A8_SINT;
    case 0x29: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x2A: return VK_FORMAT_R16G16B16A16_UNORM;
    case 0x2B: return VK_FORMAT_R16G16B16A16_SNORM;
    case 0x2C: return VK_FORMAT_R16G16B16A16_UINT;
    case 0x2D: return VK_FORMAT_R16G16B16A16_SINT;
    case 0x2E: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 0x2F: return VK_FORMAT_R32G32B32A32_UINT;
    case 0x30: return VK_FORMAT_R32G32B32A32_SINT;
    case 0x3D: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 0x69: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case 0x3F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 0x40: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    // integer-to-float (NVN *_UI2F / *_I2F: the integer's value as a float, the shader reads floats) - Vulkan's
    // USCALED / SSCALED; none at 32 bits there: those are read as the integer's bits (none seen in BOTW)
    case 0x51: return VK_FORMAT_R8_USCALED;
    case 0x52: return VK_FORMAT_R8_SSCALED;
    case 0x53: return VK_FORMAT_R16_USCALED;
    case 0x54: return VK_FORMAT_R16_SSCALED;
    case 0x55: return VK_FORMAT_R32_UINT;
    case 0x56: return VK_FORMAT_R32_SINT;
    case 0x57: return VK_FORMAT_R8G8_USCALED;
    case 0x58: return VK_FORMAT_R8G8_SSCALED;
    case 0x59: return VK_FORMAT_R16G16_USCALED;
    case 0x5A: return VK_FORMAT_R16G16_SSCALED;
    case 0x5B: return VK_FORMAT_R32G32_UINT;
    case 0x5C: return VK_FORMAT_R32G32_SINT;
    case 0x5D: return VK_FORMAT_R8G8B8_USCALED;
    case 0x5E: return VK_FORMAT_R8G8B8_SSCALED;
    case 0x5F: return VK_FORMAT_R16G16B16_USCALED;
    case 0x60: return VK_FORMAT_R16G16B16_SSCALED;
    case 0x61: return VK_FORMAT_R32G32B32_UINT;
    case 0x62: return VK_FORMAT_R32G32B32_SINT;
    case 0x63: return VK_FORMAT_R8G8B8A8_USCALED;
    case 0x64: return VK_FORMAT_R8G8B8A8_SSCALED;
    case 0x65: return VK_FORMAT_R16G16B16A16_USCALED;
    case 0x66: return VK_FORMAT_R16G16B16A16_SSCALED;
    case 0x67: return VK_FORMAT_R32G32B32A32_UINT;
    case 0x68: return VK_FORMAT_R32G32B32A32_SINT;
    default: {
        static uint8_t told[256];
        if (!told[f & 255]++) LOG("[vk] vertex format nvn %#x not mapped: read as RGBA32F\n", f);
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
    }
}

// 3-component 8/16-bit vertex formats aren't universally supported: read 4 components instead.
static VkFormat vertex_format_supported(VkFormat f) {
    static uint8_t known[256];  // 1 ok, 2 not
    uint32_t i = f < 256 ? f : 0;
    if (!known[i]) {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
        known[i] = (p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) ? 1 : 2;
    }
    if (known[i] == 1) return f;
    { static uint8_t told[256]; if (!told[i]++) LOG("[vk] vertex format %d unsupported: read as 4 components\n", f); }
    switch (f) {
    case VK_FORMAT_R8G8B8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
    case VK_FORMAT_R8G8B8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
    case VK_FORMAT_R8G8B8_SINT: return VK_FORMAT_R8G8B8A8_SINT;
    case VK_FORMAT_R16G16B16_SFLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case VK_FORMAT_R16G16B16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
    case VK_FORMAT_R16G16B16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
    case VK_FORMAT_R16G16B16_UINT: return VK_FORMAT_R16G16B16A16_UINT;
    case VK_FORMAT_R16G16B16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
    case VK_FORMAT_R8G8B8_USCALED: return VK_FORMAT_R8G8B8A8_USCALED;
    case VK_FORMAT_R8G8B8_SSCALED: return VK_FORMAT_R8G8B8A8_SSCALED;
    case VK_FORMAT_R16G16B16_USCALED: return VK_FORMAT_R16G16B16A16_USCALED;
    case VK_FORMAT_R16G16B16_SSCALED: return VK_FORMAT_R16G16B16A16_SSCALED;
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

static VkFormat dyn_vi_fmt(uint32_t fmt) { return vertex_format_supported(vertex_format(fmt)); }

static VkBlendFactor blend_factor(uint8_t f) {
    switch (f) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 0x10: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 0x11: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 0x12: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case 0x61: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x62: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x63: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x64: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: {
        static uint8_t warned[256];
        if (!warned[f]++) LOG("[vk] unknown blend factor %#x\n", f);
        return VK_BLEND_FACTOR_ONE;
    }
    }
}

static VkBlendOp blend_op(uint8_t e) {
    switch (e) {
    case 2: return VK_BLEND_OP_SUBTRACT;
    case 3: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 4: return VK_BLEND_OP_MIN;
    case 5: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

static VkCompareOp compare_fn(uint8_t f) {
    switch (f) {
    case 1: return VK_COMPARE_OP_NEVER;
    case 2: return VK_COMPARE_OP_LESS;
    case 3: return VK_COMPARE_OP_EQUAL;
    case 4: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case 5: return VK_COMPARE_OP_GREATER;
    case 6: return VK_COMPARE_OP_NOT_EQUAL;
    case 7: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

static VkStencilOp stencil_op(uint8_t o) {
    switch (o) {
    case 2: return VK_STENCIL_OP_ZERO;
    case 3: return VK_STENCIL_OP_REPLACE;
    case 4: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 5: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case 6: return VK_STENCIL_OP_INVERT;
    case 7: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 8: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}

static int rt_kind(uint32_t f) {
    switch (f) {
    case 0x03: case 0x08: case 0x0B: case 0x0F: case 0x14: case 0x17: case 0x27: case 0x2C: case 0x2F: case 0x3E: return 2;
    case 0x04: case 0x09: case 0x0C: case 0x10: case 0x15: case 0x18: case 0x28: case 0x2D: case 0x30: return 1;
    default: return 0;
    }
}

// The shader key's kind for an output into format f: rt_kind's, and on a Mali 5 / 6 (unsigned) and 7 / 8 (signed) for
// 16 / 8-bit integer components, so the fragment shader writes the register's low bits (translate.c) as NVIDIA's
// hardware stores them. Mali saturates a wider value instead: BOTW draws BC4 blocks through an RGBA16_UINT view with
// bits above 16 left over (SavageWindRecomp 9950b9e: NPC speech bubbles came out 0xFFFF). Other GPUs: as before (their
// shaders and pipeline keys unchanged). LARECOMP_RT_NARROW=0 / 1: off / on any GPU.
static int rt_kind_key(uint32_t f) {
    int k = rt_kind(f);
    if (!k) return 0;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_RT_NARROW");
        on = e ? atoi(e) != 0 : vk_driver_is_mali();
    }
    if (!on) return k;
    switch (vk_format(f)) {
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16A16_UINT: return 5;
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8A8_UINT: return 6;
    case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R16G16B16A16_SINT: return 7;
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_R8G8B8A8_SINT: return 8;
    default: return k;
    }
}

// Colour target i's format as the draws write it: its view's, when the view names one. BOTW draws its BC4 noise volume
// through a view as RGBA16_UINT (a texel a block); typed by the texture's own format (BC: float), the fragment shader
// wrote floats to an integer target - zero blocks on Mali.
static uint32_t rt_format(int i) {
    return st.rt.has_cview[i] && (st.rt.cview[i].setmask & 4) ? st.rt.cview[i].format : st.rt.color[i]->format;
}

// ================================================================== graphics pipelines
// The draw's states set dynamically with extended dynamic state, baked into the pipeline where the driver lacks it
// (g_vk.eds false: Mali's older drivers); all zero otherwise, so the keys stay as they were. (Depth bias and primitive
// restart: as without extended dynamic state 2, PipeKey.prim_restart.) From LAS Recomp for Android (exec.c PipeFx).
typedef struct {
    uint8_t on, cull, ff, topo, dt, dw, dop, sten;
    uint8_t sop[2][4];  // per face: fail, pass, depth fail, compare
} PipeFx;

// Everything a pipeline bakes in, captured by value so it can be built on a worker thread.
#define ZERO_BINDING 16
typedef struct {
    Prog *prog;
    VkFormat color[8], depth, stencil;
    uint32_t ncolor, samples;
    uint32_t attr_fmt[32], attr_off[32], attr_bind[32];
    uint32_t attr_mask;
    uint32_t stride[17], divisor[17], used_streams;
    uint8_t blend[8][8];
    uint8_t blend_on, a2c, topo_class, poly_fill, depth_clamp;
    uint8_t prim_restart;  // (no extended dynamic state 2 only: primitive restart is pipeline state then)
    uint32_t write_mask[8];
    PipeFx fx;
    uint8_t rp_roaa_mode, rp_subpass;
} PipeKey;

typedef struct {
    PipeKey k;
    uint64_t hash;
    VkPipeline pipe;
    _Atomic int state;   // 0 building, 1 ready, 2 failed
    uint32_t used_s;     // when it was last bound (g_exec_s: no clock read per draw)
    uint64_t seq;        // and that submission (pipe_evict)
    bool evicted;        // its VkPipeline destroyed by pipe_evict: built again at its next use
    uint32_t bump_frame; // (build_bump) the frame its queued build last moved to the queue head
    uint32_t retry_s;    // (failed for lack of memory) built again at its first use from then on (g_exec_s), 0: never
    uint8_t oom_tries;   // how often it failed so, one after the other
    bool waited;         // (schedule_pipeline_build) a draw waits for this build (LARECOMP_TEST_BUILD_HANG counts those)
#ifdef __ANDROID__
    bool prewarmed;
    bool from_lookahead;
    uint64_t hit_fs[2];  // (hit_warm_note) the damage variants noted for it, by their fragment shader
    bool body;           // Link's or an enemy's damage variant (hit_warm_pipeline): VK_COMPILE_BODY
#endif
} Pipe;
// A pipeline that failed for lack of memory (build_pipeline): pipe_evict frees the unused ones at once, whatever
// pipe_keep says. Before, the failure was for good - its draws dropped for the rest of the session: 15 failed with
// VK_ERROR_OUT_OF_DEVICE_MEMORY and ~25k draws skipped every 2 s until the game crashed a few seconds later (#520).
static _Atomic int pipe_oom;
// The vertex binding of a stream in a pipeline that reads the streams `used`: its number, or its place among them where
// the driver wants no gaps (g_vk.vb_compact).
static inline uint32_t vb_slot(uint32_t used, uint32_t s) {
    return g_vk.vb_compact ? (uint32_t)__builtin_popcount(used & ((1u << s) - 1)) : s;
}
static VkObjectCache pipe_cache;
static _Atomic size_t pipeline_keys;
static Pipe *last_pipeline;  // (draw_'s: the previous draw's, reused when nothing changed)

// Pipelines kept: on a Mali (and on low RAM) at most this many, the ones unused longest destroyed. Its driver keeps
// ~0.4 MB of the process's memory and a GPU mapping for each, and BOTW makes thousands over a long session: 5500
// pipelines, 2.3 GB of malloc and 61k memory mappings when a Mali-G720 crashed after ~30 minutes (#310, #316; the
// "fps drops after a while" reports). One unused for 30 s goes; built again (from the pipeline cache) at its next
// use, its draws skipped meanwhile as for a new one. LARECOMP_PIPE_KEEP=<n> (0: never).
static int pipe_keep(void) {
    static int keep = -1;
    if (keep < 0) {
        extern bool vk_low_ram(void);
        const char *e = getenv("LARECOMP_PIPE_KEEP");
        // (every GPU but Adreno's: an Xclipse 530 reached 8165 pipelines and 1.6 GB of malloc in an hour, an Xclipse 540
        // 4375 in 10 minutes, killed for low memory - #327 #345; Turnip's cost little each)
        keep = e ? atoi(e) : (g_vk.props.vendorID != 0x5143 || vk_low_ram()) ? 1500 : 0;
        if (keep > 0) LOG("[vk] pipelines kept: at most %d (the least recently used ones destroyed)\n", keep);
    }
    return keep;
}

static void pipe_evict(void) {
    static uint32_t next;
    int keep = pipe_keep();
    bool oom = atomic_exchange(&pipe_oom, 0) != 0;  // (out of memory: now, and down to 3/4 of the live ones)
    if (!oom && (keep <= 0 || g_exec_s < next)) return;
    next = g_exec_s + 10;  // (every 10 s)
    uint64_t evict_start = bench_clock();
    int live = 0;
    for (size_t i = 0; i < pipe_cache.capacity; i++) {
        Pipe *p = pipe_cache.entries[i].object;
        if (p && !p->evicted && atomic_load(&p->state) == 1) live++;
    }
    if (!oom && live <= keep) { bench_elapsed(BP_EVICT_NS, evict_start); return; }
    uint64_t done = vk_completed_seq();
    int target = oom ? live * 3 / 4 : keep * 4 / 5, gone = 0;
    // oldest first: two passes, the unused for 2 minutes, then for 30 s
    static const uint32_t ages[2] = {120, 30};  // (s)
    for (int pass = 0; pass < 2 && live > target; pass++) {
        uint32_t age = ages[pass];
        for (size_t i = 0; i < pipe_cache.capacity && live > target; i++) {
            Pipe *p = pipe_cache.entries[i].object;
            if (!p || p->evicted || p == last_pipeline || atomic_load(&p->state) != 1) continue;
            if (g_exec_s - p->used_s < age || p->seq > done) continue;
            long long mg0 = vk_mnow();
            vkDestroyPipeline(g_vk.dev, p->pipe, NULL);
            vk_mgrow_add(MG_GPIPE, mg0);  // (given back)
            p->pipe = VK_NULL_HANDLE;
            atomic_store(&p->state, 0);
            p->evicted = true;
            atomic_fetch_sub(&live_gpipes, 1);  // (built again: counted again)
            live--, gone++;
        }
    }
    bench_elapsed(BP_EVICT_NS, evict_start);
    if (evict_start) bench_add(BP_EVICTED, gone);
    static int nlog;
    if (gone && nlog++ < 20) LOG("[vk] pipelines: %d unused ones destroyed, %d kept\n", gone, live);
}

#ifdef __ANDROID__
static Pipe *pw_pending;
#define PW_PENDING_DECLARED
#endif

// ---- freeing programs and their pipelines (render thread; nothing building with them, the GPU done with them)
static void pipe_free(Pipe *pp) {
    if (pp == last_pipeline) last_pipeline = NULL;
#ifdef __ANDROID__
    if (pp == pw_pending) pw_pending = NULL;
#endif
    if (pp->pipe) {
        long long mg0 = vk_mnow();
        vkDestroyPipeline(g_vk.dev, pp->pipe, NULL);
        vk_mgrow_add(MG_GPIPE, mg0);
        if (!pp->evicted && atomic_load(&pp->state) == 1) atomic_fetch_sub(&live_gpipes, 1);
    }
    free(pp);
}

// (a graphics program; compute ones: cs_free)
static void prog_free(Prog *p) {
    if (p == last_prog) last_prog = NULL;
    long long mg0 = vk_mnow();
    if (p->vs) vkDestroyShaderModule(g_vk.dev, p->vs, NULL);
    if (p->fs) vkDestroyShaderModule(g_vk.dev, p->fs, NULL);
    vk_mgrow_add(MG_MODULE, mg0);  // (given back)
    if (p->layout) {
        vkDestroyPipelineLayout(g_vk.dev, p->layout, NULL);
        atomic_fetch_sub(&live_programs, 1);  // (counted where compile_program made it)
    }
    for (int i = 0; i < 2; i++)
        if (p->set_layout[i]) vkDestroyDescriptorSetLayout(g_vk.dev, p->set_layout[i], NULL);
    maxwell_free(p->vi);
    maxwell_free(p->fi);
    free(p);
}

// Drops the entries whose object gone() says goes (the index rebuilt: lookups only on the render thread)
static void cache_drop(VkObjectCache *c, bool (*gone)(void *)) {
    VkObjectCache n = {0};
    for (size_t i = 0; i < c->capacity; i++) {
        VkObjectEntry e = c->entries[i];
        if (!e.key || (e.object && gone(e.object))) continue;
        vk_object_slot(&n, e.key)->object = e.object;
    }
    free(c->entries);
    *c = n;
}
static bool pipe_gone(void *o) { Pipe *pp = o; if (pp->k.prog->evict != 1) return false; pipe_free(pp); return true; }
static bool prog_gone(void *o) { Prog *p = o; if (p->evict != 1) return false; prog_free(p); return true; }

// Programs kept: like the pipelines (pipe_keep), on a Mali and on low RAM the ones unused for minutes are freed once
// more than this many are alive - their shader modules, layouts, translation and every pipeline made from them -
// and built again at their next use (its draws skipped meanwhile, as for a new one). They were never freed: 1513
// after 30 minutes when a Mali-G720 closed at Android's memory mappings limit (#450), 3757 after 3.5 hours (#420).
// Checked with the pipelines, every 10 s. LARECOMP_PROG_KEEP=<n> (0: never).
static int prog_keep(void) {
    static int keep = -1;
    if (keep < 0) {
        const char *e = getenv("LARECOMP_PROG_KEEP");
        keep = e ? atoi(e) : pipe_keep() > 0 ? 1000 : 0;
        if (keep > 0) LOG("[vk] programs kept: at most %d (the ones unused for minutes freed)\n", keep);
    }
    return keep;
}

static void prog_evict(void) {
    static uint32_t next;
    int keep = prog_keep(), live = atomic_load(&live_programs);
    if (keep <= 0 || g_exec_s < next || live <= keep) return;
    next = g_exec_s + 10;  // (every 10 s)
    uint64_t done = vk_completed_seq();
    int target = keep * 4 / 5, freed = 0, fpipes = 0;
    static uint32_t ages[2];  // (s: oldest first, the unused for 10 minutes, then for 3 - LARECOMP_PROG_AGE=<s>: the
                              // second, a test of freeing and building again)
    if (!ages[0]) {
        const char *e = getenv("LARECOMP_PROG_AGE");
        ages[1] = e && atoi(e) > 0 ? (uint32_t)atoi(e) : 180;
        ages[0] = ages[1] > 600 ? ages[1] : 600;
        if (e) ages[0] = ages[1];
    }
    for (int pass = 0; pass < 2 && live > target; pass++) {
        int want = live - target, marked = 0;
        for (size_t i = 0; i < prog_cache.capacity; i++) {
            Prog *p = prog_cache.entries[i].object;
            if (!p) continue;
            p->evict = atomic_load(&p->state) == 1 && p != last_prog && g_exec_s - p->used_s >= ages[pass] && p->used_seq <= done;
        }
        // (a pipeline of its still building, or still in the GPU's hands, keeps it)
        for (size_t i = 0; i < pipe_cache.capacity; i++) {
            Pipe *pp = pipe_cache.entries[i].object;
            if (!pp || !pp->k.prog->evict) continue;
            if ((atomic_load(&pp->state) == 0 && !pp->evicted) || pp->seq > done) pp->k.prog->evict = 0;
        }
        for (size_t i = 0; i < prog_cache.capacity; i++) {  // (no more than needed)
            Prog *p = prog_cache.entries[i].object;
            if (p && p->evict) { if (marked < want) marked++; else p->evict = 0; }
        }
        if (!marked) continue;
        for (size_t i = 0; i < prog_cache.capacity; i++) {
            Prog *p = prog_cache.entries[i].object;
            if (p && !p->evict && p->ivar && p->ivar->evict == 1) p->ivar = NULL;
        }
        size_t np = pipe_cache.count;
        cache_drop(&pipe_cache, pipe_gone);
        fpipes += (int)(np - pipe_cache.count);
        cache_drop(&prog_cache, prog_gone);
        atomic_store(&pipeline_keys, pipe_cache.count);
        atomic_store(&program_keys, prog_cache.count);
        freed += marked, live -= marked;
    }
    static int nlog;
    if (freed && nlog++ < 20) LOG("[vk] programs: %d unused ones freed with %d pipeline keys, %d kept\n", freed, fpipes, live);
}

// 8 bytes a step (PipeKey is ~700 bytes, hashed per draw); in-memory tables only - hmix values are compared with
// stored constants (fragment-shader hashes) and must not change.
static uint64_t hash_words(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (; n >= 8; n -= 8, b += 8) { uint64_t w; memcpy(&w, b, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; n; n--, b++) { h = (h ^ *b) * 0x100000001B3ull; }
    return h ^ (h >> 32);
}

static uint64_t hmix(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}

static uint64_t pw_hash_words(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (; n >= 8; n -= 8, b += 8) { uint64_t w; memcpy(&w, b, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; n; n--, b++) { h = (h ^ *b) * 0x100000001B3ull; }
    return h ^ (h >> 32);
}

static uint64_t prog_cache_key_hash(uint64_t vs_code, uint64_t fs_code, const ShaderKey *vkey, const ShaderKey *fkey) {
    uint64_t codes[2] = {vs_code, fs_code};
    uint64_t h = hash_words(0xcbf29ce484222325ull, codes, sizeof codes);
    h = hash_words(h, vkey, sizeof *vkey);
    uint8_t ftail[9];
    memcpy(ftail, fkey->rt_kind, 8);
    ftail[8] = fkey->no_ds_write ? 0xE1u : 0u;
    h = hash_words(h, ftail, sizeof ftail);
    if (fkey->soft_linear) h = hash_words(h, &fkey->soft_linear, 4 * sizeof(uint64_t));
    if (fkey->local_read_slot[0]) {
        h = hash_words(h, fkey->local_read_slot, sizeof fkey->local_read_slot);
        h = hash_words(h, fkey->local_read_att, sizeof fkey->local_read_att);
    }
    if (fkey->tex_uint | fkey->tex_sint) h = hash_words(h ^ 0x17, &fkey->tex_uint, 8);
    return h ? h : 1ull;
}

static VkPrimitiveTopology topo_class_base(uint8_t c) {
    return c == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : c == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

// LARECOMP_TEST_BUILD_HANG=<n>[:<ms>] (test): the n-th build of a pipeline a draw waits for sleeps <ms> (default 30000)
// before it starts, as a driver compile that hangs would - on the render thread the game stops for that long
// (LARECOMP_INLINE_BUILDS=1), on a helper thread the draw is skipped at the ceiling and the game goes on. With a fragment
// shader's address for <n> (0x24d329b00) every pipeline of that shader does: the ceiling's wait is once per shader.
static void test_build_hang(Pipe *pp) {
    static _Atomic long n = -1, ms;
    static _Atomic long seen;
    static _Atomic uint64_t fs;
    long want = atomic_load_explicit(&n, memory_order_acquire);
    if (want < 0) {
        const char *e = getenv("LARECOMP_TEST_BUILD_HANG");
        long w = e ? atol(e) : 0;
        if (e && !strncmp(e, "0x", 2)) atomic_store_explicit(&fs, strtoull(e, NULL, 16), memory_order_relaxed), w = 1;
        const char *c = e ? strchr(e, ':') : NULL;
        atomic_store_explicit(&ms, c && atol(c + 1) > 0 ? atol(c + 1) : 30000, memory_order_relaxed);
        atomic_store_explicit(&n, want = w > 0 ? w : 0, memory_order_release);
    }
    if (!want) return;
    uint64_t f = atomic_load_explicit(&fs, memory_order_relaxed);
    if (f) {
        if (pp->k.prog->code[1] != f) return;
        want = atomic_fetch_add_explicit(&seen, 1, memory_order_relaxed) + 1;
    } else if (!pp->waited || atomic_fetch_add_explicit(&seen, 1, memory_order_relaxed) + 1 != want) return;
    long t = atomic_load_explicit(&ms, memory_order_relaxed);
    LOG("[vk] LARECOMP_TEST_BUILD_HANG: pipeline build %ld (fs %llx) sleeps %ld ms on %s\n", want,
        (unsigned long long)pp->k.prog->code[1], t,
        g_render_build ? "the render thread" : g_helper_build ? "a helper thread" : "a worker");
    struct timespec ts = {t / 1000, (t % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) && errno == EINTR) {}
}

static bool build_pipeline_ex(Pipe *pp, bool cache_only) {
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        if (!cache_only) signal_build_done(&pp->state, 2);
        return false;
    }
    if (!cache_only) test_build_hang(pp);  // (cache_only never compiles)
    uint64_t bench_t0 = bench_clock();
    PipeKey *k = &pp->k;
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = k->prog->vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = k->prog->fs, .pName = "main"}};
    VkVertexInputAttributeDescription va[32];
    VkVertexInputBindingDescription vb[17];
    VkVertexInputBindingDivisorDescriptionEXT vd[17];
    VkPipelineVertexInputDivisorStateCreateInfoEXT dvi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (!g_vk.dyn_vi) {
        uint32_t na = 0, nb = 0, nd = 0;
        for (int i = 0; i < 32; i++)
            if (k->attr_mask & (1u << i)) va[na++] = (VkVertexInputAttributeDescription){(uint32_t)i, vb_slot(k->used_streams, k->attr_bind[i]), k->attr_fmt[i], k->attr_off[i]};
        for (uint32_t s = 0; s < 17; s++) {
            if (!(k->used_streams & (1u << s))) continue;
            bool inst = k->divisor[s] != 0;
            uint32_t slot = vb_slot(k->used_streams, s);
            vb[nb++] = (VkVertexInputBindingDescription){slot, k->stride[s], inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
            if (inst && k->divisor[s] > 1 && g_vk.divisor) vd[nd++] = (VkVertexInputBindingDivisorDescriptionEXT){slot, k->divisor[s]};
        }
        dvi.vertexBindingDivisorCount = nd;
        dvi.pVertexBindingDivisors = vd;
        vi.pNext = nd ? &dvi : NULL;
        vi.vertexBindingDescriptionCount = nb;
        vi.pVertexBindingDescriptions = vb;
        vi.vertexAttributeDescriptionCount = na;
        vi.pVertexAttributeDescriptions = va;
    }
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = topo_class_base(k->topo_class), .primitiveRestartEnable = k->prim_restart};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    // (no extended dynamic state 2: depth bias always on, "off" being a bias of zero - draw_ sets it either way)
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = k->poly_fill ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE, .lineWidth = 1,
                                                 .depthClampEnable = k->depth_clamp, .depthBiasEnable = !g_vk.eds2};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = (VkSampleCountFlagBits)k->samples, .alphaToCoverageEnable = k->a2c};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba[8] = {0};
    for (uint32_t i = 0; i < k->ncolor; i++) {
        cba[i].colorWriteMask = k->write_mask[i];
        if ((k->blend_on >> i) & 1) {
            const uint8_t *b = k->blend[i];
            cba[i].blendEnable = VK_TRUE;
            cba[i].srcColorBlendFactor = blend_factor(b[1]);
            cba[i].dstColorBlendFactor = blend_factor(b[2]);
            cba[i].srcAlphaBlendFactor = blend_factor(b[3]);
            cba[i].dstAlphaBlendFactor = blend_factor(b[4]);
            cba[i].colorBlendOp = blend_op(b[5]);
            cba[i].alphaBlendOp = blend_op(b[6]);
        }
    }
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = k->ncolor, .pAttachments = cba};
#ifdef VK_EXT_rasterization_order_attachment_access
    if (g_vk.classic_roaa && g_vk.roaa_color && vk_rp_subpass_is_roaa(k->rp_roaa_mode, k->rp_subpass))
        cb.flags |= VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;
#endif
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = NDYN, .pDynamicStates = DYN};
#ifdef __ANDROID__
    _Static_assert(sizeof DYN / sizeof DYN[0] + 1 <= 24, "gdyn buffer too small");
    VkDynamicState gdyn[24];
    if (g_vk.dyn_vi) {
        uint32_t ngdyn = NDYN;
        memcpy(gdyn, DYN, ngdyn * sizeof *gdyn);
        gdyn[ngdyn++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
        dy.dynamicStateCount = ngdyn;
        dy.pDynamicStates = gdyn;
    }
#endif
    if (k->fx.on) {  // (no extended dynamic state: the draw's own, PipeFx)
        const PipeFx *x = &k->fx;
        ia.topology = (VkPrimitiveTopology)x->topo;
        rs.cullMode = x->cull;
        rs.frontFace = (VkFrontFace)x->ff;
        ds.depthTestEnable = x->dt;
        ds.depthWriteEnable = x->dw;
        ds.depthCompareOp = (VkCompareOp)x->dop;
        ds.stencilTestEnable = x->sten;
        ds.front = (VkStencilOpState){(VkStencilOp)x->sop[0][0], (VkStencilOp)x->sop[0][1], (VkStencilOp)x->sop[0][2], (VkCompareOp)x->sop[0][3]};
        ds.back = (VkStencilOpState){(VkStencilOp)x->sop[1][0], (VkStencilOp)x->sop[1][1], (VkStencilOp)x->sop[1][2], (VkCompareOp)x->sop[1][3]};
    }
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = k->ncolor,
                                        .pColorAttachmentFormats = k->color, .depthAttachmentFormat = k->depth,
                                        .stencilAttachmentFormat = k->stencil};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = g_vk.dyn_vi ? NULL : &vi, .pInputAssemblyState = &ia,
                                       .pViewportState = &vs, .pRasterizationState = &rs, .pMultisampleState = &ms,
                                       .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dy,
                                       .layout = k->prog->layout};
    if (!g_vk.dyn_render) {  // (no dynamic rendering: against a compatible render pass, rpcompat.c)
        VkRenderPass crp = vk_rp_compat_ex2(k->ncolor, k->color, k->depth, k->stencil, ms.rasterizationSamples,
                                            k->rp_roaa_mode, true);
        if (!crp) {
            if (cache_only) return false;
            pp->retry_s = g_exec_s + 5;
            atomic_store(&pipe_oom, 1);
            signal_build_done(&pp->state, 2);
            return false;
        }
        pi.pNext = ri.pNext, pi.renderPass = crp, pi.subpass = k->rp_subpass;
    }
#ifdef __ANDROID__
    if (cache_only) pi.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    if (g_vk.exec_stats && !cache_only) pi.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    if (!cache_only) {  // LARECOMP_LOG_PIPE=1: each pipeline's shaders before the driver compiles them (a crash in its compiler: the
        // last line names the pair; their sources with LARECOMP_SAVE_MSL, build/glsl/<address>_vs|fs.glsl)
        static int logp = -1;
        if (logp < 0) logp = getenv("LARECOMP_LOG_PIPE") != NULL;
        if (logp) LOG("[pipe] compiling vs %llx fs %llx\n", (unsigned long long)k->prog->code[0], (unsigned long long)k->prog->code[1]);
    }
#endif
    long long mg0 = vk_mnow();
    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &pipe);
    if (cache_only && r != VK_SUCCESS) {
        if (pipe != VK_NULL_HANDLE) vkDestroyPipeline(g_vk.dev, pipe, NULL);
        return false;
    }
    if (r == VK_SUCCESS) pp->pipe = pipe;
    else if (pipe != VK_NULL_HANDLE) vkDestroyPipeline(g_vk.dev, pipe, NULL);
    vk_mgrow_add(MG_GPIPE, mg0);
    if (!cache_only) {  // LARECOMP_PIPE_FAIL_OOM=<n>: the n-th to (n+19)-th pipelines built fail once as out of device memory (a test of
        // the retry, #520; twenty, so some of them are drawn again)
        static long fail_at = -1;
        static _Atomic long built;
        if (fail_at < 0) fail_at = getenv("LARECOMP_PIPE_FAIL_OOM") ? atol(getenv("LARECOMP_PIPE_FAIL_OOM")) : 0;
        long nth = fail_at > 0 && r == VK_SUCCESS ? atomic_fetch_add(&built, 1) + 1 : 0;
        if (nth && nth >= fail_at && nth < fail_at + 20) {
            vkDestroyPipeline(g_vk.dev, pp->pipe, NULL);
            pp->pipe = VK_NULL_HANDLE;
            r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    if (bench_t0) {
        bench_elapsed(BP_BUILD_NS, bench_t0);
        bench_record(BP_BUILDS, 1);
    }
    if (r != VK_SUCCESS) {
        static int n;
        if (n++ < 10) LOG("[vk] pipeline creation failed: %d\n", r);
    }
#ifdef __ANDROID__
    if (r == VK_SUCCESS && g_vk.exec_stats && !cache_only) {  // (LARECOMP_SHADER_STATS) one line per compiled stage
        uint64_t fsh = hmix(1469598103934665603ull, (const void *)(uintptr_t)(k->prog->code[1] + 0x30), 0x200);
        VkPipelineInfoKHR pinfo = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = pp->pipe};
        VkPipelineExecutablePropertiesKHR props[4];
        uint32_t ne = 4;
        for (uint32_t e = 0; e < 4; e++) props[e] = (VkPipelineExecutablePropertiesKHR){.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR};
        if (vkGetPipelineExecutablePropertiesKHR(g_vk.dev, &pinfo, &ne, props) >= 0) {
            for (uint32_t e = 0; e < ne; e++) {
                VkPipelineExecutableInfoKHR ei = {.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = pp->pipe, .executableIndex = e};
                VkPipelineExecutableStatisticKHR sts[32];
                uint32_t ns = 32;
                for (uint32_t q = 0; q < 32; q++) sts[q] = (VkPipelineExecutableStatisticKHR){.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
                if (vkGetPipelineExecutableStatisticsKHR(g_vk.dev, &ei, &ns, sts) < 0) continue;
                char line[1024];
                int o = snprintf(line, sizeof line, "[stats] fs %016llx vs %llx fs %llx %s:", (unsigned long long)fsh,
                                 (unsigned long long)k->prog->code[0], (unsigned long long)k->prog->code[1], props[e].name);
                for (uint32_t q = 0; q < ns && o < (int)sizeof line - 64; q++) {
                    if (sts[q].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
                        o += snprintf(line + o, sizeof line - o, " %s=%llu", sts[q].name, (unsigned long long)sts[q].value.u64);
                    else if (sts[q].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR)
                        o += snprintf(line + o, sizeof line - o, " %s=%lld", sts[q].name, (long long)sts[q].value.i64);
                }
                LOG("%s\n", line);
            }
        }
    }
#endif
    atomic_fetch_add(&stat_compiles, 1);
    if (r == VK_SUCCESS) {
        atomic_fetch_add(&live_gpipes, 1);
        pp->oom_tries = 0;
#ifdef __ANDROID__
        if (k->prog && !k->prog->fetch_n && k->prog->vs_spv_hash && k->prog->fs_spv_hash)
            vk_pipe_manifest_record_live(k->prog->vs_spv_hash, k->prog->fs_spv_hash,
                                         k->prog->vs_nwords, k->prog->fs_nwords,
                                         &k->color, (uint32_t)(sizeof(PipeKey) - offsetof(PipeKey, color)));
#endif
    }
    if (r != VK_SUCCESS) {  // (each failing key once: its draws are dropped - for lack of memory, until a retry)
        static int n;
        // Out of host memory again after the unused pipelines were freed: some drivers say it of a pipeline they can't
        // build at all (Maleoon, #636). It is tried again later and later, and frees nothing more.
        bool host = r == VK_ERROR_OUT_OF_HOST_MEMORY, mem = host || r == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (mem && pp->oom_tries < 8) pp->oom_tries++;
        uint32_t wait = host ? 5u << (pp->oom_tries - 1) : 5;  // (s: 5, 10 ... 640)
        bool free_unused = mem && !(host && pp->oom_tries > 1);
        char what[96] = "";
        if (mem) snprintf(what, sizeof what, " - out of memory%s, built again in %u s",
                          free_unused ? ": unused pipelines freed" : "", wait);
        if (n++ < 20) LOG("[vk] graphics pipeline failed (%d): vs %llx fs %llx%s\n", (int)r,
                          (unsigned long long)k->prog->code[0], (unsigned long long)k->prog->code[1], what);
        if (mem) pp->retry_s = g_exec_s + wait;
        if (free_unused) atomic_store(&pipe_oom, 1);
    }
    signal_build_done(&pp->state, r == VK_SUCCESS ? 1 : 2);
    return r == VK_SUCCESS;
}

static void build_pipeline(void *arg) {
#ifdef __ANDROID__
    if (((Pipe *)arg)->body) {
        int rank = vk_compile_rank;
        vk_compile_rank = VK_COMPILE_BODY;
        (void)build_pipeline_ex((Pipe *)arg, false);  // (from here vk_exec_reset may free it)
        vk_compile_rank = rank;
        return;
    }
#endif
    (void)build_pipeline_ex((Pipe *)arg, false);
}

// A draw skipped because its pipeline or program is still queued moves that job to the head of its queue (at most
// once every 15 frames per object; Mali by default, LARECOMP_BUILD_BUMP=1/0 overrides, LARECOMP_AB=<n>:bump).
static bool build_bump_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_BUILD_BUMP");
        on = e ? atoi(e) != 0 : g_vk.props.vendorID == 0x13B5;
    }
    extern int vk_ab(const char *what);
    int ab = vk_ab("bump");
    return ab >= 0 ? ab == 1 : on;
}
static bool bump_due(uint32_t *bump_frame) {
    uint32_t f = (uint32_t)renderer_present_count();
    if (*bump_frame && f - *bump_frame < 15) return false;
    *bump_frame = f ? f : 1;
    return true;
}
static bool bump_queue(pthread_mutex_t *lock, pthread_cond_t *cond, Job **head, Job **tail, void *arg) {
    Job *j = mw_job_steal(lock, head, tail, arg);
    if (!j) return false;
    pthread_mutex_lock(lock);
    Job **at = head;
#ifdef __ANDROID__
    // (after Link's damage variants, hit_warm.inc: no draw lacks them yet, and a hundred bumped ones kept them waiting 6 s)
    for (Job *b = *head; b && vk_compile_lock_on(); b = b->next)
        if (b->fn == build_pipeline && ((Pipe *)b->arg)->body) at = &b->next;
#endif
    j->next = *at;
    *at = j;
    if (!j->next) *tail = j;
    pthread_cond_signal(cond);
    pthread_mutex_unlock(lock);
    return true;
}
static void build_bump(Pipe *pp) {
    if (!build_bump_on() || !bump_due(&pp->bump_frame)) return;
    bump_queue(&jobs_lock, &jobs_cond, &jobs_head, &jobs_tail, pp);
}
static void prog_bump(Prog *p) {
    if (!p || !build_bump_on() || !bump_due(&p->bump_frame)) return;
    atomic_store_explicit(&p->urgent, 1, memory_order_relaxed);
    if (!bump_queue(&jobs_lock, &jobs_cond, &jobs_head, &jobs_tail, p))
        bump_queue(&tjobs_lock, &tjobs_cond, &tjobs_head, &tjobs_tail, p);
}

static bool keep_build_log_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_LOG_KEEP_BUILD");
        on = e && *e && atoi(e) != 0;
    }
    return on != 0;
}

static uint8_t g_cur_keep_reason;
static uint32_t g_keep_la_dispatched;
#ifdef __ANDROID__
static bool keep_lookahead_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("LARECOMP_NO_KEEP_LOOKAHEAD");
        on = !e || atoi(e) == 0;
    }
    return on != 0;
}
static uint32_t keep_lookahead_dispatch(void);
#endif

static void build_pipeline_urgent(Pipe *pp) {
#ifdef __ANDROID__
    WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, pp->k.prog ? pp->k.prog->code[1] : 0);
#endif
    uint64_t t0 = plat_now_ns();
    g_render_build = true;
    build_pipeline(pp);
    g_render_build = false;
    uint64_t dt = plat_now_ns() - t0;
    account_build_wait(dt);
    if (keep_build_log_on()) {
        NvnTexture *rt0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        uint8_t kr = g_cur_keep_reason;
        LOG("[keep-build] frame %llu reason=%u(%s%s%s) ncolor=%d rt0=%ux%u lv=%u f=%#x tgt=%u depth=%d vs=%llx fs=%llx dt=%.2f ms la_queued=%u la_hit=%d\n",
            (unsigned long long)renderer_present_count(), kr,
            (kr & 1u) ? "no_depth" : "", ((kr & 1u) && (kr & 6u)) ? "|" : "",
            (kr & 2u) ? ((kr & 4u) ? "persistent|one_off" : "persistent") : ((kr & 4u) ? "one_off" : ""),
            st.rt.ncolor, rt0 ? rt0->width : 0u, rt0 ? rt0->height : 0u, rt0 ? rt0->levels : 0u,
            rt0 ? rt0->format : 0u, rt0 ? rt0->target : 0u, st.rt.depth != NULL,
            (unsigned long long)(pp->k.prog ? pp->k.prog->code[0] : 0),
            (unsigned long long)(pp->k.prog ? pp->k.prog->code[1] : 0),
            dt / 1e6, g_keep_la_dispatched, pp->from_lookahead ? 1 : 0);
    }
#ifdef __ANDROID__
    vk_wd_leave(wm);
#endif
}

static void schedule_pipeline_build(Pipe *pp, bool keep) {
    pp->waited = keep;
    StuckShader *s = stuck_shader(pp->k.prog->code[1]);
    if (s) {  // (a build of its ran past the ceiling: never waited for again, two at a time, off the workers)
        pthread_mutex_lock(&build_done_lock);
        _Atomic int **slot = !s->running ? &s->running : !s->probe ? &s->probe : NULL;
        if (slot) *slot = &pp->state;
        pthread_mutex_unlock(&build_done_lock);
        if (!slot) pp->evicted = true;  // (not started: asked for again at its next draw)
        else if (!build_helper_start(build_pipeline, pp)) run_job_ex(build_pipeline, pp, false);
        return;
    }
    if (sync_shaders()) {
#ifdef __ANDROID__
        if (!g_inline_steal) {
            WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, pp->k.prog ? pp->k.prog->code[1] : 0);
            run_job_ex(build_pipeline, pp, false);
            vk_wd_leave(wm);
            return;
        }
#endif
        run_job_ex(build_pipeline, pp, false);
        return;
    }
    if (keep && urgent_shaders_on()) {
        g_keep_la_dispatched = 0;
#ifdef __ANDROID__
        if (g_vk.pipe_cache_ctrl && g_vk.pcache && !g_vk.exec_stats && !g_inline_steal) {
            WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, pp->k.prog ? pp->k.prog->code[1] : 0);
            uint64_t t0 = plat_now_ns();
            bool hit = build_pipeline_ex(pp, true);
            uint64_t dt = plat_now_ns() - t0;
            account_build_wait(dt);
            vk_wd_leave(wm);
            if (hit) {
                atomic_fetch_add_explicit(&stat_warm_pipe_hits, 1, memory_order_relaxed);
                return;
            }
            if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
                signal_build_done(&pp->state, 2);
                return;
            }
            atomic_fetch_add_explicit(&stat_warm_pipe_misses, 1, memory_order_relaxed);
            if (keep_lookahead_on()) g_keep_la_dispatched = keep_lookahead_dispatch();
        }
#endif
        if (inline_builds_ok()) build_pipeline_urgent(pp);
        // (on a helper thread, waited for under the ceiling - wait_built_job)
        else if (!build_helper_start(build_pipeline, pp)) run_job_ex(build_pipeline, pp, true);
        return;
    }
#ifdef __ANDROID__
    if (g_vk.pipe_cache_ctrl && g_vk.pcache && !g_vk.exec_stats && !g_inline_steal) {
        uint64_t frame = renderer_present_count();
        warm_inline_budget_refresh(frame);
        if (vk_warm_budget_allow(&warm_budget, frame)) {
            WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, pp->k.prog ? pp->k.prog->code[1] : 0);
            uint64_t t0 = plat_now_ns();
            bool hit = build_pipeline_ex(pp, true);
            uint64_t dt = plat_now_ns() - t0;
            vk_warm_budget_account(&warm_budget, frame, dt);
            account_build_wait(dt);
            vk_wd_leave(wm);
            if (hit) {
                atomic_fetch_add_explicit(&stat_warm_pipe_hits, 1, memory_order_relaxed);
                return;
            }
            if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
                signal_build_done(&pp->state, 2);
                return;
            }
            atomic_fetch_add_explicit(&stat_warm_pipe_misses, 1, memory_order_relaxed);
        }
    }
#endif
    run_job_ex(build_pipeline, pp, false);
}

#ifdef __ANDROID__
#define PW_HASH_WORDS pw_hash_words
#include "pipeline_prewarm.inc"
#undef PW_HASH_WORDS

static uint8_t trsw_perf(void);

static void fill_pipe_manifest_env(PipeManifestEnv *env) {
    memset(env, 0, sizeof *env);
    env->game_version = g_game_version ? g_game_version : rt_game_version();
    env->vendor_id = g_vk.props.vendorID;
    env->device_id = g_vk.props.deviceID;
    env->driver_version = g_vk.props.driverVersion;
    env->vk_flags = prewarm_vk_flags();
    env->hdr_mode = (uint32_t)g_vk.sc_format;
    env->reserved_flags = (g_vk.vb_compact ? 1u : 0u) | (g_vk.mali_rp_store_opt ? 2u : 0u);
    env->trsw_perf = trsw_perf();
    env->baked_size = PW_BAKED_SIZE;
    memcpy(env->cache_uuid, g_vk.props.pipelineCacheUUID, VK_UUID_SIZE);
}

static void init_pipe_manifest_from_exec(void) {
    PipeManifestEnv env;
    fill_pipe_manifest_env(&env);
    vk_pipe_manifest_init(&env);
}

// [translator-id begin]
// The game's flags as they'll be in play: on the start screen its heap isn't placed yet (vk_heap_place), and what is
// translated then has to match what the game asks for later.
static bool heap_place_asked(uint64_t size, bool say);
static uint32_t game_trans_flags(int stage) {
    uint32_t tf = current_trans_flags(stage);
    if (atomic_load_explicit(&heap_place_done, memory_order_acquire) || !heap_place_asked(HEAP_MAX, false)) return tf;
    tf &= ~(uint32_t)(MW_TF_GMEM_MAP_ALL | MW_TF_GMEM_MISS_LOG | MW_TF_CB_WINDOW);
    if (HEAP_MAX > g_vk.props.limits.maxStorageBufferRange && !getenv("LARECOMP_VK_NO_GWIN")) tf |= MW_TF_GMEM_MAP_ALL;
    const char *cw = getenv("LARECOMP_CB_WINDOW");  // (cbwin_wanted with the heap placed)
    if (cw && atoi(cw)) tf |= MW_TF_CB_WINDOW;
    return tf;
}

bool vk_exec_precompile_flags_current(uint32_t vs_tf, uint32_t fs_tf) {
    return game_trans_flags(STAGE_VERTEX) == vs_tf && game_trans_flags(STAGE_FRAGMENT) == fs_tf;
}

void vk_exec_prepare_maxwell_globals(void) {
    pthread_mutex_lock(&translate_lock);
    uint32_t vs_tf = game_trans_flags(STAGE_VERTEX);
    maxwell_gmem_base = HEAP_BASE;
    maxwell_gmem_size = HEAP_MAX;
    maxwell_no_int64 = (vs_tf & MW_TF_NO_INT64) != 0;
    maxwell_gmem_map_all = (vs_tf & MW_TF_GMEM_MAP_ALL) != 0;
    maxwell_gmem_miss_log = (vs_tf & MW_TF_GMEM_MISS_LOG) != 0;
    if (getenv("LARECOMP_GMISS_STAGES"))
        maxwell_gmem_miss_stages = (unsigned)strtoul(getenv("LARECOMP_GMISS_STAGES"), NULL, 0);
    maxwell_brx_window = !getenv("LARECOMP_BRX_ALL_LABELS");
    maxwell_static_stacks = !getenv("LARECOMP_DYN_STACKS");
    maxwell_structured = structure_on();
    maxwell_struct_skips = !getenv("LARECOMP_NO_STRUCT_SKIPS");
    maxwell_no_switch = qcom_no_switch();
    maxwell_no_local_struct = qcom_no_switch() && !getenv("LARECOMP_QCOM_LOCAL");
    maxwell_native_half = !getenv("LARECOMP_BITWISE_HALF");
    maxwell_fast_minmax = !getenv("LARECOMP_SAFE_MATH");
    maxwell_cb_window = (vs_tf & MW_TF_CB_WINDOW) != 0;
    maxwell_cb1_opaque = cb1_opaque_on();
    maxwell_finite_position = finite_position_on();
    pthread_mutex_unlock(&translate_lock);
}
// [translator-id end]

void vk_exec_get_precompile_env(VkPrecompileEnv *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    PipeManifestEnv pme;
    fill_pipe_manifest_env(&pme);
    extern size_t vk_pipeline_cache_loaded_bytes(void);
    uint32_t vs_tf = game_trans_flags(STAGE_VERTEX);
    uint32_t fs_tf = game_trans_flags(STAGE_FRAGMENT);
    out->vs_tf = vs_tf;
    out->fs_tf = fs_tf;
    out->trsw_perf = (uint8_t)pme.trsw_perf;
    out->meta_build_id = MW_META_BUILD_ID;
    uint32_t cfg[3] = {vs_tf, fs_tf, pme.trsw_perf};
    out->pack_tag = shader_pack_make_tag(MW_META_BUILD_ID, cfg, 3);
    out->gmem_base = HEAP_BASE;
    out->gmem_size = HEAP_MAX;
    out->vk_flags = pme.vk_flags;
    out->hdr_mode = pme.hdr_mode;
    out->reserved_flags = pme.reserved_flags;
    out->baked_size = pme.baked_size;
    out->game_version = pme.game_version;
    out->driver_epoch = pipe_manifest_compute_epoch(&pme);
    out->pcache_empty = vk_pipeline_cache_loaded_bytes() < 4096u;
    out->pipe_cache_ctrl = g_vk.pipe_cache_ctrl;
}

/* Flat-RSS batched graphics pipeline prewarmer: builds batch into g_vk.pcache and destroys every handle immediately. */
uint32_t vk_exec_precompile_pipe_batch(const PipeManifestRec *recs, uint32_t n,
                                       uint32_t *out_ok_mask, uint32_t *out_failed) {
    if (out_failed) *out_failed = 0;
    if (!recs || n == 0 || n > 128u || !g_vk.dev || !g_vk.pcache) return 0;

    typedef struct {
        uint64_t spv_h;
        uint8_t is_fs;
        VkShaderModule mod;
        VkBindingInfo binds[MAX_BIND];
        int nbinds;
    } BatchMod;
    typedef struct {
        uint32_t rec_idx;
        VkDescriptorSetLayout dsl[2];
        VkPipelineLayout layout;
        VkPipelineShaderStageCreateInfo stages[2];
        VkVertexInputAttributeDescription va[32];
        VkVertexInputBindingDescription vb[17];
        VkVertexInputBindingDivisorDescriptionEXT vd[17];
        VkPipelineVertexInputDivisorStateCreateInfoEXT dvi;
        VkPipelineVertexInputStateCreateInfo vi;
        VkPipelineInputAssemblyStateCreateInfo ia;
        VkPipelineViewportStateCreateInfo vp;
        VkPipelineRasterizationStateCreateInfo rs;
        VkPipelineMultisampleStateCreateInfo ms;
        VkPipelineDepthStencilStateCreateInfo ds;
        VkPipelineColorBlendAttachmentState cba[8];
        VkPipelineColorBlendStateCreateInfo cb;
        VkPipelineDynamicStateCreateInfo dy;
        VkDynamicState gdyn[24];
        VkPipelineRenderingCreateInfo ri;
        PipeKey k;
    } BatchItem;

    BatchMod *mods = (BatchMod *)calloc(n * 2u, sizeof *mods);
    BatchItem *items = (BatchItem *)calloc(n, sizeof *items);
    VkGraphicsPipelineCreateInfo *cis = (VkGraphicsPipelineCreateInfo *)calloc(n, sizeof *cis);
    VkPipeline *pipes = (VkPipeline *)calloc(n, sizeof *pipes);
    if (!mods || !items || !cis || !pipes) {
        free(mods); free(items); free(cis); free(pipes);
        if (out_failed) *out_failed = n;
        return 0;
    }

    uint32_t nmods = 0, nvalid = 0, nfail = 0;
    uint32_t dyn_lim = getenv("LARECOMP_NO_DYN_UBO") ? 0u : g_vk.props.limits.maxDescriptorSetUniformBuffersDynamic;
    if (dyn_lim > 64u) dyn_lim = 64u;

    for (uint32_t i = 0; i < n; i++) {
        const PipeManifestRec *rec = &recs[i];
        int v_mi = -1, f_mi = -1;
        for (uint32_t m = 0; m < nmods; m++) {
            if (mods[m].spv_h == rec->vs_spv_hash && mods[m].is_fs == 0) v_mi = (int)m;
            if (mods[m].spv_h == rec->fs_spv_hash && mods[m].is_fs == 1) f_mi = (int)m;
        }
        if (v_mi < 0) {
            size_t nv = 0;
            uint32_t *sv = vk_spirv_load_cached(rec->vs_spv_hash, &nv);
            if (sv && nv) {
                BatchMod *bm = &mods[nmods];
                bm->spv_h = rec->vs_spv_hash;
                bm->is_fs = 0;
                bm->nbinds = vk_reflect(sv, nv, bm->binds, MAX_BIND);
                bm->mod = vk_module(sv, nv);
                if (bm->mod) v_mi = (int)(nmods++);
            }
            free(sv);
        }
        if (v_mi >= 0 && f_mi < 0) {
            size_t nf = 0;
            uint32_t *sf = vk_spirv_load_cached(rec->fs_spv_hash, &nf);
            if (sf && nf) {
                BatchMod *bm = &mods[nmods];
                bm->spv_h = rec->fs_spv_hash;
                bm->is_fs = 1;
                bm->nbinds = vk_reflect(sf, nf, bm->binds, MAX_BIND);
                bm->mod = vk_module(sf, nf);
                if (bm->mod) f_mi = (int)(nmods++);
            }
            free(sf);
        }
        if (v_mi < 0 || f_mi < 0) { nfail++; continue; }

        BatchItem *it = &items[nvalid];
        it->rec_idx = i;
        memset(&it->k, 0, sizeof it->k);
        memcpy(&it->k.color, rec->baked, PW_BAKED_SIZE);
        PipeKey *k = &it->k;
        if (k->ncolor > 8u || k->samples == 0 || k->samples > 64u) { nfail++; continue; }

        VkBindingInfo binds[MAX_BIND];
        int nb = mods[v_mi].nbinds;
        if (nb > MAX_BIND) nb = MAX_BIND;
        memcpy(binds, mods[v_mi].binds, (size_t)nb * sizeof *binds);
        int fnb = mods[f_mi].nbinds;
        if (nb + fnb > MAX_BIND) fnb = MAX_BIND - nb;
        if (fnb > 0) {
            memcpy(binds + nb, mods[f_mi].binds, (size_t)fnb * sizeof *binds);
            nb += fnb;
        }
        uint32_t used = 0;
        for (int pass = 0; pass < 2; pass++)
            for (int bi_ = 0; bi_ < nb && used < dyn_lim; bi_++) {
                bool game = binds[bi_].binding >= 1 && binds[bi_].binding < 17;
                if (binds[bi_].type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || game != (pass == 0)) continue;
                binds[bi_].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                used++;
            }
        it->dsl[0] = vk_set_layout(binds, nb, 0, VK_SHADER_STAGE_VERTEX_BIT);
        it->dsl[1] = vk_set_layout(binds, nb, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        VkPipelineLayoutCreateInfo lci = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 2,
            .pSetLayouts = it->dsl,
        };
        if (vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &it->layout) != VK_SUCCESS) {
            if (it->dsl[0]) vkDestroyDescriptorSetLayout(g_vk.dev, it->dsl[0], NULL);
            if (it->dsl[1]) vkDestroyDescriptorSetLayout(g_vk.dev, it->dsl[1], NULL);
            it->dsl[0] = it->dsl[1] = VK_NULL_HANDLE;
            nfail++;
            continue;
        }

        it->stages[0] = (VkPipelineShaderStageCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = mods[v_mi].mod, .pName = "main"
        };
        it->stages[1] = (VkPipelineShaderStageCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = mods[f_mi].mod, .pName = "main"
        };
        it->vi = (VkPipelineVertexInputStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        it->dvi = (VkPipelineVertexInputDivisorStateCreateInfoEXT){.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT};
        if (!g_vk.dyn_vi) {
            uint32_t na = 0, nbd = 0, nd = 0;
            for (int a = 0; a < 32; a++)
                if (k->attr_mask & (1u << a))
                    it->va[na++] = (VkVertexInputAttributeDescription){(uint32_t)a, vb_slot(k->used_streams, k->attr_bind[a]), k->attr_fmt[a], k->attr_off[a]};
            for (uint32_t s = 0; s < 17; s++) {
                if (!(k->used_streams & (1u << s))) continue;
                bool inst = k->divisor[s] != 0;
                uint32_t slot = vb_slot(k->used_streams, s);
                it->vb[nbd++] = (VkVertexInputBindingDescription){slot, k->stride[s], inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
                if (inst && k->divisor[s] > 1 && g_vk.divisor)
                    it->vd[nd++] = (VkVertexInputBindingDivisorDescriptionEXT){slot, k->divisor[s]};
            }
            it->dvi.vertexBindingDivisorCount = nd;
            it->dvi.pVertexBindingDivisors = it->vd;
            it->vi.pNext = nd ? &it->dvi : NULL;
            it->vi.vertexBindingDescriptionCount = nbd;
            it->vi.pVertexBindingDescriptions = it->vb;
            it->vi.vertexAttributeDescriptionCount = na;
            it->vi.pVertexAttributeDescriptions = it->va;
        }
        it->ia = (VkPipelineInputAssemblyStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = topo_class_base(k->topo_class), .primitiveRestartEnable = k->prim_restart
        };
        it->vp = (VkPipelineViewportStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1
        };
        it->rs = (VkPipelineRasterizationStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = k->poly_fill ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE, .lineWidth = 1.0f,
            .depthClampEnable = k->depth_clamp, .depthBiasEnable = !g_vk.eds2
        };
        it->ms = (VkPipelineMultisampleStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = (VkSampleCountFlagBits)k->samples, .alphaToCoverageEnable = k->a2c
        };
        it->ds = (VkPipelineDepthStencilStateCreateInfo){.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        for (uint32_t c = 0; c < k->ncolor; c++) {
            it->cba[c].colorWriteMask = k->write_mask[c];
            if ((k->blend_on >> c) & 1u) {
                const uint8_t *b = k->blend[c];
                it->cba[c].blendEnable = VK_TRUE;
                it->cba[c].srcColorBlendFactor = blend_factor(b[1]);
                it->cba[c].dstColorBlendFactor = blend_factor(b[2]);
                it->cba[c].srcAlphaBlendFactor = blend_factor(b[3]);
                it->cba[c].dstAlphaBlendFactor = blend_factor(b[4]);
                it->cba[c].colorBlendOp = blend_op(b[5]);
                it->cba[c].alphaBlendOp = blend_op(b[6]);
            }
        }
        it->cb = (VkPipelineColorBlendStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = k->ncolor, .pAttachments = it->cba
        };
#ifdef VK_EXT_rasterization_order_attachment_access
        if (g_vk.classic_roaa && g_vk.roaa_color && vk_rp_subpass_is_roaa(k->rp_roaa_mode, k->rp_subpass))
            it->cb.flags |= VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;
#endif
        it->dy = (VkPipelineDynamicStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = NDYN, .pDynamicStates = DYN
        };
        if (g_vk.dyn_vi) {
            uint32_t ngdyn = NDYN;
            memcpy(it->gdyn, DYN, ngdyn * sizeof *it->gdyn);
            it->gdyn[ngdyn++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
            it->dy.dynamicStateCount = ngdyn;
            it->dy.pDynamicStates = it->gdyn;
        }
        if (k->fx.on) {
            const PipeFx *x = &k->fx;
            it->ia.topology = (VkPrimitiveTopology)x->topo;
            it->rs.cullMode = x->cull;
            it->rs.frontFace = (VkFrontFace)x->ff;
            it->ds.depthTestEnable = x->dt;
            it->ds.depthWriteEnable = x->dw;
            it->ds.depthCompareOp = (VkCompareOp)x->dop;
            it->ds.stencilTestEnable = x->sten;
            it->ds.front = (VkStencilOpState){(VkStencilOp)x->sop[0][0], (VkStencilOp)x->sop[0][1], (VkStencilOp)x->sop[0][2], (VkCompareOp)x->sop[0][3]};
            it->ds.back = (VkStencilOpState){(VkStencilOp)x->sop[1][0], (VkStencilOp)x->sop[1][1], (VkStencilOp)x->sop[1][2], (VkCompareOp)x->sop[1][3]};
        }
        it->ri = (VkPipelineRenderingCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount = k->ncolor, .pColorAttachmentFormats = k->color,
            .depthAttachmentFormat = k->depth, .stencilAttachmentFormat = k->stencil
        };
        VkGraphicsPipelineCreateInfo *pi = &cis[nvalid];
        *pi = (VkGraphicsPipelineCreateInfo){
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &it->ri,
            .stageCount = 2, .pStages = it->stages,
            .pVertexInputState = g_vk.dyn_vi ? NULL : &it->vi, .pInputAssemblyState = &it->ia,
            .pViewportState = &it->vp, .pRasterizationState = &it->rs, .pMultisampleState = &it->ms,
            .pDepthStencilState = &it->ds, .pColorBlendState = &it->cb, .pDynamicState = &it->dy,
            .layout = it->layout
        };
        if (!g_vk.dyn_render) {
            VkRenderPass crp = vk_rp_compat_ex2(k->ncolor, k->color, k->depth, k->stencil, it->ms.rasterizationSamples,
                                                k->rp_roaa_mode, true);
            if (!crp) {
                vkDestroyPipelineLayout(g_vk.dev, it->layout, NULL);
                vkDestroyDescriptorSetLayout(g_vk.dev, it->dsl[0], NULL);
                vkDestroyDescriptorSetLayout(g_vk.dev, it->dsl[1], NULL);
                it->layout = VK_NULL_HANDLE;
                it->dsl[0] = it->dsl[1] = VK_NULL_HANDLE;
                nfail++;
                continue;
            }
            pi->pNext = it->ri.pNext;
            pi->renderPass = crp;
            pi->subpass = k->rp_subpass;
        }
        nvalid++;
    }

    uint32_t built = 0;
    vk_compile_job = recs, vk_compile_rank = VK_COMPILE_AHEAD;  // (the preparation's own threads, some while the game is played)
    if (nvalid > 0) {
        VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, nvalid, cis, NULL, pipes);
        if (r == VK_SUCCESS) {
            for (uint32_t j = 0; j < nvalid; j++) {
                if (pipes[j] != VK_NULL_HANDLE) {
                    vkDestroyPipeline(g_vk.dev, pipes[j], NULL);
                    built++;
                    if (out_ok_mask) {
                        uint32_t ri = items[j].rec_idx;
                        out_ok_mask[ri >> 5] |= 1u << (ri & 31u);
                    }
                } else {
                    nfail++;
                }
            }
        } else {
            /* Fallback per-pipeline if a single item in the batch errored. */
            for (uint32_t j = 0; j < nvalid; j++) {
                if (pipes[j] != VK_NULL_HANDLE) {
                    vkDestroyPipeline(g_vk.dev, pipes[j], NULL);
                    built++;
                    if (out_ok_mask) {
                        uint32_t ri = items[j].rec_idx;
                        out_ok_mask[ri >> 5] |= 1u << (ri & 31u);
                    }
                } else {
                    VkPipeline one = VK_NULL_HANDLE;
                    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &cis[j], NULL, &one) == VK_SUCCESS &&
                        one != VK_NULL_HANDLE) {
                        vkDestroyPipeline(g_vk.dev, one, NULL);
                        built++;
                        if (out_ok_mask) {
                            uint32_t ri = items[j].rec_idx;
                            out_ok_mask[ri >> 5] |= 1u << (ri & 31u);
                        }
                    } else {
                        if (one != VK_NULL_HANDLE) vkDestroyPipeline(g_vk.dev, one, NULL);
                        nfail++;
                    }
                }
            }
        }
    }

    /* Immediately free all temporary layouts and shader modules to keep driver RSS flat. */
    for (uint32_t j = 0; j < nvalid; j++) {
        if (items[j].layout) vkDestroyPipelineLayout(g_vk.dev, items[j].layout, NULL);
        if (items[j].dsl[0]) vkDestroyDescriptorSetLayout(g_vk.dev, items[j].dsl[0], NULL);
        if (items[j].dsl[1]) vkDestroyDescriptorSetLayout(g_vk.dev, items[j].dsl[1], NULL);
    }
    for (uint32_t m = 0; m < nmods; m++) {
        if (mods[m].mod) vkDestroyShaderModule(g_vk.dev, mods[m].mod, NULL);
    }
    free(mods);
    free(items);
    free(cis);
    free(pipes);
    if (out_failed) *out_failed = nfail;
    return built;
}
#endif

// ================================================================== feedback snapshots (renderer.m resolve_feedback)
static NvnTexture *feedback_tex[4];
static VkImageView feedback_view[4];
static TexBackend *feedback_snap[4];  // (the snapshot copy itself: array views of it are made at binding)
static int nfeedback;
static int g_inplace_copy = -1;  // (those targets copied instead; -1: not decided yet this boot - vk_exec_reset)
static uint64_t g_cur_fs_hash;
static NvnTexture *snap_tex[8];
static bool snap_ok[8];
static bool snap_fb_dirty[8];
static const char *snap_why[8];
static const char *snap_reason = "?";
static void snapshots_invalidate(NvnTexture *t) {
    for (int i = 0; i < 8; i++)
        if ((!t || snap_tex[i] == t) && snap_ok[i]) { snap_ok[i] = false; snap_fb_dirty[i] = false; snap_why[i] = snap_reason; }
}
static void snapshots_invalidate_for(NvnTexture *t, const char *why) {
    snap_reason = why;
    snapshots_invalidate(t);
}
static void snapshots_mark_fb_dirty(NvnTexture *t) {
    for (int i = 0; i < 8; i++) if (snap_tex[i] == t && snap_ok[i]) snap_fb_dirty[i] = true;
}
static void snapshots_flush_fb_dirty(const char *why) {
    for (int i = 0; i < 8; i++)
        if (snap_fb_dirty[i]) { snap_fb_dirty[i] = false; if (snap_ok[i]) { snap_ok[i] = false; snap_why[i] = why; } }
}

typedef struct { NvnTexture *key; TexBackend copy; } Snap;
static Snap snaps[16];
static int nsnaps;

// A shader texture's handle: the bound texture's (64-bit handles from cbuf offset 0x20), or for a bindless access the
// 32-bit handle the shader reads from a constant buffer (translate.c: the cbuf load that defines the handle register)
static uint64_t shader_texture_handle(int stage, const ShaderTexture *st_) {
    if (st_->bindless) {
        const Range *u = st_->bindless_cbuf >= 3 && st_->bindless_cbuf < 21 ? &st.ubuf[stage][st_->bindless_cbuf - 3] : NULL;  // (cbuf_base 3)
        if (!u || !u->addr || (uint64_t)st_->bindless_offset + 4 > u->size) return 0;
        return *(const uint32_t *)(uintptr_t)(u->addr + st_->bindless_offset);
    }
    int slot = ((int)st_->handle_offset - 0x20) / 8;
    return (slot >= 0 && slot < 32) ? st.tex[stage][slot] : 0;
}

static NvnTexEntry *shader_texture_entry(int stage, ShaderTexture *st_) {
    uint64_t h = shader_texture_handle(stage, st_);
    uint32_t tic = h & 0xFFFFF;
    if (!h || !st.tpool || tic >= (uint32_t)st.tpool->count) return NULL;
    return &((NvnTexEntry *)st.tpool->entries)[tic];
}

// 2 unsigned, 1 signed integer, 0 other (matches textures.c vk_format_is_int())
static int vk_format_int_kind(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_B8G8R8_UINT:
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_B8G8R8A8_UINT: case VK_FORMAT_A8B8G8R8_UINT_PACK32:
    case VK_FORMAT_A2R10G10B10_UINT_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_S8_UINT:
        return 2;
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_B8G8R8_SINT:
    case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_B8G8R8A8_SINT: case VK_FORMAT_A8B8G8R8_SINT_PACK32:
    case VK_FORMAT_A2R10G10B10_SINT_PACK32: case VK_FORMAT_A2B10G10R10_SINT_PACK32:
    case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_SINT:
        return 1;
    default: return 0;
    }
}

static void tex_int_kinds(int stage, ShaderInfo *si, uint32_t *u, uint32_t *s) {
    *u = *s = 0;
    for (int i = 0; si && i < si->ntex && i < 32; i++) {
        ShaderTexture *t = &si->tex[i];
        if (t->shadow || t->is_image) continue;
        NvnTexEntry *e = shader_texture_entry(stage, t);
        if (!e || !e->tex) continue;
        TexBackend *b = e->tex->backend;
        uint32_t raw_fmt = (e->has_view && (e->view.setmask & 4)) ? e->view.format : e->tex->format;
        bool may_int = rt_kind(raw_fmt) != 0 || raw_fmt == 0x31 || (b && vk_format_int_kind(b->format) != 0);
        if (!may_int) continue;
        if (!b) b = vk_tex(e->tex, false);
        int k = b ? vk_format_int_kind(vk_view_format(e->tex, b, e->has_view ? &e->view : NULL))
                  : (raw_fmt == 0x31 ? 2 : rt_kind(raw_fmt));
        if (k == 2) *u |= 1u << i;
        else if (k == 1) *s |= 1u << i;
    }
}

// The 3D scene upscaled for this draw (scene_upscale): sampled instead of the scene texture, at its scale.
static struct { NvnTexture *t; TexBackend *img; VkImageView view; float sx, sy; } scene_up;

// That upscaled image seen through the game's own swizzle for the scene texture. BOTW's quick menu (weapons, shields)
// draws its 1280x720 copy of the world full-screen like a scene composite, through a view forcing alpha to one; the
// copy's alpha is 0, so the plain view drew it transparent - a black background.
static VkImageView scene_up_view(const NvnTexEntry *e) {
    const uint8_t *s = e->has_view && (e->view.setmask & 8) ? e->view.swizzle : e->tex->swizzle;
    uint8_t c[4];
    for (int i = 0; i < 4; i++) c[i] = s[i] <= 5 ? s[i] : (uint8_t)(2 + i);
    if (!(c[0] || c[1] || c[2] || c[3])) c[0] = 2, c[1] = 3, c[2] = 4, c[3] = 5;  // (never set: identity)
    if (vk_format_alpha_one(e->tex->format))
        for (int i = 0; i < 4; i++) if (c[i] == 5) c[i] = 1;
    if (c[0] == 2 && c[1] == 3 && c[2] == 4 && c[3] == 5) return scene_up.view;
    // NVN swizzle 0 zero, 1 one, 2..5 r,g,b,a == VkComponentSwizzle - 1
    VkComponentMapping sw = {(VkComponentSwizzle)(c[0] + 1), (VkComponentSwizzle)(c[1] + 1), (VkComponentSwizzle)(c[2] + 1),
                             (VkComponentSwizzle)(c[3] + 1)};
    return vk_image_view(scene_up.img, VK_IMAGE_VIEW_TYPE_2D, scene_up.img->format, 0, 1, 0, 1, sw, VK_IMAGE_ASPECT_COLOR_BIT);
}
static void scene_upscale(Prog *pr, CmdRec *r);

static NvnTexture *shader_texture_object(int stage, ShaderTexture *st_) {
    NvnTexEntry *e = shader_texture_entry(stage, st_);
    return e ? e->tex : NULL;
}

static bool view_overlaps_rt(const NvnTexEntry *e, const NvnTextureView *rv, bool has_rv) {
    uint32_t r_lv = has_rv && (rv->setmask & 1) ? rv->base_level : 0;
    uint32_t r_ly = has_rv && (rv->setmask & 2) ? rv->min_layer : 0;
    if (r_lv != 0 || r_ly != 0) return false;
    uint32_t lv0 = e->has_view && (e->view.setmask & 1) ? e->view.base_level : 0;
    uint32_t nlv = e->has_view && (e->view.setmask & 1) && e->view.num_levels ? e->view.num_levels : (e->tex->levels > lv0 ? e->tex->levels - lv0 : 1);
    uint32_t ly0 = e->has_view && (e->view.setmask & 2) ? e->view.min_layer : 0;
    uint32_t nly = e->has_view && (e->view.setmask & 2) && e->view.num_layers ? e->view.num_layers : 1;
    return r_lv >= lv0 && r_lv < lv0 + nlv && r_ly >= ly0 && r_ly < ly0 + nly;
}

static bool is_attachment_entry(const NvnTexEntry *e) {
    if (!e || !e->tex) return false;
    {   // LARECOMP_FEEDBACK_ANY_LAYER=1 (test): an array / mipmapped target sampled at any of its layers or levels
        static int any = -1;
        if (any < 0) any = getenv("LARECOMP_FEEDBACK_ANY_LAYER") != NULL;
        if (any && (e->tex->layout.layers > 1 || e->tex->levels > 1))
            for (int i = 0; i < st.rt.ncolor; i++) if (e->tex == st.rt.color[i]) return true;
    }
    if (e->tex == st.rt.depth && view_overlaps_rt(e, &st.rt.dview, st.rt.has_dview != 0)) return true;
    for (int i = 0; i < st.rt.ncolor; i++)
        if (e->tex == st.rt.color[i] && view_overlaps_rt(e, &st.rt.cview[i], st.rt.has_cview[i] != 0)) return true;
    return false;
}

#ifdef __ANDROID__
// RADV on Xclipse can use color compression for these copies when the destination is attachment-capable.
// The copy, its format and its barriers stay unchanged. LARECOMP_VK_SNAPSHOT_COLOR=0: off.
static bool snapshot_color_usage(const VkImageCreateInfo *ci, VkImageAspectFlags aspect) {
    extern bool vk_driver_is_radv(void);
    const char *e = getenv("LARECOMP_VK_SNAPSHOT_COLOR");
    if ((e && !atoi(e)) || g_vk.props.vendorID != 0x144D || aspect != VK_IMAGE_ASPECT_COLOR_BIT || ci->samples != VK_SAMPLE_COUNT_1_BIT ||
        ci->mipLevels != 1 || ci->arrayLayers != 1 || (uint64_t)ci->extent.width * ci->extent.height <= 512 * 512 ||
        !vk_driver_is_radv()) return false;
    switch (ci->format) {
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_B10G11R11_UFLOAT_PACK32: break;
        default: return false;
    }
    VkImageFormatProperties p;
    return vkGetPhysicalDeviceImageFormatProperties(g_vk.phys, ci->format, ci->imageType, ci->tiling,
               ci->usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, ci->flags, &p) == VK_SUCCESS &&
           (p.sampleCounts & ci->samples) && ci->extent.width <= p.maxExtent.width && ci->extent.height <= p.maxExtent.height;
}
#endif

static TexBackend *snapshot_image(NvnTexture *t, TexBackend *src) {
    Snap *s = NULL;
    for (int i = 0; i < nsnaps; i++) if (snaps[i].key == t) s = &snaps[i];
    if (!s) {
        for (int i = 0; i < nsnaps; i++) if (!snaps[i].key) { s = &snaps[i]; break; }
        if (!s) {
            if (nsnaps == 16) { static int rr; s = &snaps[rr++ & 15]; } else s = &snaps[nsnaps++];
        }
        s->key = t;
    }
    TexBackend *d = &s->copy;
    // Every layer and level of a 2D / array texture. BOTW's terrain builds its height array (1024x1024x8 R16, 4 levels)
    // by sampling the array while it renders into it: each layer from the previous one (fs 91fe757c), each level from
    // the level above (fs 35da1c5a), both through a sampler2DArray. A one-layer copy can't be bound there - those
    // reads got an empty dummy, layers 3-7 and the mips stayed zero, and that ground was drawn flat and low
    // (forests floating below the plateau, Link sunk into the grass).
    uint32_t nl = src->depth > 1 ? 1 : (src->layers ? src->layers : 1), nm = src->levels ? src->levels : 1;
#ifdef __ANDROID__
    uint8_t src_bc_astc = src->bc_astc_mode;
#endif
    if (d->image && (d->width != src->width || d->height != src->height || d->format != src->format || d->layers != nl ||
                     d->levels != nm ||
#ifdef __ANDROID__
                     d->bc_astc_mode != src_bc_astc ||
#endif
                     false)) {
        vk_views_forget(d);  // (resolution change)
        vk_defer_image(d->image, d->mem);
        d->image = VK_NULL_HANDLE;
        d->mem = VK_NULL_HANDLE;
    }
    if (!d->image) {
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = src->format,
                                .extent = {src->width, src->height, 1}, .mipLevels = nm, .arrayLayers = nl,
                                .samples = (VkSampleCountFlagBits)src->samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
#ifdef __ANDROID__
        if (src->depth <= 1 && snapshot_color_usage(&ci, src->aspect)) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
#endif
        VkResult result = vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL);
        if (ci.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) {
            if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY ||
                result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
                LOG("[vk] feedback copy: retrying without color attachment usage (%d)\n", result);
                ci.usage &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                result = vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL);
            } else if (result == VK_SUCCESS) {
                LOG("[vk] feedback copy: color attachment usage %ux%u fmt %d\n", src->width, src->height, src->format);
            }
        }
        VK_CHECK(result);
        d->format = src->format; d->width = src->width; d->height = src->height; d->depth = 1; d->layers = nl; d->levels = nm;
        d->samples = src->samples; d->aspect = src->aspect; d->base_type = nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
#ifdef __ANDROID__
        d->bc_astc_mode = src_bc_astc;
#endif
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

// (debug frames) a depth image's depth values as a greyscale PGM, stretched over its own min..max
static void debug_save_depth(TexBackend *b, const char *path) {
    if (!b || !b->image || !(b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ||
        (b->format != VK_FORMAT_D32_SFLOAT_S8_UINT && b->format != VK_FORMAT_D32_SFLOAT)) return;
#ifdef __ANDROID__
    vk_mali_rp_flush_clears_for(b->image);
#endif
    uint64_t n = (uint64_t)b->width * b->height;
    VkSpan out = vk_readback(n * 4);
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                           .imageExtent = {b->width, b->height, 1}};
    vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    vk_readback_ready((uint64_t)n * 4);
    const float *d = out.ptr;
    float lo = 1e30f, hi = -1e30f;
    for (uint64_t i = 0; i < n; i++) { if (d[i] < lo) lo = d[i]; if (d[i] > hi) hi = d[i]; }
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5 %u %u 255\n", b->width, b->height);
    for (uint64_t i = 0; i < n; i++) fputc(hi > lo ? (int)((d[i] - lo) / (hi - lo) * 255.0f) : 0, f);
    fclose(f);
    LOG("[vk] saved %s (%ux%u depth %.6f..%.6f)\n", path, b->width, b->height, lo, hi);
}

// (debug) LARECOMP_COPY_TRACE=<frame>: draws' attachments / sampled textures, copies and snapshots of that frame ("[ct]")
static bool ct_on(void) {
    static const char *e = (const char *)1;
    if (e == (const char *)1) e = getenv("LARECOMP_COPY_TRACE");
    if (!e) return false;
    static uint64_t memo_f = ~0ull;
    static bool memo;
    uint64_t f = renderer_present_count();
    if (f == memo_f) return memo;
    memo_f = f;
    memo = false;
    for (const char *p = e; *p;) {
        if ((uint64_t)strtoll(p, (char **)&p, 10) == f) { memo = true; break; }
        if (*p == ',') p++; else break;
    }
    if (memo) LOG("[ct] ===== frame %llu\n", (unsigned long long)f);
    return memo;
}
static void ct_draw(Prog *pr, const char *what) {
    LOG("[ct] %s fs %016llx rt", what, (unsigned long long)g_cur_fs_hash);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) LOG(" c%d=%p/%#x", i, (void *)st.rt.color[i], st.rt.color[i]->format);
    if (st.rt.depth) LOG(" d=%p/%#x%s", (void *)st.rt.depth, st.rt.depth->format, st.ds[0] && st.ds[1] ? "W" : "");
    LOG(" cm %08x vp %.0f %.0f %.0f %.0f sc %d %d %d %d | tex", st.channel_mask, st.viewport[0][0], st.viewport[0][1], st.viewport[0][2],
        st.viewport[0][3], st.scissor[0][0], st.scissor[0][1], st.scissor[0][2], st.scissor[0][3]);
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    for (int sg = 0; sg < 2; sg++)
        for (int i = 0; i < (infos[sg] ? infos[sg]->ntex : 0); i++) {
            NvnTexture *t = shader_texture_object(sg, &infos[sg]->tex[i]);
            if (t) LOG(" %s%p/%#x", sg ? "" : "v:", (void *)t, t->format);
        }
    LOG("\n");
}

// ================================================================== copy elision (depth copies)
// The game copies its main depth buffer whole, every frame, into textures that are then only sampled while the
// source keeps its depth (the water / transparency depth input), or that get their depth cleared right away
// (stencil kept). At 3x internal resolution each such copy is ~0.15 ms of pure bandwidth. Instead of copying, the
// destination becomes an alias: sampling it (and copying from it) reads the source's image. The alias ends before
// anything changes either side:
//   - the source is about to be overwritten whole (both aspects cleared): the two images swap - the destination
//     keeps the contents without a copy, the source is cleared in the destination's old image;
//   - the destination is about to be overwritten in some aspects (its depth cleared): only the other aspects are
//     copied (stencil, a quarter of the bytes);
//   - anything else (a draw writing depth / stencil, a partial clear, a copy or upload into either, the
//     destination bound as an attachment, a texture freed or reallocated): the real copy is made first.
// Only same-size, same-format, single-level, single-sample depth/stencil images, whole-image copies.
// LARECOMP_VK_COPY_OPT=0: always copy (the old behaviour).
typedef struct { NvnTexture *src, *dst; VkImage simg, dimg; } CopyAlias;
extern uint32_t vk_view_gen;
static CopyAlias aliases[8];
static uint64_t stat_alias_made, stat_alias_renamed, stat_alias_partial, stat_alias_copied;

static int copy_opt(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("LARECOMP_VK_COPY_OPT"); on = e && *e ? atoi(e) : 1; }
    return on;
}

// still valid: both textures keep the images the alias was made with (a resolution change reallocates them)
static bool alias_valid(const CopyAlias *a) {
    const TexBackend *s = a->src->backend, *d = a->dst->backend;
    return s && d && s->image == a->simg && d->image == a->dimg;
}

static void alias_drop(int i) {
    aliases[i] = aliases[--naliases];
    vk_view_gen++;  // (exec.c's per-frame view memo: the destination's views change)
}

// the real copy of the aspects asked for, into the destination's own image
static void alias_copy(CopyAlias *a, VkImageAspectFlags aspects, const char *why) {
    TexBackend *s = a->src->backend, *d = a->dst->backend;
    aspects &= d->aspect;
    if (!aspects) return;
#ifdef __ANDROID__
    vk_mali_rp_flush_clears_for(s->image);
    vk_mali_rp_flush_clears_for(d->image);
#endif
    vk_end_pass();
    st.rt_dirty = true;
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    gp_mark(cb, "copy texture (deferred, %s%s) %ux%u", why, aspects == d->aspect ? "" : ", stencil only", a->dst->width, a->dst->height);
    VkImageCopy c = {.srcSubresource = {aspects, 0, 0, 1}, .dstSubresource = {aspects, 0, 0, 1}, .extent = {d->width, d->height, 1}};
    vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    if (aspects == d->aspect) stat_alias_copied++; else stat_alias_partial++;
    if (ct_on()) LOG("[ct] alias copy %p -> %p aspects %#x (%s)\n", (void *)a->src, (void *)a->dst, aspects, why);
}

// t is about to be written; full: the aspects of it the write overwrites whole (0: unknown / partial)
static void alias_before_write(NvnTexture *t, VkImageAspectFlags full, const char *why) {
    if (!naliases || !t) return;
    for (int i = naliases - 1; i >= 0; i--) {
        CopyAlias *a = &aliases[i];
        if (!alias_valid(a)) { alias_drop(i); continue; }
        if (a->dst != t) continue;
        // (LARECOMP_VK_COPY_OPT=2: all aspects even then - for comparing the stencil-only copy's cost)
        alias_copy(a, ((TexBackend *)t->backend)->aspect & (copy_opt() == 2 ? ~0u : ~full), why);
        alias_drop(i);
    }
    NvnTexture *heir = NULL;  // t overwritten whole: one destination can take its image instead of a copy
    if (t->backend && (((TexBackend *)t->backend)->aspect & ~full) == 0)
        for (int i = 0; i < naliases && !heir; i++) if (aliases[i].src == t) heir = aliases[i].dst;
    for (int i = naliases - 1; i >= 0; i--) {
        CopyAlias *a = &aliases[i];
        if (a->src != t || a->dst == heir) continue;
        alias_copy(a, ((TexBackend *)a->dst->backend)->aspect, why);
        alias_drop(i);
    }
    int rename = -1;
    for (int i = 0; i < naliases; i++) if (heir && aliases[i].src == t && aliases[i].dst == heir) rename = i;
    if (rename >= 0) {
        CopyAlias *a = &aliases[rename];
        TexBackend *s = a->src->backend, *d = a->dst->backend;
#ifdef __ANDROID__
        vk_mali_rp_flush_clears_for(s->image);
        vk_mali_rp_flush_clears_for(d->image);
#endif
        vk_end_pass();
        st.rt_dirty = true;
        VkImage im = s->image; s->image = d->image; d->image = im;
        VmaAllocation m = s->mem; s->mem = d->mem; d->mem = m;
        vk_views_forget(s);
        vk_views_forget(d);
        stat_alias_renamed++;
        if (ct_on()) LOG("[ct] alias rename %p -> %p (%s)\n", (void *)a->src, (void *)a->dst, why);
        alias_drop(rename);
    }
}

// the texture whose image holds t's contents (t itself unless it is an alias)
static NvnTexture *alias_read(NvnTexture *t) {
    for (int i = 0; i < naliases; i++)
        if (aliases[i].dst == t) {
            if (alias_valid(&aliases[i])) return aliases[i].src;
            alias_drop(i);
            return t;
        }
    return t;
}

// copy_texture: a whole-image copy that can be an alias instead (true: done)
static bool alias_make(NvnTexture *src, NvnTexture *dst, TexBackend *s, TexBackend *d) {
    if (!copy_opt() || src == dst) return false;
    if (!(s->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) return false;
    if (s->format != d->format || s->width != d->width || s->height != d->height || s->aspect != d->aspect || s->levels != 1 ||
        d->levels != 1 || s->layers != 1 || d->layers != 1 || s->depth != 1 || d->depth != 1 || s->samples != 1 || d->samples != 1 ||
        s->base_type != d->base_type || s->presented || d->presented || !s->image || !d->image || !s->gpu_owned || !d->gpu_owned)
        return false;
    // the destination's previous contents (or alias) are replaced whole; a destination that is itself the source of
    // aliases gets those resolved first
    alias_before_write(dst, d->aspect, "copy dst");
    src = alias_read(src);  // (a copy of an alias: of its source)
    s = src->backend;
    if (src == dst) return true;  // (copied back onto itself)
    if (naliases == (int)(sizeof aliases / sizeof aliases[0])) return false;
    aliases[naliases++] = (CopyAlias){src, dst, s->image, d->image};
    vk_view_gen++;
    stat_alias_made++;
    return true;
}

// textures.c: t is being freed - an alias source hands its contents over first, and feedback caches forget dead pointers
void vk_alias_texture_destroyed(NvnTexture *t) {
    if (naliases) alias_before_write(t, 0, "freed");
    for (int i = 0; i < 8; i++)
        if (snap_tex[i] == t) { snap_tex[i] = NULL; snap_ok[i] = false; snap_fb_dirty[i] = false; }
    for (int i = 0; i < nsnaps; i++) if (snaps[i].key == t) snaps[i].key = NULL;
    for (int i = 0; i < ninplace; i++) if (inplace_tex[i] == t) inplace_tex[i] = NULL;
}
void vk_alias_reset(void) {
    naliases = 0;
    ninplace = 0;
    for (int i = 0; i < 8; i++) { snap_tex[i] = NULL; snap_ok[i] = false; snap_fb_dirty[i] = false; }
    for (int i = 0; i < nsnaps; i++) snaps[i].key = NULL;
}  // (reboot: every texture goes)

// (renderer_stats, once per stats interval) copies made aliases / renamed / partly or fully copied later
void vk_alias_stats(void) {
    static int n;
    if (!stat_alias_made || (n++ > 5 && n % 30)) return;
    LOG("[vk] copy alias: %llu made, %llu renamed, %llu stencil-only, %llu copied later (live %d)\n",
        (unsigned long long)stat_alias_made, (unsigned long long)stat_alias_renamed, (unsigned long long)stat_alias_partial,
        (unsigned long long)stat_alias_copied, naliases);
    stat_alias_made = stat_alias_renamed = stat_alias_partial = stat_alias_copied = 0;
}

// draws: attachments written (or a destination bound at all) end the aliases involved
static void alias_draw_check(void) {
    if (!naliases) return;
    for (int i = 0; i < st.rt.ncolor; i++)
        if (st.rt.color[i]) alias_before_write(st.rt.color[i], 0, "color target");
    NvnTexture *d = st.rt.depth;
    if (!d) return;
    bool writes = (st.ds[0] && st.ds[1]) || (st.ds[3] && ((st.stencil_mask[0] | st.stencil_mask[1]) & 0xFF));
    bool is_dst = false;
    for (int i = 0; i < naliases; i++) is_dst |= aliases[i].dst == d;
    if (writes || is_dst) alias_before_write(d, 0, writes ? "depth write" : "dst bound");
}

// The attachments a draw writes: bit i color target i (its shader outputs it and its channel mask lets it through),
// bit 8 depth / stencil.
static uint32_t draw_writes(const Prog *pr) {
    uint32_t w = 0;
    for (int i = 0; i < st.rt.ncolor; i++)
        if (st.rt.color[i] && ((pr->fs_out_mask >> (i * 4)) & 0xF) && ((st.channel_mask >> (i * 4)) & 0xF)) w |= 1u << i;
    if (st.rt.depth && ((st.ds[0] && st.ds[1]) || (st.ds[3] && ((st.stencil_mask[0] | st.stencil_mask[1]) & 0xFF)))) w |= 1u << 8;
    return w;
}

// LARECOMP_FEEDBACK_SNAP_LARGE=1 (off by default): a large depth-writing draw (>= 256 vertices/indices) that samples a
// color target it also writes reads a fresh snapshot copy instead of sampling in place (up to 8/frame). It was the Turnip
// default in 0.8.1 and 0.8.2, brought from the TOTK port for that game's dark shrine floor blocks; here no such defect is
// known, and its 24 copies a frame (8 draws, up to 3 targets each) are the first suspect for the frames lost since (#805).
static uint32_t fb_draw_count;
static Prog *fetch_base;  // (the normal program of the variant this draw was given: draw_ falls back if the new pass lacks a view)
static void resolve_feedback(Prog **ppr, uint32_t draw_written) {
    Prog *pr = *ppr;
    nfeedback = 0;
    ninplace = 0;
    fetch_base = NULL;
    inplace_att_due = false;
    uint64_t fa_mask = 0;  // (the fragment textures - bit per slot - the variant reads as input attachments)
    static int snap_large = -1;
    if (snap_large < 0) {
        const char *e = getenv("LARECOMP_FEEDBACK_SNAP_LARGE");
        snap_large = e && atoi(e) != 0;
        if (snap_large) LOG("[vk] large depth-writing draws that sample their own colour targets read copies (LARECOMP_FEEDBACK_SNAP_LARGE)\n");
    }
    static uint64_t large_frame;
    static int large_draws;
    if (snap_large && renderer_present_count() != large_frame) large_frame = renderer_present_count(), large_draws = 0;
    bool large = snap_large && fb_draw_count >= 256 && st.rt.depth && st.ds[0] && st.ds[1] && large_draws < 8;
    bool large_taken = false;
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_NO_FEEDBACK") != NULL;
    if (off) return;
    static int always = -1;
    if (always < 0) always = getenv("LARECOMP_FEEDBACK_ALWAYS") != NULL;
    uint32_t written = draw_written | (in_pass && !st.rt_dirty ? pass_written : 0);
    ShaderInfo *infos[2] = {pr->vi, pr->fi};
    // LARECOMP_FEEDBACK_INPUT_ATT: where the loop below would end the pass for a colour target this pass wrote, a
    // fragment shader that reads it at its own pixel gets its input-attachment variant after a BY_REGION barrier.
    if (!always && g_inplace_copy == 0 && in_pass && !st.rt_dirty && !pr->fetch_n && vk_feedback_input_att() &&
        AB("copy") != 1 && AB("fbnobreak") != 1 && AB("inatt") != 0) {
        uint8_t fa_slot[4], fa_att[4];
        int fa_n = 0;
        bool fa_ok = true;
        for (int sg = 0; sg < 2 && fa_ok; sg++)
            for (int i = 0; i < infos[sg]->ntex && fa_ok; i++) {
                NvnTexEntry *e = shader_texture_entry(sg, &infos[sg]->tex[i]);
                if (!is_attachment_entry(e)) continue;
                NvnTexture *t = e->tex;
                uint32_t bit = 0;
                if (t == st.rt.depth) bit |= 1u << 8;
                for (int k = 0; k < st.rt.ncolor; k++) if (st.rt.color[k] == t) bit |= 1u << k;
                if (!bit || !(pass_written & bit)) continue;
                const ShaderTexture *tx = &infos[sg]->tex[i];
                int k = __builtin_ctz(bit);
                const char *why = (bit & (1u << 8)) ? "depth" : sg != 1 ? "vertex stage" : (bit & (bit - 1)) ? "several targets" :
                                  fa_n == 4 ? "more than 4" : tx->type != TEXTYPE_2D || tx->shadow || tx->is_array || tx->is_image ? "not a plain 2D texture" :
                                  !pass_cview_vk[k] ? "target not in the pass" :
                                  (large && (draw_written & bit)) ? "SNAP_LARGE" : i >= 64 ? "slot" : NULL;
                if (why) {
                    fa_ok = false;
                    static uint64_t told[16];
                    static int ntold;
                    bool seen = false;
                    for (int q = 0; q < ntold; q++) seen |= told[q] == g_cur_fs_hash;
                    if (!seen && ntold < 16) {
                        told[ntold++] = g_cur_fs_hash;
                        LOG("[vk] fs %016llx: no input attachment variant (slot %d of %s %d: %s) - the pass ends\n",
                            (unsigned long long)g_cur_fs_hash, i, sg ? "fragment" : "vertex", k, why);
                    }
                    continue;
                }
                fa_slot[fa_n] = (uint8_t)i, fa_att[fa_n] = (uint8_t)k, fa_n++;
            }
        if (fa_ok && fa_n > 0) {
            Prog *v = get_program_fetch(pr, fa_slot, fa_att, fa_n);
            if (v && atomic_load_explicit(&v->state, memory_order_acquire) == 1) {
                for (int k = 0; k < fa_n; k++) fa_mask |= 1ull << fa_slot[k];
                fetch_base = pr;
                *ppr = v;
            }
        }
    }
    for (int sg = 0; sg < 2; sg++)
        for (int i = 0; i < infos[sg]->ntex; i++) {
            if (g_vk.classic_roaa && sg == 1 && pr->fkey.local_read_slot[0] &&
                vk_local_read_slot_att(pr->fkey.local_read_slot, pr->fkey.local_read_att, i) >= 0) continue;
            NvnTexEntry *e = shader_texture_entry(sg, &infos[sg]->tex[i]);
            if (!is_attachment_entry(e)) continue;
            NvnTexture *t = e->tex;
            bool fresh = false;
            if (!always) {
                uint32_t bit = 0;
                if (t == st.rt.depth) bit |= 1u << 8;
                for (int k = 0; k < st.rt.ncolor; k++) if (st.rt.color[k] == t) bit |= 1u << k;
                if (bit && !(written & bit)) {
                    stat_feedback_reads++;
                    if (g_debug_frame && t == st.rt.depth) {  // (debug frames: the depth sampled in place, as it is now)
                        static int nd;
                        char path[128];
                        snprintf(path, sizeof path, "build/fbdepth_%03d_inplace.pgm", nd++);
                        vk_end_pass();
                        debug_save_depth(vk_tex(t, true), path);
                    }
                    continue;
                }
                // A color target the draw writes, sampled in place too (LARECOMP_FEEDBACK_COPY=1: copied, as before).
                // BOTW's terrain decals (fs f984e489, in the G-buffer pass) read and write two of its targets, a
                // barrier every one or two: 32 pairs of 1280x720 copies a frame on the Great Plateau, 11 of its 40 ms
                // of GPU. In place, where a copy was made the pass ends instead, if it wrote the target - begin_pass's
                // barrier makes those writes visible, as the copy had them - and the draws that would have shared the
                // copy (until a barrier, a change of targets or a write by a draw not reading it: the snapshot
                // bookkeeping) share that pass. Those passes of a few draws run in system memory on Turnip (~0.02 ms).
                // Only the writes before the game's last barrier (NVN's rule) left the ground dark: its draws don't
                // fence every write they then read. Sampling a target the pass writes is a feedback loop Vulkan leaves
                // undefined (without VK_EXT_attachment_feedback_loop_layout): Automatic is on for Adreno 8xx Turnip and
                // for ARM's Mali driver (#549: a Mali-G615 r44p1 drew it right, 27.6 -> 29.7 fps and 25% -> 88% of the
                // time at 30, the copies gone; TOTKRecompAndroid's G720 likewise), off elsewhere; settings.h
                // inplace_reads On / Off over it, LARECOMP_FEEDBACK_INPLACE=1 / 0 too; LARECOMP_FEEDBACK_COPY=1 forces
                // copies on any driver.
                if (g_inplace_copy < 0) {
                    const char *fi_raw = getenv("LARECOMP_FEEDBACK_INPLACE");
                    const char *fi = (fi_raw && *fi_raw) ? fi_raw : NULL;
                    bool inplace = fi ? atoi(fi) != 0 : false;
                    bool fb_copy = getenv("LARECOMP_FEEDBACK_COPY") != NULL;
                    const char *why = fb_copy ? "LARECOMP_FEEDBACK_COPY" : fi ? "LARECOMP_FEEDBACK_INPLACE" : "automatic";
#ifdef __ANDROID__
                    extern bool vk_driver_is_turnip(void);
                    extern bool vk_driver_is_mali(void);
                    extern bool vk_turnip_path_on(int setting);
                    int ir_set = g_settings.inplace_reads;
                    if (!fi) {
                        bool mali_on = vk_driver_is_mali() && ir_set != 0;  // (Automatic or On: #549)
                        inplace = (vk_driver_is_turnip() && vk_turnip_path_on(ir_set)) || mali_on;
                        if (!fb_copy)
                            why = ir_set < 0 ? "automatic" : "settings";
                    }
#endif
                    g_inplace_copy = fb_copy || !inplace;
                    LOG("[vk] targets a draw writes, sampled by it: %s (%s)\n", g_inplace_copy ? "copies" : "in place", why);
                }
                extern int vk_ab(const char *what);
                if (!g_inplace_copy && large && bit && bit < 1u << 8 && (draw_written & bit)) fresh = true;
                if (!g_inplace_copy && !fresh && bit && bit < 1u << 8 && AB("copy") != 1) {
                    TexBackend *b0 = t->backend;
                    if (!b0 || !b0->gpu_owned) {
                        for (int k = 0; k < nsnaps; k++) if (snaps[k].key == t) snaps[k].key = NULL;
                        snapshots_invalidate_for(t, "unowned");
                    }
                    int si = -1;
                    for (int k = 0; k < 8; k++) if (snap_tex[k] == t) si = k;
                    if (sg == 1 && ((fa_mask >> i) & 1)) inplace_att_due = true;
                    else if (in_pass && !st.rt_dirty && (pass_written & bit) && (pass_att_used & bit) && si >= 0 && snap_ok[si] &&
                             AB("fbnobreak") != 1)
                        st.rt_dirty = true, stat_inplace_breaks++, prof_dirty[0]++;
                    if (si < 0 || !snap_ok[si]) {
                        if (in_pass && !st.rt_dirty && (pass_written & bit) && AB("fbnobreak") != 1) {
                            if (sg == 1 && ((fa_mask >> i) & 1)) inplace_att_due = true;
                            else if (AB("fbbar") == 1) inplace_bar_due = true;
                            else {
                                st.rt_dirty = true, stat_inplace_breaks++, prof_dirty[0]++;
                            }
                        }
                        if (si < 0) { static int rr; si = rr++ & 7; snap_tex[si] = t; }
                        snap_ok[si] = true;
                        snap_fb_dirty[si] = false;
                    }
                    if (ninplace < 4) inplace_tex[ninplace++] = t;
                    stat_feedback_reads++;
                    continue;
                }
            }
            bool have = false;
            for (int k = 0; k < nfeedback; k++) have |= feedback_tex[k] == t;
            if (have || nfeedback == 4) continue;
            if (fresh) large_taken = true;
            static int nosnap = -1;
            if (nosnap < 0) nosnap = getenv("LARECOMP_NO_SNAPSHOT_REUSE") != NULL;
            int si = -1;
            for (int k = 0; k < 8; k++) if (snap_tex[k] == t) si = k;
            TexBackend *b0 = t->backend;
            bool was_unowned = !b0 || !b0->gpu_owned;
            TexBackend *src = vk_tex(t, true);
            if (was_unowned) {
                bool uploaded_sync = false;
                for (int k = 0; k < st.rt.ncolor; k++) {
                    if (st.rt.color[k] != t) continue;
                    uint32_t lv = st.rt.has_cview[k] && (st.rt.cview[k].setmask & 1) ? st.rt.cview[k].base_level : 0;
                    if (!lv && wb_eligible(t, src, 0)) {
                        uploaded_sync = vk_tex_upload_for_load(t);
                        break;
                    }
                }
                for (int k = 0; k < nsnaps; k++) if (snaps[k].key == t) snaps[k].key = NULL;
                snapshots_invalidate_for(t, uploaded_sync ? "cpu-upload" : "unowned");
            }
            Snap *existing = NULL;
            for (int k = 0; k < nsnaps; k++) if (snaps[k].key == t && snaps[k].copy.image) existing = &snaps[k];
            VkImageAspectFlags sa = src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : src->aspect;
            static const VkComponentMapping id = {0};
            if (!nosnap && !fresh && si >= 0 && snap_ok[si] && existing) {
                feedback_tex[nfeedback] = t;
                feedback_snap[nfeedback] = &existing->copy;
                feedback_view[nfeedback++] = vk_image_view(&existing->copy, VK_IMAGE_VIEW_TYPE_2D, src->format, 0, 1, 0, 1, id, sa);
                continue;
            }
            stat_feedback_copies++;
            if (ct_on()) LOG("[ct] snapshot %p %ux%u (was %s, si %d)\n", (void *)t, src->width, src->height, si >= 0 ? snap_why[si] : "new", si);
            vk_end_pass();
            TexBackend *dst = snapshot_image(t, src);
            VkCommandBuffer cb = vk_cmd();
            vk_full_barrier(cb);
            gp_mark(cb, "feedback snapshot %ux%u fmt %d", src->width, src->height, src->format);
            for (uint32_t lv = 0; lv < dst->levels; lv++) {
                uint32_t w = src->width >> lv, h = src->height >> lv;
                VkImageCopy rg = {.srcSubresource = {src->aspect, lv, 0, dst->layers}, .dstSubresource = {src->aspect, lv, 0, dst->layers},
                                  .extent = {w ? w : 1, h ? h : 1, 1}};
                vkCmdCopyImage(cb, src->image, VK_IMAGE_LAYOUT_GENERAL, dst->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
            }
            if (g_debug_frame && (src->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
                static int nd;
                char path[128];
                snprintf(path, sizeof path, "build/fbdepth_%03d_src.pgm", nd);
                debug_save_depth(src, path);
                snprintf(path, sizeof path, "build/fbdepth_%03d_snap.pgm", nd++);
                debug_save_depth(dst, path);
                cb = vk_cmd();
            }
            feedback_tex[nfeedback] = t;
            feedback_snap[nfeedback] = dst;
            feedback_view[nfeedback++] = vk_image_view(dst, VK_IMAGE_VIEW_TYPE_2D, src->format, 0, 1, 0, 1, id, sa);
            if (!fresh) {
                if (si < 0) { static int rr; si = rr++ & 7; snap_tex[si] = t; }
                snap_ok[si] = true;
                snap_fb_dirty[si] = false;
            }
            if (in_pass && !st.rt_dirty) prof_dirty[1]++;
            st.rt_dirty = true;
        }
    if (large_taken) large_draws++;
}

// ================================================================== resource binding
static VkDescriptorBufferInfo ubo_span(VkSpan s, uint64_t size) {
    uint64_t max = g_vk.props.limits.maxUniformBufferRange;
    return (VkDescriptorBufferInfo){s.buf, s.off, size > max ? max : size};
}

#ifdef __ANDROID__
// Constant buffers read in place (LARECOMP_UBO_DIRECT=1): with the guest heap placed in GPU memory (vk_heap_place) a
// constant buffer there can be bound as it is, at its offset in the heap buffer, instead of copied for every draw
// (~3 ms of a 60 fps frame in BOTW 1.8.2's world, ~8000 copies). Not the ones the game rewrites inside a command list
// (nvnCommandBufferUpdateUniformBuffer, about one per draw: a draw before the update must not see it, which only a
// copy keeps): their 256-byte blocks are marked when the update is recorded (cmdbuf.c), before the render thread
// translates that list, and stay copied.
#include "ubo_marks.h"
enum { UBO_INLINE_SLOTS = 1 << 16 };
static _Atomic uint64_t ubo_inline[UBO_INLINE_SLOTS];  // block index + 1 (open addressing, capped at 3/4)
static _Atomic uint32_t ubo_inline_span[UBO_INLINE_SLOTS];
static UboMarks ubo_marks = {.blk = ubo_inline, .span = ubo_inline_span, .slots = UBO_INLINE_SLOTS, .shift = 48};
static int ubo_inline_slot(uint64_t blk) { return ubo_marks_slot(&ubo_marks, blk); }
static bool ubo_inline_has(uint64_t blk) { return ubo_marks_has(&ubo_marks, blk); }
void vk_ubo_inline_mark(uint64_t addr, uint64_t size) {
    if (ubo_marks_add(&ubo_marks, addr, size))
        LOG("[vk] ubo_inline table reached 3/4 (%u/%u): new blocks default to copied\n",
            ubo_marks_cap(&ubo_marks), (unsigned)UBO_INLINE_SLOTS);
}
static bool ubo_direct(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out);  // (below gmem_buf)
static bool cbwin_bind(int stage, int k, uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out);
static bool gmem_placed_(void);
static uint64_t cbwin_row_(uint64_t addr, uint64_t size);
#endif
// (cbwin) the patch buffers of the draw being bound, vertex and fragment: shader.h maxwell_cb_window
static CbpatchBuf cbw_patch[2];
static CbpatchDedupe g_cbpatch_dedupe;

// Constant buffer k of a stage (renderer.m bind_cbufs), copied into transient memory.
// BOTW's half-size passes on a scaled scene (from SavageWindRecomp's up_fix, MIT): the draws that bring its half-size
// buffers (lighting, the sun's shadow mask, the clouds) back to the full image pick, per pixel, the half-size texel whose
// depth is nearest (the deferred lighting's fs 966dae9aeabc743a and its variants, the clouds' fs c233c59930c7a676:
// textureGather of the half-size depth, then the sample point moved toward the best texel). The gather reads the scaled
// image's texels; the move is in the game's: the vertex shader takes the texel grid from a constant row (c[3] row 18 =
// 1600, 900, 1/1600, 1/900), the clouds their step from a fragment constant (1/800, 1/450). Scaled - Video > Internal
// resolution above the game's 1600x900 (75% or 100% of a 3200x1440 screen) - each pixel's lighting came from texels off
// at every depth edge: a dark mesh of dotted lines over the ground and along edges, gone at 50% (players, 2026-10-28).
// In draws that gather from a texture at their target's scale, a vertex constant row (w, h, 1/w, 1/h) with (w, h) the
// target's size times 1/4 .. 4 becomes that size times the gathered texture's own scale, and a fragment constant pair
// (1/w, 1/h) of the gathered texture's size its allocated texel. At the game's own size nothing changes.
// LARECOMP_NO_UPSAMPLE_FIX=1: as before.
static struct { uint32_t gw, gh; float sx, sy; uint32_t tw, th, aw, ah; } up_fix;  // (the draw in progress; sx 0: not one)

static bool up_patch(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out) {  // the vertex stage's texel grid
    const float *g = (const float *)(uintptr_t)addr;
    static float buf[0x10000 / 4];
    static int nlog;
    bool found = false;
    uint64_t nw = (size < sizeof buf ? size : sizeof buf) / 4;
    for (uint64_t i = 0; i + 3 < nw; i += 4) {  // (a vec4: 16-byte aligned)
        float w = g[i], h = g[i + 1];
        if (!(w >= 16 && h >= 16) || fabsf(w * g[i + 2] - 1) > 1e-5f || fabsf(h * g[i + 3] - 1) > 1e-5f) continue;
        bool match = false;
        for (int k = -2; k <= 2 && !match; k++) {
            float f = k < 0 ? 1.0f / (float)(1 << -k) : (float)(1 << k);
            match = w == (float)up_fix.gw * f && h == (float)up_fix.gh * f;
        }
        if (!match) continue;
        if (!found) memcpy(buf, g, nw * 4);
        found = true;
        buf[i] = w * up_fix.sx, buf[i + 1] = h * up_fix.sy;
        buf[i + 2] = g[i + 2] / up_fix.sx, buf[i + 3] = g[i + 3] / up_fix.sy;
        if (nlog < 4) {
            nlog++;
            LOG("[upsample] %ux%u target at %.2fx%.2f: texel grid %gx%g -> %gx%g (vertex constant buffer row %llu)\n", up_fix.gw,
                up_fix.gh, up_fix.sx, up_fix.sy, w, h, buf[i], buf[i + 1], (unsigned long long)(i / 4));
        }
    }
    if (found) *out = ubo_span(vk_transient_copy(buf, nw * 4, 256), nw * 4);
    return found;
}

static bool up_patch_frag(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out) {  // the fragment stage's step
    if (!up_fix.tw || !up_fix.th || (up_fix.tw == up_fix.aw && up_fix.th == up_fix.ah)) return false;
    const float *g = (const float *)(uintptr_t)addr;
    float tx = 1.0f / (float)up_fix.tw, ty = 1.0f / (float)up_fix.th;
    static float buf[0x10000 / 4];
    static int nlog;
    bool found = false;
    uint64_t nw = (size < sizeof buf ? size : sizeof buf) / 4;
    for (uint64_t i = 0; i + 1 < nw; i += 2) {  // (a vec2: 8-byte aligned)
        if (fabsf(g[i] - tx) > tx * 1e-5f || fabsf(g[i + 1] - ty) > ty * 1e-5f) continue;
        if (!found) memcpy(buf, g, nw * 4);
        found = true;
        buf[i] = 1.0f / (float)up_fix.aw, buf[i + 1] = 1.0f / (float)up_fix.ah;
        if (nlog < 4) {
            nlog++;
            LOG("[upsample] %ux%u texture at %ux%u: fragment texel size %g %g -> %g %g (word %llu)\n", up_fix.tw, up_fix.th,
                up_fix.aw, up_fix.ah, tx, ty, buf[i], buf[i + 1], (unsigned long long)i);
        }
    }
    if (found) *out = ubo_span(vk_transient_copy(buf, nw * 4, 256), nw * 4);
    return found;
}

// nn::ui2d: a pane (its vertex constants f, cb3, at least 0x230 bytes) at the layout's middle in x whose rectangle is
// as wide as the 1280-unit layout, centred - at any height and y (a full screen's black, a band across it). The
// rectangle drawn: cb3[33] (size, then origin), in the textured panes' vertex shaders and the window panes' alike (a
// window's frame pieces each; cb3[11] is the whole window's size - by it, every piece of the menu's 4590-wide windows
// counted, the hearts and the rupee too, and moved out g times farther: they jumped when the menu's page turned).
// Off the middle too when it still covers the wide screen there (half its width past the offset by the wide screen's
// half, 640 g units: a menu's dark bands, 4590 wide, slide with its pages - clipped as narrower panes, they left lighter
// strips each side). A fixed 960 (g up to 1.5) clipped them too early on a 20:9 screen: its sides flashed lighter as
// the inventory's pages turned (#195).
static float wide_half(void) {
    extern float widescreen_factor(void);
    return 640.0f * fmaxf(1.0f, widescreen_factor()) + 1.0f;
}
static bool full_width_pane(const float *f) {
    float ax = fabsf(f[19]);
    return f[132] >= 1279.5f && fabsf(f[134] + f[132] * 0.5f) < 0.5f && (ax < 1.0f || f[132] * 0.5f - ax >= wide_half());
}

// A layout pane whose transformed bounds cover the full 720-unit height and at least a full screen width overlapping
// the viewport (full-screen fades, blurred world backdrops, and 4542-wide sliding pause menu dimmers).
static bool tall_full_cover(const float *f) {
    if (!(f[132] > 0.0f && f[132] < 100000.0f && f[133] > 0.0f && f[133] < 100000.0f)) return false;
    if (!(fabsf(f[17]) < 0.01f && fabsf(f[18]) < 0.01f && fabsf(f[20]) < 0.01f && fabsf(f[22]) < 0.01f))
        return false;
    float x0 = f[19] + f[16] * f[134], x1 = f[19] + f[16] * (f[134] + f[132]);
    if (x0 > x1) { float t = x0; x0 = x1; x1 = t; }
    float y0 = f[23] + f[21] * (f[135] - f[133]), y1 = f[23] + f[21] * f[135];
    if (y0 > y1) { float t = y0; y0 = y1; y1 = t; }
    if (!isfinite(x0) || !isfinite(x1) || !isfinite(y0) || !isfinite(y1)) return false;
    return (x1 - x0) >= 1279.5f && x0 < 639.5f && x1 > -639.5f && y0 <= -359.5f && y1 >= 359.5f;
}

static void tall_fit_proj(float *m, float g, bool vert_plus, bool fixed) {
    if (vert_plus) {
        if (fixed) { for (int i = 4; i < 8; i++) m[i] *= g; }
    } else {
        if (!fixed) { for (int i = 0; i < 4; i++) m[i] *= g; }
        for (int i = 4; i < 8; i++) m[i] *= g;
    }
}

// ... or a piece of a window that is (cb3[11]: the window's size): not clipped to the 16:9 part in the menus - the
// menu's dimming is such a window, drawn in pieces (clipped, the cutout at its sides came back). Not moved by it.
// A narrow piece wholly past the layout's side is no part of the screen's cover, though: the inventory's black box
// (x 716, y -170, every other frame), a piece of one of its 4590-wide windows, flickered at the screen's right edge (#195).
static bool full_width_window(const float *f) {
    float ax = fabsf(f[19]);
    if (!full_width_pane(f) && ax - f[132] * 0.5f > 640.0f && f[132] < 400.0f && !ENV("LARECOMP_WINDOW_PIECES_WIDE"))
        return false;
    // Its own rectangle across the whole wide screen: the inventory's dark layer (x 0, 4542 wide from -2295) - by the
    // window's size alone, which that pane's constants held only in some frames (4590, then 0), it was clipped to the
    // 16:9 part every few frames and the screen's sides flashed lighter (#195)
    if (f[132] >= 1279.5f && f[132] < 100000.0f && f[19] + f[134] <= -wide_half() && f[19] + f[134] + f[132] >= wide_half())
        return true;
    return full_width_pane(f) || (f[44] >= 1279.5f && f[44] < 100000.0f && f[45] > 0 && f[46] == 0 && f[47] == 0 &&
                                  (ax < 1.0f || f[44] * 0.5f - ax >= wide_half()));
}

// LARECOMP_LOG_PANEFIX=1 (diagnosis): each layout draw cbuf_info changes for the wide screen, and why
static void panefix_log(const char *why, const float *f) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_LOG_PANEFIX") != NULL;
    if (!on) return;
    extern bool framepace_in_menu(void);
    extern bool widescreen_in_menu(void);
    LOG("[panefix] frame %llu fs %016llx %s x %.1f r33 %.0f %.0f r11 %.0f %.0f menu %d/%d\n", (unsigned long long)renderer_present_count(),
        (unsigned long long)g_cur_fs_hash, why, f[19], f[132], f[133], f[44], f[45], framepace_in_menu(), widescreen_in_menu());
}

static VkDescriptorBufferInfo cbuf_info(int stage, ShaderInfo *si, int k, uint32_t gx, uint32_t gy, uint32_t gz) {
    static const uint8_t zeros[0x10000];
    if (k == 0) {
        uint32_t drv[0x800 / 4] = {0};
        if (stage == 5) {
            drv[0x200 / 4] = gx; drv[0x204 / 4] = gy; drv[0x208 / 4] = gz;
            for (int i = 0; i < 16; i++) {
                uint32_t *u = &drv[(0x210 + 16 * i) / 4];
                u[0] = (uint32_t)st.ubuf[5][i].addr; u[1] = (uint32_t)(st.ubuf[5][i].addr >> 32); u[2] = (uint32_t)st.ubuf[5][i].size;
                uint32_t *e = &drv[(0x310 + 16 * i) / 4];
                e[0] = (uint32_t)st.sbuf[5][i].addr; e[1] = (uint32_t)(st.sbuf[5][i].addr >> 32); e[2] = (uint32_t)st.sbuf[5][i].size;
            }
        } else {
            uint32_t base = 0x110 + 0x100 * (stage == 1 ? 4 : 0);
            for (int i = 0; i < 16; i++) {
                uint32_t *e = &drv[(base + 16 * i) / 4];
                e[0] = (uint32_t)st.sbuf[stage][i].addr;
                e[1] = (uint32_t)(st.sbuf[stage][i].addr >> 32);
                e[2] = (uint32_t)st.sbuf[stage][i].size;
            }
        }
        uint64_t size = si->cbuf_size[0] > sizeof drv ? sizeof drv : (si->cbuf_size[0] ? si->cbuf_size[0] : 256);
        if (size < 0x500 && stage == 5) size = 0x500;
        if (stage == 5 && cs_drv_out) return *cs_drv_out = ubo_span(vk_transient_copy(drv, size, 256), size);
        return ubo_span(copy_dedupe(stage == 5 ? DEDUPE_DRV_C : stage == 1 ? DEDUPE_DRV_F : DEDUPE_DRV_V, drv, size, 256), size);
    }
    if (k == 1) {  // compiler constants stored after the shader code
        NvnShaderStage *ss = &st.program->stages[stage];
        uint64_t size = ss->const_size ? ss->const_size : 16;
        if (size < si->cbuf_size[1]) size = si->cbuf_size[1];
        return ubo_span(guest_copy(ss->code_addr + ss->const_offset, size), size);  // (constant: shared per submission)
    }
    int idx = k - 3;  // cbuf_base
    Range r = (idx >= 0 && idx < 18) ? st.ubuf[stage][idx] : (Range){0, 0};
    uint64_t size = si->cbuf_size[k] ? si->cbuf_size[k] : 256;
    if (!r.addr) return ubo_span(vk_transient_copy(zeros, size, 256), size);
    if ((si->cbuf_dynamic & (1u << k)) && r.size) size = r.size > 0x10000 ? 0x10000 : r.size;
    if (size > r.size && r.size) size = r.size;
    if (size < 16) size = 16;
    if (g_debug_frame && getenv("LARECOMP_DUMP_CBUF_FS")) {
        // (diagnosis) LARECOMP_DUMP_CBUF_FS=<fs hash>+<fs hash>...: in debug frames, every constant buffer of those
        // fragment shaders' draws, as floats (the first 0x400 bytes)
        static uint64_t want[16];
        static int nwant = -1;
        if (nwant < 0) {
            nwant = 0;
            for (const char *e = getenv("LARECOMP_DUMP_CBUF_FS"); *e && nwant < 16;) {
                want[nwant++] = strtoull(e, (char **)&e, 16);
                while (*e == '+' || *e == ',') e++;
            }
        }
        bool hit = false;
        for (int i = 0; i < nwant; i++) hit |= want[i] == g_cur_fs_hash;
        if (hit) {
            const float *f = (const float *)(uintptr_t)r.addr;
            uint64_t n = size < 0x400 ? size / 4 : 0x100;
            LOG("[cbdump] frame %llu fs %016llx stage %d cb%d size %llx:", (unsigned long long)renderer_present_count(),
                (unsigned long long)g_cur_fs_hash, stage, k, (unsigned long long)size);
            for (uint64_t i = 0; i < n; i++) LOG(" %g", f[i]);
            LOG("\n");
        }
    }
    {   // LARECOMP_LOG_FS_CB=<fs hash>:<stage 0 vs / 1 fs>:<cbuf>:<first row>:<rows> (diagnosis): that cbuf of the first
        // draw of that fragment shader each frame, as floats - a value that jumps for one frame shows here
        static uint64_t want = ~0ull, last_frame = ~0ull;
        static int wstage, wk, wrow, wrows;
        if (want == ~0ull) {
            const char *e = getenv("LARECOMP_LOG_FS_CB");
            want = 0;
            if (e) {
                unsigned long long h;
                if (sscanf(e, "%llx:%d:%d:%d:%d", &h, &wstage, &wk, &wrow, &wrows) == 5) want = h;
            }
        }
        if (want && g_cur_fs_hash == want && stage == wstage && k == wk && renderer_present_count() != last_frame) {
            last_frame = renderer_present_count();
            char line[2048];
            int n = 0;
            const float *f = (const float *)(uintptr_t)r.addr;
            for (int i = wrow * 4; i < (wrow + wrows) * 4 && (uint64_t)(i * 4) < size && n < (int)sizeof line - 32; i++)
                n += snprintf(line + n, sizeof line - n, "%s%g", i % 4 ? " " : " | ", f[i]);
            LOG("[fscb] frame %llu cb%d:%s\n", (unsigned long long)last_frame, k, line);
        }
    }
    {   // LARECOMP_DEBUG_ON_FS_CB=<fs hash>:<stage>:<cbuf>:<float index>:<below> (diagnosis): a debug frame (as F9) the
        // frame after that float of the first draw of that fragment shader drops under <below> - the moment a hit-stop
        // starts (cb10's time step), caught without timing a key press. Three times a run at most.
        static uint64_t want = ~0ull, last_frame = ~0ull;
        static int wstage, wk, wi, fired;
        static float below, prev = 1e30f;
        if (want == ~0ull) {
            const char *e = getenv("LARECOMP_DEBUG_ON_FS_CB");
            want = 0;
            if (e) {
                unsigned long long h;
                if (sscanf(e, "%llx:%d:%d:%d:%f", &h, &wstage, &wk, &wi, &below) == 5) want = h;
            }
        }
        if (want && g_cur_fs_hash == want && stage == wstage && k == wk && renderer_present_count() != last_frame &&
            (uint64_t)(wi * 4 + 4) <= size) {
            last_frame = renderer_present_count();
            float v = ((const float *)(uintptr_t)r.addr)[wi];
            if (v < below && prev >= below && fired < 3) {
                extern volatile int g_debug_frame_request;
                g_debug_frame_request = 1;
                fired++;
                LOG("[fscb] frame %llu cb%d[%d] %g -> %g: debug frame next\n", (unsigned long long)last_frame, k, wi, prev, v);
            }
            prev = v;
        }
    }
    {   // LARECOMP_LOG_CBUF=<fs hash>: the first floats of the draws of that fragment shader get in cb3 (its stage's
        // first game buffer), as copied - a race with the game's writes shows here without a debug frame's timing
        static uint64_t want = ~0ull;
        if (want == ~0ull) want = getenv("LARECOMP_LOG_CBUF") ? strtoull(getenv("LARECOMP_LOG_CBUF"), NULL, 16) : 0;
        if (want && g_cur_fs_hash == want && k == 3 && stage != 0) {
            const float *f = (const float *)(uintptr_t)r.addr;
            LOG("[cbuf] %llx: %.3f %.3f %.3f %.3f + %.3f %.3f %.3f %.3f\n", (unsigned long long)r.addr, f[0], f[1], f[2],
                f[3], f[4], f[5], f[6], f[7]);
        }
        if (want && g_cur_fs_hash == want && k == 3 && stage == 0) {  // (and the vertex stage's, 40 floats)
            const float *f = (const float *)(uintptr_t)r.addr;
            char line[640];
            int n = 0;
            for (int i = 0; i < 40 && i * 4 < (int)size; i++) n += snprintf(line + n, sizeof line - n, "%s%.3f", i % 4 ? " " : " | ", f[i]);
            LOG("[cbuf] vs %llx size %llx:%s\n", (unsigned long long)r.addr, (unsigned long long)size, line);
        }
    }
    if (up_fix.sx > 0 && (stage == 0 || stage == 1)) {  // (a scaled scene's half-size upsample: up_fix - before the
        VkDescriptorBufferInfo d;                       //  in-place reads, which would bind the game's own values)
        if (stage == 0 ? up_patch(r.addr, size, &d) : up_patch_frag(r.addr, size, &d)) return d;
    }
#ifdef __ANDROID__
    {
        VkDescriptorBufferInfo d;
        if (ubo_direct(r.addr, size, &d)) return d;
    }
#endif
    // snapshot: later CPU writes must not leak in. Shared by the draws of one submission binding the same range:
    // within a command list nothing writes guest memory (no inline UpdateUniformBuffer: that writes through below
    // and drops the shared copies).
    if (stage == 0 && idx == 0 && size >= 64) {
        // Widescreen: what the HUD's layouts draw through the widened camera moves out towards the screen's edge
        // (widescreen.c widescreen_hud_shift), in its own copy. nn::ui2d's panes: the layout camera's projection in
        // cb3[0..3], the pane's matrix in cb3[4..6] (its x at [4][3]); its text: one matrix, projection times the pane's,
        // whose origin (the text's start) shows where it is - its rows 0 plus a share of row 3 move it on the screen.
        extern float widescreen_hud_shift(float x, float y);
        extern float widescreen_factor(void);
        extern bool widescreen_ui_centred(void);
        const float *f = (const float *)(uintptr_t)r.addr;
        NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        VkSpan ui_copy = {0};
        if (t0 && vk_texture_scale_group(t0) == RS_OUT && f[12] == 0 && f[13] == 0 && f[14] == -1.0f && f[1] == 0 &&
            f[2] == 0 && f[0] > 0 && ((size >= 0x230 && f[15] == 0) || f[15] > 1.0f)) {
            // A layout camera copied before the window changed shape (widescreen.c widescreen_ui_rebase): the rest of
            // this function sees its projection as if made for the window's shape now. Not with Hor- (its 16:9 camera).
            extern bool widescreen_ui_rebase(float *m, float to);
            extern bool widescreen_narrow_vert_plus(void);
            float wg = widescreen_factor(), m[16];
            memcpy(m, f, sizeof m);
            if ((wg >= 0.999f || widescreen_narrow_vert_plus()) && widescreen_ui_rebase(m, wg)) {
                ui_copy = vk_transient_copy(f, size, 256);
                memcpy(ui_copy.ptr, m, sizeof m);
                f = (const float *)ui_copy.ptr;
            }
        }
        {   // LARECOMP_LOG_PANES=n (finding the HUD's pieces: widescreen.c widescreen_hud_top): every nth frame (1: 600th), the
            // layouts' panes (x, y in layout units) and texts (their matrix)
            static int lp = -1;
            if (lp < 0) {
                const char *e = getenv("LARECOMP_LOG_PANES");
                lp = e ? atoi(e) > 1 ? atoi(e) : 600 : 0;
            }
            uint64_t pf = renderer_present_count();
            if (lp && pf % lp == 0 && t0 && f[12] == 0 && f[13] == 0 && f[14] == -1.0f && f[1] == 0 && f[2] == 0)
                LOG("[panes] frame %llu fs %016llx size %#llx %s x %.1f y %.1f sx %.3f sy %.3f proj %.4f %.4f row0 %.3f %.3f %.3f %.3f row1 %.3f %.3f %.3f %.3f centre %d a %.4f w %.3f\n",
                    (unsigned long long)pf, (unsigned long long)g_cur_fs_hash, (unsigned long long)size, f[15] == 0 ? "pane" : "text",
                    size >= 0x230 ? f[19] : 0, size >= 0x230 ? f[23] : 0, size >= 0x230 ? f[16] : 0, size >= 0x230 ? f[21] : 0, f[0], f[5],
                    f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], widescreen_ui_centred(), f[0] != 0.0f ? fabsf(f[5] / f[0]) : 0.0f, f[15]);
        }
        if (t0 && vk_texture_scale_group(t0) == RS_OUT && f[12] == 0 && f[13] == 0 && f[14] == -1.0f && f[1] == 0 && f[2] == 0 &&
            f[0] > 0) {
            // The minimap group up top with the on-screen controls (widescreen.c widescreen_hud_top): a pane's y (f[23],
            // layout units) and a text's origin (its rows 1 plus a share of row 3: 360 layout units an NDC unit) - and
            // the widescreen move out to the edge below, done here too
            extern float widescreen_hud_top(float x, float y);
            extern float widescreen_hud_shift(float x, float y);
            extern bool widescreen_narrow_vert_plus(void);
            extern bool widescreen_in_menu(void);
            extern bool widescreen_cropped(void);
            bool centred = widescreen_ui_centred();
            extern bool widescreen_portrait(float shape);
            float g = centred ? widescreen_factor() : 1.0f, a = fabsf(f[5] / f[0]);
            bool portrait = centred && widescreen_portrait(g);
            bool tall = centred && g >= 9.0f / 16.0f && g < 0.999f;
            bool vert_plus = (tall || portrait) && widescreen_narrow_vert_plus();
            bool adapted = fabsf(a - 16.0f / 9.0f * g) < 0.01f, fixed = fabsf(a - 16.0f / 9.0f) < 0.01f;
            bool pane = size >= 0x230 && f[15] == 0 && (adapted || fixed);
            bool text = !pane && f[15] > 1.0f;
            float lx = pane ? f[19]
                     : text ? (vert_plus ? f[3] / f[15] * 640.0f
                                         : f[3] / f[15] * (tall && fixed ? 1.0f : g) * 640.0f)
                            : 0;
            float ly = pane ? f[23]
                     : text ? (vert_plus && !fixed ? f[7] / f[15] * 360.0f / g : f[7] / f[15] * 360.0f)
                            : 0;
            // (the disc itself, at 510, -240: the same shader draws another piece of the group at 328, -302 - in a shrine,
            // with no minimap, it came and went and took the group up and down with it every second, #261)
            if (pane && g_cur_fs_hash == 0xd1d87dfe0c81ad63ull && fabsf(lx - 510.0f) < 30.0f && fabsf(ly + 240.0f) < 30.0f) {
                extern void widescreen_minimap_seen(void);  // (the minimap's disc, at 510, -240: it's on screen)
                widescreen_minimap_seen();
            }
            if (pane && g_cur_fs_hash == 0x9b989759db6e6606ull && fabsf(lx) < 1.0f &&
                ((ly < -200.0f && ly > -270.0f) || fabsf(ly) < 80.0f)) {
                // (a talk's box, at 0, -235; or the same box in the middle - a sign's text, a message: its rounded ends
                // moved out to the screen's edges, #304)
                extern void widescreen_talk_seen(void);
                widescreen_talk_seen();
                static bool told;
                if (!told && fabsf(ly) < 80.0f) told = true, LOG("[widescreen] a message box in the middle (y %.0f)\n", ly);
            }
            if (portrait) {
                // Portrait (Video > Portrait): the HUD stays in the middle 16:9 band, fitted to the width by its camera
                // (rebased above). Only the minimap group goes up above the on-screen controls.
                if (pane && g_cur_fs_hash == 0x3911f651724ed296ull && fabsf(lx) < 1.0f &&
                    fabsf(fabsf(ly) - 304.0f) < 1.0f) {
                    extern void widescreen_scope_seen(void);  // (the scope's frame bars: 16:9 crop with bars)
                    widescreen_scope_seen();
                }
                float dy = pane || text ? widescreen_hud_top(lx, ly) : 0;
                if (dy != 0) {
                    VkSpan c = vk_transient_copy(f, size, 256);
                    float *m = (float *)c.ptr;
                    if (pane) m[23] += dy;
                    else for (int i = 0; i < 4; i++) m[4 + i] += dy * g / 360.0f * m[12 + i];
                    return ubo_span(c, size);
                }
            } else if (tall) {
                if (pane && g_cur_fs_hash == 0x3911f651724ed296ull && fabsf(lx) < 1.0f &&
                    fabsf(fabsf(ly) - 304.0f) < 1.0f) {
                    extern void widescreen_scope_seen(void);  // (the scope's frame bars: keep 16:9 crop with bars)
                    widescreen_scope_seen();
                }
                if (pane && g_cur_fs_hash == 0xe91b1fb6e1eb920bull && full_width_pane(f) && widescreen_in_menu())
                    widescreen_map_seen();  // (the map's terrain)
                bool cropped = widescreen_cropped();
                if (!cropped && widescreen_in_menu() && pane && g_cur_fs_hash == 0xe91b1fb6e1eb920bull && full_width_pane(f)) {
                    // Stretch map terrain vertically to fill the narrow display (matching map_open markers/headers).
                    panefix_log("tall-map-terrain", f);
                    if (adapted) {
                        VkSpan c = vk_transient_copy(f, size, 256);
                        float *m = (float *)c.ptr;
                        if (vert_plus) { for (int i = 4; i < 8; i++) m[i] /= g; }
                        else { for (int i = 0; i < 4; i++) m[i] *= g; }
                        return ubo_span(c, size);
                    }
                } else {
                    // Preserve full-height covers (fades, blurred pause world, 4542-wide sliding dimmers) while
                    // leaving title/scope unstretched so present_crop letterboxes them cleanly.
                    bool is_backdrop = pane && g_wide_backdrop && fabsf(f[19]) < 1.0f &&
                                       (g_cur_fs_hash == 0xc94630386244616eull || g_cur_fs_hash == 0xd4fa32dabc35066cull);
                    bool is_cover = !cropped && pane && tall_full_cover(f);
                    // Full-width edge bands (e.g. loading screen 1280x275 cream header) extend their outer screen-touching
                    // edge to +-360/g while pinning their interior seam in place.
                    float y_lo = 0, y_hi = 0, e_need = 0;
                    bool band_cand = !cropped && !widescreen_map_open(g) && pane && (adapted || fixed) && full_width_pane(f) &&
                                     fabsf(f[20]) < 0.01f && f[21] > 0.01f && fabsf(f[22]) < 0.01f &&
                                     f[133] >= 16.0f && f[133] < 719.5f;
                    if (band_cand) {
                        y_lo = f[23] + f[21] * (f[135] - f[133]);
                        y_hi = f[23] + f[21] * f[135];
                    }
                    bool top_band = band_cand && isfinite(y_lo) && isfinite(y_hi) && y_hi >= 359.5f &&
                                    y_lo > -359.5f && y_lo < 359.5f;
                    bool bot_band = band_cand && isfinite(y_lo) && isfinite(y_hi) && y_lo <= -359.5f &&
                                    y_hi < 359.5f && y_hi > -359.5f;
                    if (top_band || bot_band) e_need = 360.0f / g - (top_band ? y_hi : -y_lo);
                    if (pane && (adapted || fixed) && (is_backdrop || is_cover)) {
                        panefix_log(is_cover ? "tall-full-cover" : "tall-backdrop", f);
                        if (is_cover && !widescreen_in_menu()) {
                            extern void widescreen_band_seen(void);
                            widescreen_band_seen();
                        }
                        if (adapted) {
                            VkSpan c = vk_transient_copy(f, size, 256);
                            float *m = (float *)c.ptr;
                            if (vert_plus) { for (int i = 4; i < 8; i++) m[i] /= g; }
                            else { for (int i = 0; i < 4; i++) m[i] *= g; }
                            return ubo_span(c, size);
                        }
                    } else if (top_band || bot_band) {
                        if (!widescreen_in_menu()) {
                            extern void widescreen_band_seen(void);
                            widescreen_band_seen();
                        }
                        if (e_need > 0.5f || !vert_plus || fixed) {
                            if (e_need > 0.5f) panefix_log(top_band ? "tall-top-band" : "tall-bot-band", f);
                            VkSpan c = vk_transient_copy(f, size, 256);
                            float *m = (float *)c.ptr;
                            tall_fit_proj(m, g, vert_plus, fixed);
                            if (e_need > 0.5f) {
                                float s = 1.0f + e_need / (f[21] * f[133]);
                                float pivot = top_band ? (f[135] - f[133]) : f[135];
                                m[21] = f[21] * s;
                                m[23] = f[23] - (pivot / f[133]) * e_need;
                            }
                            return ubo_span(c, size);
                        }
                    } else if (!cropped && widescreen_map_open(g) && ((pane && (adapted || fixed)) || text)) {
                        // Spread map panes/markers/texts vertically to match full-height terrain, keeping full-width
                        // map headers/bars (height >= 607.5 or y beyond +-360.5) stretched with the terrain.
                        panefix_log(pane ? "tall-map-pane" : "tall-map-text", f);
                        VkSpan c = vk_transient_copy(f, size, 256);
                        float *m = (float *)c.ptr;
                        if (pane) {
                            tall_fit_proj(m, g, vert_plus, fixed);
                            bool stretch_y = full_width_pane(f) ||
                                             (fabsf(f[23]) < 1.0f &&
                                              (f[133] >= 607.5f || f[135] - f[133] < -360.5f || f[135] > 360.5f));
                            if (stretch_y) {
                                for (int i = 20; i < 24; i++) m[i] /= g;
                            } else {
                                m[23] = fabsf(f[23]) <= 360.0f ? f[23] / g
                                                               : f[23] + copysignf(360.0f * (1.0f / g - 1.0f), f[23]);
                            }
                        } else {
                            if (vert_plus) {
                                if (fixed) { for (int i = 4; i < 7; i++) m[i] *= g; }
                                else m[7] /= g;
                            } else {
                                if (!fixed) { for (int i = 0; i < 4; i++) m[i] *= g; }
                                for (int i = 4; i < 7; i++) m[i] *= g;
                            }
                        }
                        return ubo_span(c, size);
                    } else if (pane || text) {
                        // Fit regular 2D UI (including condensed !fixed text) and anchor perimeter HUD groups to edges.
                        extern float widescreen_hud_anchor(float x, float y), widescreen_hud_anchor_text(float x, float y);
                        float dy = widescreen_hud_top(lx, ly) +
                                   (text ? widescreen_hud_anchor_text(lx, ly) : widescreen_hud_anchor(lx, ly));
                        if (vert_plus) {
                            if (!fixed) {
                                if (dy != 0) {
                                    VkSpan c = vk_transient_copy(f, size, 256);
                                    float *m = (float *)c.ptr;
                                    if (pane) m[23] += dy;
                                    else for (int i = 0; i < 4; i++) m[4 + i] += dy * g / 360.0f * m[12 + i];
                                    return ubo_span(c, size);
                                }
                            } else {
                                VkSpan c = vk_transient_copy(f, size, 256);
                                float *m = (float *)c.ptr;
                                if (pane && dy != 0) m[23] += dy;
                                if (text && dy != 0) for (int i = 0; i < 4; i++) m[4 + i] += dy / 360.0f * m[12 + i];
                                for (int i = 4; i < 8; i++) m[i] *= g;
                                return ubo_span(c, size);
                            }
                        } else {
                            VkSpan c = vk_transient_copy(f, size, 256);
                            float *m = (float *)c.ptr;
                            if (pane && dy != 0) m[23] += dy;
                            if (text && dy != 0) for (int i = 0; i < 4; i++) m[4 + i] += dy / 360.0f * m[12 + i];
                            tall_fit_proj(m, g, false, fixed);
                            return ubo_span(c, size);
                        }
                    }
                }
            } else {
                float dy = pane || text ? widescreen_hud_top(lx, ly) : 0;
                if (dy != 0) {
                    VkSpan c = vk_transient_copy(f, size, 256);
                    extern float widescreen_hud_shift_text(float x, float y);
                    float *m = (float *)c.ptr, dx = !centred ? 0 : pane ? widescreen_hud_shift(lx, ly) : widescreen_hud_shift_text(lx, ly);
                    if (pane) m[23] += dy, m[19] += dx;
                    else {
                        for (int i = 0; i < 4; i++) m[4 + i] += dy / 360.0f * m[12 + i];
                        for (int i = 0; dx != 0 && i < 4; i++) m[i] += dx / (640.0f * g) * m[12 + i];
                    }
                    return ubo_span(c, size);
                }
            }
        }
        if (widescreen_ui_centred() && widescreen_factor() > 1.001f && t0 && vk_texture_scale_group(t0) == RS_OUT &&
            f[12] == 0 && f[13] == 0 && f[14] == -1.0f && f[1] == 0 && f[2] == 0) {
            float g = widescreen_factor();
            float a = f[0] != 0.0f ? fabsf(f[5] / f[0]) : 0.0f;  // (the layout camera's aspect: a text's is y-flipped)
            extern bool framepace_in_menu(void);
            if (g_debug_frame && size >= 0x230 && f[15] == 0)
                LOG("[pane] fs %016llx x %.1f y %.1f m %.3f %.3f proj %.3f %.3f wide %d\n", (unsigned long long)g_cur_fs_hash, f[19],
                    f[23], f[16], f[21], f[0], f[5], g_wide_backdrop);
            {   // LARECOMP_LOG_MAP=1 (#620): the full-width panes drawn in a menu, every 30th frame - is the map's terrain
                // (fs e91b1fb6) among them, with the aspect this branch expects (adapted: proj y/x = 16/9 * g)?
                extern bool widescreen_in_menu(void);
                static int lm = -1;
                if (lm < 0) lm = getenv("LARECOMP_LOG_MAP") != NULL;
                if (lm && size >= 0x230 && f[15] == 0 && f[0] > 0 && renderer_present_count() % 30 == 0 && widescreen_in_menu() &&
                    full_width_pane(f))
                    LOG("[widescreen] full-width pane fs %016llx proj %.4f %.4f (want %.4f) x %.1f y %.1f%s\n",
                        (unsigned long long)g_cur_fs_hash, f[0], f[5], 16.0f / 9.0f * g, f[19], f[23],
                        g_cur_fs_hash == 0xe91b1fb6e1eb920bull ? " MAP TERRAIN" : "");
            }
            if (size >= 0x230 && f[15] == 0 && g_cur_fs_hash == 0x3911f651724ed296ull && fabsf(f[19]) < 1.0f &&
                fabsf(fabsf(f[23]) - 304.0f) < 1.0f) {
                extern void widescreen_scope_seen(void);  // (the scope's frame bars: the view keeps 16:9 with bars)
                widescreen_scope_seen();
            }
            if (size >= 0x230 && f[15] == 0 && f[0] > 0 && fabsf(a - 16.0f / 9.0f * g) < 0.01f && g_wide_backdrop &&
                fabsf(f[19]) < 1.0f && (g_cur_fs_hash == 0xd4fa32dabc35066cull || g_cur_fs_hash == 0xc94630386244616eull)) {
                // (the blurred world: nn::ui2d's textured pane shader, centred; and the pause menu's layer over it that
                // holds the 3D Link and the menu's darkening, c9463038 - left in the middle 16:9 part, it darkened only
                // that part: an edge each side, 2026-10-28)
                VkSpan c = vk_transient_copy(f, size, 256);  // (the pane's x row, about the layout's middle)
                for (int i = 16; i < 20; i++) ((float *)c.ptr)[i] *= g;
                return ubo_span(c, size);
            } else if (size >= 0x230 && f[15] == 0 && f[0] > 0 && fabsf(a - 16.0f / 9.0f * g) < 0.01f &&
                       full_width_pane(f)) {
                panefix_log("full-width", f);
                extern void widescreen_band_seen(void);  // (a screen of its own: the HUD stays put, widescreen_hud_shift)
                widescreen_band_seen();
                // A pane as wide as the layout, about its middle (the Game Over screen's black, a menu's dimming, a
                // loading screen's band) covers the widened screen, not only its middle 16:9 part (the world showed at
                // the sides, 2026-10-28), at any scale (the Game Over fade animates it)
                VkSpan c = vk_transient_copy(f, size, 256);
                if (g_cur_fs_hash == 0xe91b1fb6e1eb920bull) widescreen_map_seen();  // (the map's terrain)
                // (Center world map at 16:9 on a wide screen: the map stays in the middle 16:9 part, shown with bars by the
                // present's crop - nothing of it stretched across the screen)
                if (!widescreen_map_centred(g)) for (int i = 16; i < 20; i++) ((float *)c.ptr)[i] *= g;
                return ubo_span(c, size);
            } else if (widescreen_map_open(g) && !widescreen_map_centred(g) && size >= 0x230 && f[15] == 0 && f[0] > 0 &&
                       (fabsf(a - 16.0f / 9.0f * g) < 0.01f || fabsf(a - 16.0f / 9.0f) < 0.01f)) {
                // The map (map_open): its terrain is stretched g times across the wide screen (full-width above), so
                // everything placed on it - markers, names, the frame's pieces - goes g times farther from the middle,
                // keeping its own shape. In the middle 16:9 part they drifted off their places as the map moved
                // sideways, and the frame stopped short of the screen's sides (2026-11-02). (A layout through its own
                // 16:9 camera: narrowed to the widened camera's first, as below.)
                VkSpan c = vk_transient_copy(f, size, 256);
                float *m = (float *)c.ptr;
                if (fabsf(a - 16.0f / 9.0f) < 0.01f) for (int i = 0; i < 4; i++) m[i] /= g;
                // (A piece of a layout-wide window, or of the map's dark frame - four panes about the middle, their
                // rectangles reaching +-750, past the layout's sides: stretched whole, or they stopped 50 units short
                // of the screen's edges. A pane past the layout's side - the frame's side pillars, at +-699: moved by
                // the margin it gained, as far over the screen's edge as it was over the 16:9 part's.)
                bool past = fabsf(f[19]) < 1.0f && (f[134] < -640.5f || f[134] + f[132] > 640.5f);
                if (full_width_window(f) || past) for (int i = 16; i < 20; i++) m[i] *= g;
                else m[19] = fabsf(f[19]) <= 640.0f ? f[19] * g : f[19] + copysignf(640.0f * (g - 1), f[19]);
                return ubo_span(c, size);
            } else if (widescreen_map_open(g) && !widescreen_map_centred(g) && f[15] > 1.0f && f[0] > 0) {  // (the map's texts: their origin, the same)
                VkSpan c = vk_transient_copy(f, size, 256);
                float *m = (float *)c.ptr;
                if (fabsf(a - 16.0f / 9.0f) < 0.01f) for (int i = 0; i < 3; i++) m[i] /= g;  // (narrowed, its
                else m[3] *= g;                                                              // origin kept)
                return ubo_span(c, size);
            } else if (size >= 0x230 && f[15] == 0 && f[0] > 0 && g > 1.001f && fabsf(a - 16.0f / 9.0f) < 0.01f) {
                // A layout drawn through a camera of its own left at 16:9 - the inventory's cursor, the loading
                // screens - would stretch across the wide image (the cursor g times farther from the middle than the
                // rest): its projection's x row as the widened camera's, so it lands in the middle 16:9 part like the
                // others. A pane that is the whole layout (the loading screens' black) still covers the screen. The
                // loading screens were drawn stretched and squeezed back into 16:9 with bars by the present - the
                // image shrank to load and stretched back to the world (2026-10-28).
                panefix_log(full_width_pane(f) ? "16:9-cam full-width" : "16:9-cam", f);
                VkSpan c = vk_transient_copy(f, size, 256);
                float *m = (float *)c.ptr;
                for (int i = 0; i < 4; i++) m[i] /= g;
                if (full_width_pane(f)) {
                    for (int i = 16; i < 20; i++) m[i] *= g;
                    extern void widescreen_band_seen(void);
                    widescreen_band_seen();
                }
                return ubo_span(c, size);
            } else if (size >= 0x230 && f[15] == 0 && f[0] > 0 && fabsf(a - 16.0f / 9.0f * g) < 0.01f) {
                float d = widescreen_hud_shift(f[19], f[23]);
                if (d != 0) {
                    panefix_log("hud-shift", f);
                    VkSpan c = vk_transient_copy(f, size, 256);
                    ((float *)c.ptr)[19] += d;
                    return ubo_span(c, size);
                }
            } else if (f[15] > 1.0f && g > 1.001f && f[0] > 0 && fabsf(a - 16.0f / 9.0f) < 0.01f) {
                // Text through a layout camera left at 16:9 (a loading screen's tip): its x row narrowed like the
                // panes' projection above, or it sat apart from its box (2026-10-28). Its projection is y-flipped
                // (f[5] < 0), so the aspect is taken as fabsf(f[5] / f[0]): signed, 16:9 (-1.7778) never matched and a
                // loading screen's tip stayed stretched across the wide image, running off it (2026-11-08)
                VkSpan c = vk_transient_copy(f, size, 256);
                for (int i = 0; i < 4; i++) ((float *)c.ptr)[i] /= g;
                return ubo_span(c, size);
            } else if (f[15] > 1.0f) {
                extern float widescreen_hud_shift_text(float x, float y);
                float d = widescreen_hud_shift_text(f[3] / f[15] * g * 640.0f, f[7] / f[15] * 360.0f);  // (layout x, y of the origin)
                if (d != 0) {
                    VkSpan c = vk_transient_copy(f, size, 256);
                    float *m = (float *)c.ptr, k = d / (640.0f * g);  // (that many NDC units)
                    for (int i = 0; i < 4; i++) m[i] += k * m[12 + i];
                    return ubo_span(c, size);
                }
            }
        }
        if (ui_copy.ptr) return ubo_span(ui_copy, size);
    }
#ifdef __ANDROID__
    if (si->cbwin_mask >> k & 1u) {
        VkDescriptorBufferInfo d;
        if (cbwin_bind(stage, k, r.addr, size, &d)) return d;
    }
    static int log_cbwin = -1;
    if (log_cbwin < 0) log_cbwin = getenv("LARECOMP_LOG_CBWIN") != NULL;
    if (log_cbwin && (si->cbuf_dynamic >> k & 1u)) {  // (the dynamic ones left copied: why)
        static int n;
        if (n < 40 && !(renderer_present_count() % 97)) {
            n++;
            LOG("[cbwin] stage %d cb%d %llx+%llx mask %x placed %d row %llx\n", stage, k, (unsigned long long)r.addr,
                (unsigned long long)size, si->cbwin_mask, gmem_placed_(), (unsigned long long)cbwin_row_(r.addr, size));
        }
    }
#endif
    int dk = (si->cbuf_dynamic >> k) & 1;
    stat_cb_n[dk]++, stat_cb_bytes[dk] += size;
    if (dk && ct_on()) LOG("[ct] dyncbuf stage %d k %d addr %llx size %llx (bound %llx) fs %016llx\n", stage, k, (unsigned long long)r.addr,
                           (unsigned long long)size, (unsigned long long)r.size, (unsigned long long)g_cur_fs_hash);
    return ubo_span(guest_copy(r.addr, size), size);
}

// Global memory (shader LDG/STG, maxwell_gmem_base = HEAP_BASE): the guest heap imported as a GPU buffer
// (VK_EXT_external_memory_host), zero-copy like metal.m's g_guest_buffer, so compute results land in guest
// memory. The import pins its pages, so it covers only the heap the game set up (SetHeapSize), made on first use.
// LARECOMP_VK_NO_GMEM=1: no import, reads return zero.
static VkBuffer gmem_buf;
static VkDeviceMemory gmem_mem;
static uint64_t gmem_size;
#ifdef __ANDROID__
static _Atomic bool gmem_placed;  // (gmem_buf is the guest heap itself, usable as a uniform buffer: vk_heap_place)

static bool ubo_direct(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_UBO_DIRECT") && atoi(getenv("LARECOMP_UBO_DIRECT"));
    extern int vk_ab(const char *what);
    if (!(on || AB("ubo") == 1) || !atomic_load_explicit(&gmem_placed, memory_order_relaxed) ||
        addr < HEAP_BASE || addr + size > HEAP_BASE + gmem_size)
        return false;
    uint64_t off = addr - HEAP_BASE;
    if ((off & (g_vk.props.limits.minUniformBufferOffsetAlignment - 1)) || size > g_vk.props.limits.maxUniformBufferRange)
        return false;
    for (uint64_t blk = addr >> 8; blk <= (addr + size - 1) >> 8; blk++)
        if (ubo_inline_has(blk)) return false;
    *out = (VkDescriptorBufferInfo){gmem_buf, off, size};
    return true;
}

static CbwinBaseCache g_cbwin_cache;
static void cbwin_cache_drop(void) { cbwin_base_reset(&g_cbwin_cache); }
static _Atomic int cbwin_env = -2;
static _Atomic int cbwin_snap_env = -1;

// Constant buffers patched per draw (shader.h maxwell_cb_window). BOTW binds a 64 KB constant buffer, always at the
// same address and read with register indices, and rewrites 16 bytes of its first 656 (UpdateUniformBuffer, one row
// or another of them) before nearly every draw. Each draw receives a submission-scoped transient snapshot (or shares
// the submission's snapshot when UpdateUniformBuffer only writes inside the patched row window) plus the 16..1040-byte
// patch buffer for its rows, keeping sync_lag and CPU writes race-free on both placed-heap and copy-mode GPUs (Mali).
// LARECOMP_CB_WINDOW=1 / 0: force on / off; default on for Mali copy mode; LARECOMP_AB=<frames>:cbwin alternates it.
static bool cbwin_wanted(void) {
    int cur = atomic_load_explicit(&cbwin_env, memory_order_relaxed);
    if (cur == -2) {
        const char *e = getenv("LARECOMP_CB_WINDOW");
        cur = e ? (atoi(e) != 0) : -1;
        atomic_store_explicit(&cbwin_env, cur, memory_order_relaxed);
    }
    bool gp = atomic_load_explicit(&gmem_placed, memory_order_relaxed);
    bool gc = atomic_load_explicit(&gcopy_mode, memory_order_relaxed);
    bool on = cur >= 0 ? (cur && (gp || gc)) : (!gp && gc && vk_driver_is_mali());
    if (on) atomic_store_explicit(&cbwin_retire_armed, true, memory_order_release);
    return on;
}
// (the update marks are guest addresses: a reboot's game puts other things there)
RT_ON_RESET(ubo_inline_reset) {
    memset((void *)ubo_inline, 0, sizeof ubo_inline);
    memset((void *)ubo_inline_span, 0, sizeof ubo_inline_span);
    atomic_store_explicit(&ubo_marks.used, 0, memory_order_relaxed);
    atomic_store_explicit(&ubo_marks.full, 0, memory_order_relaxed);
    atomic_fetch_add(&ubo_marks.gen, 1);
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);
    atomic_store_explicit(&cbwin_snap_env, -1, memory_order_relaxed);
    cbwin_base_reset(&g_cbwin_cache);
}
#ifdef __ANDROID__
RT_ON_RESET(mali_rp_opt_reset) {
    mali_dclear_reset(&g_mali_dclears);
    mali_dclear_publish_count();
    mali_active_pass_reset(&g_mali_active_pass);
    mali_fs_meta_reset();
    mali_vs_meta_reset();
    mali_roaa_hint_reset();
    g_mali_pass_draws = 0;
    g_mali_pass_store_none_mask = 0;
    g_mali_last_fs_code = 0;
    g_mali_last_vs_code = 0;
    pass_had_nonfrag_store = false;
    g_exec_depth = 0;
    g_mali_ct_lclear = false;
}
#endif

// The rows updates write inside [addr, addr + size): the first one's guest address | (the row count (1..64) - 1) << 48,
// 0 without any (or more than 64 rows apart)
static uint64_t cbwin_rows(uint64_t addr, uint64_t size) {
    static struct { uint64_t addr, size, rows; uint32_t gen; } memo[64];
    uint32_t gen = atomic_load_explicit(&ubo_marks.gen, memory_order_acquire);
    uint32_t h = (uint32_t)((addr ^ size * 31) * 0x9E3779B97F4A7C15ull >> 58);
    if (memo[h].addr == addr && memo[h].size == size && memo[h].gen == gen) return memo[h].rows;
    uint64_t lo = ~0ull, hi = 0;
    bool ok = true;
    for (uint64_t blk = addr >> 8; ok && blk <= (addr + size - 1) >> 8; blk++) {
        int i = ubo_inline_slot(blk);
        if (i == -1) continue;
        uint32_t s = i >= 0 ? atomic_load_explicit(&ubo_inline_span[i], memory_order_acquire) : 0;
        if (!s) ok = false;
        uint64_t l = (blk << 8) + (s & 0xFFFF), e = (blk << 8) + (s >> 16);
        if (l < lo) lo = l;
        if (e > hi) hi = e;
    }
    lo &= ~15ull, hi = (hi + 15) & ~15ull;
    uint64_t rows = ok && hi > lo && hi - lo <= 1024 && lo >= addr && hi <= addr + size ? lo | ((hi - lo) / 16 - 1) << 48 : 0;
    static int nlog;
    if (getenv("LARECOMP_LOG_CBWIN") && nlog < 30 && hi)
        nlog++, LOG("[cbwin] %llx+%llx: updated %llx..%llx%s\n", (unsigned long long)addr, (unsigned long long)size,
                    (unsigned long long)lo, (unsigned long long)hi, rows ? "" : " - copied");
    memo[h].addr = addr, memo[h].size = size, memo[h].rows = rows, memo[h].gen = gen;
    return rows;
}

static VkSpan cbwin_base_copy(uint64_t addr, uint64_t size, uint64_t win_lo, uint64_t win_hi) {
    bool can_cache = false;
    uint64_t gen = cbwin_read_begin(&can_cache);
    uint64_t seq = cbwin_seq_key(gen);
    VkSpan s;
    if (can_cache && cbwin_base_lookup(&g_cbwin_cache, seq, addr, size, win_lo, win_hi, &s)) return s;
    s = vk_transient_copy((const void *)(uintptr_t)addr, size, 256);
    stat_cb_copied += size;
    if (cbwin_read_end_ok(gen, can_cache))
        cbwin_base_insert(&g_cbwin_cache, seq, addr, size, win_lo, win_hi, s);
    return s;
}

static bool cbwin_bind(int stage, int k, uint64_t addr, uint64_t size, VkDescriptorBufferInfo *out) {
    if ((stage != 0 && stage != 1) || !cbwin_wanted() || cbw_patch[stage].m[0] || AB("cbwin") == 1) return false;
    if (!size || (addr & 15) || size > g_vk.props.limits.maxUniformBufferRange) return false;
    uint64_t off = 0;
    bool placed_ok = false;
    if (atomic_load_explicit(&gmem_placed, memory_order_relaxed) &&
        addr >= HEAP_BASE && addr <= HEAP_BASE + gmem_size && size <= HEAP_BASE + gmem_size - addr) {
        off = addr - HEAP_BASE;
        uint64_t align_mask = g_vk.props.limits.minUniformBufferOffsetAlignment
                                  ? g_vk.props.limits.minUniformBufferOffsetAlignment - 1
                                  : 0;
        placed_ok = !(off & align_mask) && off <= 0xFFFFFFFFull;
    }
    if (!placed_ok && !atomic_load_explicit(&gcopy_mode, memory_order_relaxed)) return false;
    // The rest of the buffer from one copy per submission (LARECOMP_CBWIN_SNAPSHOT=0: read in place when placed).
    int snap = atomic_load_explicit(&cbwin_snap_env, memory_order_relaxed);
    if (snap < 0) {
        const char *se = getenv("LARECOMP_CBWIN_SNAPSHOT");
        snap = !se || atoi(se) != 0;
        atomic_store_explicit(&cbwin_snap_env, snap, memory_order_relaxed);
    }
    bool use_snap = snap && AB("cbsnap") != 1;
    if (!use_snap && !placed_ok) return false;
    uint64_t rows = cbwin_rows(addr, size), first = rows & ((1ull << 48) - 1), n = (rows >> 48) + 1;
    if (!rows) return false;
    memcpy(cbw_patch[stage].rows, (const void *)(uintptr_t)first, n * 16);
    cbw_patch[stage].m[0] = (uint32_t)k + 1;
    cbw_patch[stage].m[1] = (uint32_t)((first - addr) >> 4);
    cbw_patch[stage].m[2] = (uint32_t)n;
    stat_cbwin++;
    if (use_snap) {
        *out = ubo_span(cbwin_base_copy(addr, size, first, first + n * 16), size);
        return true;
    }
    *out = (VkDescriptorBufferInfo){gmem_buf, off, size};
    return true;
}
static bool gmem_placed_(void) { return gmem_placed; }
static uint64_t cbwin_row_(uint64_t addr, uint64_t size) { return cbwin_rows(addr, size); }
#else
static void cbwin_cache_drop(void) {}
#endif

static bool gmem_import(uint64_t size) {
    PFN_vkGetMemoryHostPointerPropertiesEXT props =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryHostPointerPropertiesEXT");
    VkMemoryHostPointerPropertiesEXT mp = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (!props || props(g_vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, (void *)(uintptr_t)HEAP_BASE, &mp) != VK_SUCCESS ||
        !mp.memoryTypeBits)
        return false;
    VkImportMemoryHostPointerInfoEXT imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                            .pHostPointer = (void *)(uintptr_t)HEAP_BASE};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = size,
                               .memoryTypeIndex = (uint32_t)__builtin_ctz(mp.memoryTypeBits)};
    VkDeviceMemory mem;
    if (vkAllocateMemory(g_vk.dev, &ai, NULL, &mem) != VK_SUCCESS) return false;
    VkExternalMemoryBufferCreateInfo eb = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};
    VkBuffer buf;
    if (vkCreateBuffer(g_vk.dev, &bi, NULL, &buf) != VK_SUCCESS) { vkFreeMemory(g_vk.dev, mem, NULL); return false; }
    vkBindBufferMemory(g_vk.dev, buf, mem, 0);
    if (gmem_buf) {  // the heap grew: the old import may still be in use by submitted work
        vk_wait_seq(submit_seq);
        vkDestroyBuffer(g_vk.dev, gmem_buf, NULL);
        vkFreeMemory(g_vk.dev, gmem_mem, NULL);
    }
    gmem_buf = buf;
    gmem_mem = mem;
    gmem_size = size;
    LOG("[vk] guest heap imported for shader global memory: %llu MB\n", (unsigned long long)(size >> 20));
    return true;
}

static uint64_t gmem_tried;  // heap size the import was last attempted for (gmem_info imports / re-imports)

#ifdef __ANDROID__
// Turnip (VK_EXT_map_memory_placed): the guest heap *is* GPU memory. When the game sets its heap size (kernel.c
// SetHeapSize, before it writes there), host-visible device memory is mapped over the heap's range at HEAP_BASE itself
// (replacing the window's anonymous pages) and becomes the global memory buffer: shaders read and write the guest's
// own bytes, as with the desktop's import - no CPU copies (gcopy_prepare), and what a compute pass writes the next
// draw reads (the game's lighting: lights listed by compute, read by the fragment shaders). Freed on reset (vkFreeMemory
// unmaps it; runtime/main.c then remaps the whole window). LARECOMP_VK_NO_PLACED=1: off (CPU copies).
bool vk_heap_file_possible(void) { return g_vk.mem_fd; }  // (the start screen's Driver compatibility)

// The heap through an exported file asked for (the setting, or LARECOMP_VK_MEMFD) and possible here (vk_heap_place)
// Not with RADV unless forced: on the Xclipse 530 / 540 its exported memory, mapped at the heap's address, took a SIGBUS
// at the game's first access (its first malloc, atomics on that memory: #234, #383, #387); the setting is ignored there
// and said so, and CPU copies run (as they did with RADV and the setting off, #393).
bool vk_heap_file_asked(void) {
    const char *e = getenv("LARECOMP_VK_MEMFD");
    extern bool vk_driver_is_radv(void);
    if (!e && g_settings.heap_file && g_vk.mem_fd && vk_driver_is_radv()) {
        static int told;
        if (!told++) LOG("[vk] game memory through a shared file: on in the settings, but not with RADV (the game crashed at "
                         "its first access to it) - shader global memory through CPU copies\n");
        return false;
    }
    return g_vk.mem_fd && (e ? atoi(e) != 0 : g_settings.heap_file);
}

extern bool vk_heap_file_asked(void);
// Whether vk_heap_place tries to place a heap of size bytes (the translations made before it, game_trans_flags, ask too).
static bool heap_place_asked(uint64_t size, bool say) {
    bool memfd = vk_heap_file_asked();
    if (say && g_settings.heap_file && !g_vk.mem_fd)  // (the setting on where it can't be: said, not silent - #249)
        LOG("[vk] game memory through a shared file: on in the settings, but this driver can't export its memory (no "
            "VK_KHR_external_memory_fd) - shader global memory through CPU copies\n");
    if ((!g_vk.map_placed && !memfd) || getenv("LARECOMP_VK_NO_PLACED")) return false;
    extern bool vk_turnip_heap_on(int setting);
    if (memfd ? g_settings.gpu_heap == 0 : !vk_turnip_heap_on(g_settings.gpu_heap)) {
        // (the start screen's Driver compatibility: Automatic is on wherever Turnip places it - vulkan/device.c)
        extern bool vk_adreno_8xx(const char *name), vk_driver_is_turnip(void);
        if (say)
            LOG("[vk] guest heap as GPU memory: off (%s) - shader global memory through CPU copies\n",
                g_settings.gpu_heap >= 0 ? "settings" : !vk_driver_is_turnip() ? "automatic: not Turnip"
                : vk_adreno_8xx(g_vk.props.deviceName) ? "automatic" : "automatic: an Adreno 6xx with 8 GB of RAM or less, #520");
        return false;
    }
    {   // The placed heap is committed at once (~3.1 GB for BOTW), where CPU copies commit only the pages the game
        // touches: on a 6 GB phone with it turned on by hand, Android killed the app as the world loaded (issue #83,
        // Adreno 640, 3.6 GB in use). Below ~7 GB of RAM (6 GB phones report ~5.5, 8 GB ones ~7.4): CPU copies whatever
        // the setting says. LARECOMP_HEAP_ANY_RAM=1: placed anyway.
        static _Atomic long ram_kb;  // (-1: not known)
        long total_kb = atomic_load_explicit(&ram_kb, memory_order_relaxed);
        FILE *f = total_kb ? NULL : fopen("/proc/meminfo", "r");
        if (f) {
            if (fscanf(f, "MemTotal: %ld kB", &total_kb) != 1) total_kb = -1;
            fclose(f);
            atomic_store_explicit(&ram_kb, total_kb, memory_order_relaxed);
        }
        if (total_kb > 0 && total_kb < 7L * 1024 * 1024 && !getenv("LARECOMP_HEAP_ANY_RAM")) {
            if (say)
                LOG("[vk] guest heap as GPU memory: off (%ld MB of RAM: it would take %llu MB at once) - shader global memory "
                    "through CPU copies\n", total_kb >> 10, (unsigned long long)(size >> 20));
            return false;
        }
    }
    uint64_t align = g_vk.placed_align > 65536 ? g_vk.placed_align : 65536;
    size = (size + align - 1) & ~(align - 1);
    if ((HEAP_BASE & (align - 1)) || size > HEAP_MAX) {
        if (say)
            LOG("[vk] heap placement: %llx / %llu MB doesn't fit (alignment %llu)\n", (unsigned long long)HEAP_BASE,
                (unsigned long long)(size >> 20), (unsigned long long)align);
        return false;
    }
    return true;
}

bool vk_heap_place(uint64_t size) {
#ifdef __ANDROID__
    extern void vk_async_drain(void);
    vk_async_drain();  // (the render thread idle: vulkan/async.c)
#endif
    if (!size) return false;
    vk_wait_ready();
    if (gmem_buf) return true;
    // Not placed: the heap stays CPU memory copied for the GPU, and the vertex cache and the texture checks need the
    // OS's write tracking - vk_exec_init turns it on only without placed memory at all, so a Turnip that has it but
    // isn't an Adreno 8xx (Automatic) had neither: every vertex and index buffer copied each frame, ~150 MB, 7-9 fps
    // on an Adreno 730 (issue #31). A page not tracked yet counts as written, so turning it on late is safe.
#define NOT_PLACED() (atomic_store_explicit(&heap_place_done, true, memory_order_release), gcopy_mode ? plat_write_tracking_enable(HEAP_BASE, HEAP_BASE + HEAP_MAX) : (void)0, false)
    // Without placed maps, the same through an exported file (VK_KHR_external_memory_fd, a dma-buf) mapped at the heap's
    // address by mmap (after legendszaonandroid's VULKAN_BACKEND.md, MIT; memfd_probe.c tests it): Mali and Xclipse
    // have neither the placed map nor the import, and their CPU copies with write tracking were slow and ran the
    // process out of memory mappings (#196). Off unless the start screen's Driver compatibility turns it on
    // (g_settings.heap_file) - untried on a Mali yet (the import there lost the menus' text and ran out of memory, #44
    // #118); on the POCO's Turnip, forced in place of the placed map, the world played as with it (2026-11-03).
    // LARECOMP_VK_MEMFD=1 / 0: on / off whatever the setting.
    if (!heap_place_asked(size, true)) return NOT_PLACED();
    bool memfd = vk_heap_file_asked();
    uint64_t align = g_vk.placed_align > 65536 ? g_vk.placed_align : 65536;
    size = (size + align - 1) & ~(align - 1);
    VkExternalMemoryBufferCreateInfo ebi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = memfd ? &ebi : NULL, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};  // (ubo_direct + indirect)
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    // The exported file's kind: opaque first, a dma-buf where the opaque one takes no host-visible coherent memory (the
    // Xclipse 530's driver, #234) - or first with LARECOMP_VK_MEMFD_DMABUF=1 (a test)
    VkExternalMemoryHandleTypeFlagBits ht = memfd && g_vk.mem_dmabuf && getenv("LARECOMP_VK_MEMFD_DMABUF")
                                                ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkBuffer buf;
    VkMemoryRequirements mr;
    int type;
    const VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (;;) {
        ebi.handleTypes = ht;
        VkResult cr = vkCreateBuffer(g_vk.dev, &bi, NULL, &buf);
        if (cr != VK_SUCCESS) {
            // Said, not silent: on the Mali-G720 / G78 / G68 the setting was on and the heap went back to CPU copies
            // with no line (#264 #277 #256 #268) - the buffer refused, the only quiet way out. The driver's limits
            // with it; an opaque file refused tries a dma-buf.
            VkPhysicalDeviceMaintenance4Properties m4 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES};
            VkPhysicalDeviceMaintenance3Properties m3 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES, .pNext = &m4};
            VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &m3};
            vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
            LOG("[vk] heap placement: the %llu MB buffer refused (%d%s; the driver's largest buffer %llu MB, allocation "
                "%llu MB)\n", (unsigned long long)(size >> 20), cr,
                !memfd ? "" : ht == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT ? ", a dma-buf" : ", an exported file",
                (unsigned long long)(m4.maxBufferSize >> 20), (unsigned long long)(m3.maxMemoryAllocationSize >> 20));
            if (memfd && g_vk.mem_dmabuf && ht != VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
                ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
                continue;
            }
            return NOT_PLACED();
        }
        vkGetBufferMemoryRequirements(g_vk.dev, buf, &mr);
        type = -1;  // host-visible and coherent (the CPU writes, the GPU reads and writes); cached when there is one
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
            if (!(mr.memoryTypeBits & (1u << i)) || (f & need) != need) continue;
            if (type < 0 || (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) type = (int)i;
            if (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) break;
        }
        if (type >= 0 || !memfd || !g_vk.mem_dmabuf || ht == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) break;
        LOG("[vk] game memory through a shared file: the opaque file takes memory types 0x%x, none the CPU can use - "
            "trying a dma-buf\n", mr.memoryTypeBits);
        vkDestroyBuffer(g_vk.dev, buf, NULL);
        ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    }
    {   // LARECOMP_VK_MEMFD_TYPE=<n> (a test): the exported file's memory type - which one a driver gives a map the CPU
        // runs fast in and the GPU sees, memfd_probe.c tells
        const char *e = getenv("LARECOMP_VK_MEMFD_TYPE");
        if (memfd && e && atoi(e) >= 0 && (uint32_t)atoi(e) < mp.memoryTypeCount && (mr.memoryTypeBits & (1u << atoi(e)))) type = atoi(e);
    }
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkExportMemoryAllocateInfo exi = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .handleTypes = ht};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = memfd ? &exi : NULL,
                               .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)type};
    VkResult r = type < 0 ? VK_ERROR_FEATURE_NOT_PRESENT : vkAllocateMemory(g_vk.dev, &ai, NULL, &mem);
    if (r == VK_SUCCESS) r = vkBindBufferMemory(g_vk.dev, buf, mem, 0);
    void *p = NULL;
    if (r == VK_SUCCESS && memfd) {  // (the file mapped over the heap's anonymous pages; the map keeps it open)
        int fd = -1;
        VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = mem, .handleType = ht};
        r = vkGetMemoryFdKHR(g_vk.dev, &gi, &fd);
        if (r == VK_SUCCESS) {
            p = mmap((void *)(uintptr_t)HEAP_BASE, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
            if (p == MAP_FAILED) p = NULL, r = VK_ERROR_MEMORY_MAP_FAILED;
            close(fd);
        }
    } else if (r == VK_SUCCESS) {
        VkMemoryMapPlacedInfoEXT pl = {.sType = VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = (void *)(uintptr_t)HEAP_BASE};
        VkMemoryMapInfoKHR mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pl, .flags = VK_MEMORY_MAP_PLACED_BIT_EXT,
                                 .memory = mem, .offset = 0, .size = VK_WHOLE_SIZE};
        r = vkMapMemory2KHR(g_vk.dev, &mi, &p);
    }
    if (r != VK_SUCCESS || p != (void *)(uintptr_t)HEAP_BASE) {
        // (memory types the buffer takes: with an exported file on an Xclipse 530 none of them was host-visible and
        // coherent, -8, #234)
        LOG("[vk] heap placement failed (%d, mapped at %p, type %d, the buffer's memory types 0x%x%s): shader global memory "
            "through CPU copies\n", r, p, type, mr.memoryTypeBits, memfd ? ht == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT ? ", a dma-buf" : ", an exported file" : "");
        if (mem) vkFreeMemory(g_vk.dev, mem, NULL);  // (freeing a placed map unmaps it: the window gets its pages back)
        if (p == (void *)(uintptr_t)HEAP_BASE) plat_reset_guest(HEAP_BASE, HEAP_BASE + size);
        vkDestroyBuffer(g_vk.dev, buf, NULL);
        return NOT_PLACED();
    }
    gmem_buf = buf;
    gmem_mem = mem;
    gmem_size = size;
    gmem_placed = true;
    gcopy_mode = false;
    gwin_mode = size > g_vk.props.limits.maxStorageBufferRange && !getenv("LARECOMP_VK_NO_GWIN");
    atomic_store_explicit(&heap_place_done, true, memory_order_release);
    LOG("[vk] guest heap %llu MB is GPU memory (%s at %llx, memory type %d, flags 0x%x, storage range %llu MB)%s\n",
        (unsigned long long)(size >> 20), !memfd ? "placed" : ht == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT ? "a dma-buf mapped" : "an exported file mapped", (unsigned long long)HEAP_BASE, type,
        (unsigned)mp.memoryTypes[type].propertyFlags,
        (unsigned long long)(g_vk.props.limits.maxStorageBufferRange >> 20), gwin_mode ? "; draws reach global memory through windows" : "");
    return true;
}
#undef NOT_PLACED
#endif

static VkDescriptorBufferInfo gmem_info(void) {
    static int off = -1;
    if (off < 0) off = getenv("LARECOMP_VK_NO_GMEM") != NULL || !g_vk.host_import;
    uint64_t want = (kernel_heap_size() + 0xFFFF) & ~0xFFFFull;
    if (want > HEAP_MAX) want = HEAP_MAX;
    if (!off && want > gmem_size && !gmem_import(want)) {
        LOG("[vk] guest heap import failed (%llu MB): shader global memory reads return zero\n", (unsigned long long)(want >> 20));
        off = 1;
    }
#ifdef __ANDROID__
    if (gmem_buf) {  // (a storage buffer's range is limited: 2 GB on Adreno; the heap may be larger)
        uint64_t range = gmem_size < g_vk.props.limits.maxStorageBufferRange ? gmem_size : g_vk.props.limits.maxStorageBufferRange & ~3ull;
        return (VkDescriptorBufferInfo){gmem_buf, 0, range};
    }
#endif
    if (gmem_buf) return (VkDescriptorBufferInfo){gmem_buf, 0, gmem_size};
    static uint32_t zero[1024];
    VkSpan s = vk_transient_copy(zero, sizeof zero, 256);
    return (VkDescriptorBufferInfo){s.buf, s.off, sizeof zero};
}

// Compute dispatches that use global memory: the imported heap is host memory across PCIe on a discrete GPU, and a
// shader storing to it in a loop crawls (the little chain chomps in Madam MeowMeow's house: ~8 ms a frame on a GTX 1660
// Super and on an RTX 3080 Ti alike, which the game then waits for on its fence - 49-53 fps there on the 1660). Before
// such a dispatch its bound storage buffers (sorted, merged) are copied into a device-local buffer, the address table
// (binding GMAP_BUFFER_INDEX) tells the shader (translate.c, GLSL compute) where each range sits, loads and stores
// inside them use that copy, and a shader that stores gets the ranges copied back to the heap right after it (the
// game alternates its buffer sets per frame: the CPU isn't writing them meanwhile). Accesses outside the table use
// the heap as before. LARECOMP_VK_GMEM_FAST=0: no copy (empty table: everything goes to the heap, the old behaviour).
#define GFAST_SIZE (32ull << 20)
static VkBuffer gfast_buf;
static VmaAllocation gfast_mem;
static uint32_t gmap_tab[(GMAP_MAX + 1) * 4];  // this dispatch's table (stage_set copies it into binding 20)
// (a region of zero bytes: not allowed, and one reached vkCmdCopyBuffer about once in six validation runs on Mali-G925,
// from where isn't known: dropped and named here)
#define copy_buffer(cb, src, dst, n, regions) copy_buffer_(cb, src, dst, n, regions, __LINE__)
static void copy_buffer_(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy *regions, int line) {
    for (uint32_t i = 0; i < n; i++)
        if (!regions[i].size) {
            VkBufferCopy kept[n];
            uint32_t k = vk_copies_nonempty(regions, n, kept);
            static int told;
            if (told++ < 8) LOG("[vk] %u of %u buffer copy regions empty (exec.c:%d)\n", n - k, n, line);
            if (k) vkCmdCopyBuffer(cb, src, dst, k, kept);
            return;
        }
    vkCmdCopyBuffer(cb, src, dst, n, regions);
}

static GfastCopy gfast_back[GMAP_MAX];  // its storage buffers' copies: gfast_buf -> heap after a storing dispatch
static int gfast_n, gfast_nback;        // (gfast_n: ranges copied in, uniform buffers too)

#ifdef __ANDROID__
static VkDescriptorBufferInfo gfast_win;  // (gfast_prepare, heap placed: a window of the heap instead of a copy)
#endif

static VkDescriptorBufferInfo gfast_info(void) {
#ifdef __ANDROID__
    if ((gcopy_mode || gwin_mode) && gc_size) return (VkDescriptorBufferInfo){gc_span.buf, gc_span.off, gc_size};
    if (gfast_win.buffer) return gfast_win;
#endif
    if (!gfast_buf) {
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = GFAST_SIZE,
                                 .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &gfast_buf, &gfast_mem, NULL));
    }
    return (VkDescriptorBufferInfo){gfast_buf, 0, GFAST_SIZE};
}

#ifdef __ANDROID__
static void gwin_collect_bank(const Range *src, int count, uint64_t margin, GfastWinRange *dst, int *wn) {
    for (int i = 0; i < count; i++) {
        uint64_t a = src[i].addr, sz = src[i].size;
        if (!a || !sz || a < HEAP_BASE || a - HEAP_BASE > gmem_size || sz > gmem_size - (a - HEAP_BASE)) continue;
        uint64_t lo = (a - HEAP_BASE) & ~255ull, hi = (a - HEAP_BASE + sz + 255) & ~255ull;
        if (margin) lo = lo > margin ? (lo - margin) & ~255ull : 0;
        if (hi > gmem_size) hi = gmem_size;
        int k = (*wn)++;
        while (k > 0 && dst[k - 1].lo > lo) { dst[k] = dst[k - 1]; k--; }
        dst[k] = (GfastWinRange){lo, hi};
    }
}
#endif

static void gfast_prepare(VkCommandBuffer cb) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("LARECOMP_VK_GMEM_FAST"); on = !e || atoi(e) != 0; }
    memset(gmap_tab, 0, sizeof gmap_tab);
    gfast_n = 0;
#ifdef __ANDROID__
    gfast_win = (VkDescriptorBufferInfo){0};
    if (!gcopy_mode) gc_size = 0;  // (a draw's gsnap_prepare copy: not this dispatch's)
#endif
    gmem_info();  // (the heap import, made on first use)
    gfast_info();
    if (!on || !gmem_buf) return;
    GfastWinRange all[16 + 18];  // what is copied: uniform buffers (below) and the storage buffers
    int na = 0;
#ifdef __ANDROID__
    // The heap placed in GPU memory (vk_heap_place) is already where the GPU works best (one memory, no bus): a
    // copy of the ranges and back, with full barriers around each dispatch, only cost time (~3 ms a frame of the
    // overworld's light lists). Only its descriptor's reach is limited (maxStorageBufferRange, 2 GB on Adreno, the
    // heap is larger): include BOTH bound storage buffers and uniform buffers (nn::vfx compute shaders load UBO
    // cb8..cb15 pointers via cb0 LDG) in the table, and anchor the window on high ranges when needed.
    if (!g_vk.host_import) {
        static int add_ubuf = -1;
        if (add_ubuf < 0) {
            const char *e = getenv("LARECOMP_VK_GFAST_UBUF");
            add_ubuf = !e || atoi(e) != 0;
        }
        GfastWinRange wr[16 + 18];
        int wn = 0;
        gwin_collect_bank(st.sbuf[5], 16, 0, wr, &wn);
        if (add_ubuf) gwin_collect_bank(st.ubuf[5], 18, 0, wr, &wn);
        int wm = gfast_merge(wr, wn);
        if (!wm) {
            gmap_tab[GMAP_MAX * 4] = 0;
            return;
        }
        uint64_t base = 0, reach = 0;
        int k = gfast_win_build(wr, wm, gmem_size, g_vk.props.limits.maxStorageBufferRange,
                                g_vk.props.limits.minStorageBufferOffsetAlignment, GMAP_MAX, gmap_tab, &base, &reach);
        if (k > 0) {
            gfast_win = (VkDescriptorBufferInfo){gmem_buf, base, reach};
            return;
        }
        // No window reaches them all (a 128 MB maxStorageBufferRange, Turnip on Adreno 7xx, #824): copied below. The
        // uniform buffers past gmem_'s reach go along, read only: without them their loads read zero there, and the
        // rain and the bombs' flash ran in slow motion.
        uint64_t reach0 = g_vk.props.limits.maxStorageBufferRange & ~3ull;
        for (int i = 0; add_ubuf && i < 18; i++) {
            Range u = st.ubuf[5][i];
            if (u.size > 1u << 20) u.size = 1u << 20;  // (a constant buffer is 64 KB at most: more is a pool's rest)
            if (u.addr && u.addr >= HEAP_BASE && u.addr - HEAP_BASE + u.size > reach0) gwin_collect_bank(&u, 1, 0, all, &na);
        }
        static bool told;
        if (na && !told) {
            told = true;
            LOG("[vk] compute: buffers further apart than a storage buffer reaches (%llu MB): copied, uniform buffers too\n",
                (unsigned long long)(reach0 >> 20));
        }
    }
#endif
    GfastWinRange r[16];
    int n = 0;
    for (int i = 0; i < 16; i++) {  // heap offsets of the bound storage buffers, 256-aligned
        uint64_t a = st.sbuf[5][i].addr, sz = st.sbuf[5][i].size;
        if (!a || !sz || a < HEAP_BASE || a - HEAP_BASE + sz > gmem_size) continue;
        uint64_t lo = (a - HEAP_BASE) & ~255ull, hi = (a - HEAP_BASE + sz + 255) & ~255ull;
        if (hi > gmem_size) hi = gmem_size;
        int k = n++;
        while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }  // (insertion sort by start)
        r[k].lo = lo; r[k].hi = hi;
    }
    for (int i = 0; i < n; i++) {
        int k = na++;
        while (k > 0 && all[k - 1].lo > r[i].lo) { all[k] = all[k - 1]; k--; }
        all[k] = r[i];
    }
    int nw = gfast_merge(r, n);
    na = gfast_merge(all, na);
    GfastCopy in[GMAP_MAX];
    int nback, m = gfast_copy_build(all, na, r, nw, GFAST_SIZE, GMAP_MAX, gmap_tab, in, gfast_back, &nback);
    if (!m) return;  // (nothing, or too much: the heap as before)
    VkBufferCopy cp[GMAP_MAX];
    for (int i = 0; i < m; i++) cp[i] = (VkBufferCopy){in[i].heap, in[i].buf, in[i].size};
    if (getenv("LARECOMP_LOG_GFAST")) {  // (debug) =<shader code address hex>: that shader's first tables
        static int nlog;
        if (st.program->stages[5].code_addr == strtoull(getenv("LARECOMP_LOG_GFAST"), NULL, 16) && nlog++ < 40) {
            LOG("[gfast] cs %llx: %d ranges, %d copied back:", (unsigned long long)st.program->stages[5].code_addr, m, nback);
            for (int i = 0; i < m; i++) LOG(" %llx+%llx", (unsigned long long)(in[i].heap + HEAP_BASE), (unsigned long long)in[i].size);
            LOG("\n");
        }
    }
    if (dchain_after) { vk_full_barrier(cb); dchain_after = false; }
    copy_buffer(cb, gmem_buf, gfast_buf, (uint32_t)m, cp);
    vk_full_barrier(cb);
    gfast_n = m;
    gfast_nback = nback;
}

// Dispatches one after another with no barrier of the game's between them: NVN orders them only on
// nvnCommandBufferBarrier, so the game keeps them independent - and each full barrier around a small dispatch drains
// the GPU (from TOTKRecompAndroid: ~60 dispatches a frame there, most 1x1x1, GPU -1.3 ms). Between such dispatches no
// barrier then; the one owed after a storing dispatch comes before the next thing that isn't a dispatch, a bind or
// state. LARECOMP_VK_DISPATCH_CHAIN=0: a barrier before every dispatch, as before; LARECOMP_AB=<n>:dbar alternates.
static int dchain_env = -1;
static bool dchain_ok(void) {
    int ab = AB("dbar");
    if (ab >= 0) return ab == 1;
    if (dchain_env < 0) dchain_env = !getenv("LARECOMP_VK_DISPATCH_CHAIN") || atoi(getenv("LARECOMP_VK_DISPATCH_CHAIN")) != 0;
    return dchain_env;
}
static bool dchain_keeps(uint32_t op) {  // (records no GPU work: binds, state, the CPU's uniform updates, list jumps)
    return (op >= CMD_BIND_PROGRAM && op <= CMD_SET_RENDER_ENABLE) || op == CMD_END || op == CMD_JUMP || op == CMD_CALL ||
           op == CMD_UPDATE_UNIFORM_BUFFER || op == CMD_SET_COPY_STRIDES || op == CMD_SET_DEPTH_CLAMP ||
           op == CMD_BIND_TEXTURES_DEFERRED;
}

// After a storing dispatch: its ranges back to the heap (before anything else reads them: draws, the CPU after the fence).
static void gfast_finish(VkCommandBuffer cb) {
#ifdef __ANDROID__
    if (gfast_win.buffer) {  // (stored into the heap itself: visible to what follows)
        if (dchain_ok()) dchain_after = true;
        else vk_full_barrier(cb);
        return;
    }
#endif
    if (!gfast_n) return;
    VkBufferCopy back[GMAP_MAX];
    for (int i = 0; i < gfast_nback; i++) back[i] = (VkBufferCopy){gfast_back[i].buf, gfast_back[i].heap, gfast_back[i].size};
    vk_full_barrier(cb);
    if (gfast_nback) copy_buffer(cb, gfast_buf, gmem_buf, (uint32_t)gfast_nback, back);
    vk_full_barrier(cb);
    dchain_after = false;
    gfast_n = 0;
}

#ifdef __ANDROID__
// ---- global memory without the heap import (Android: neither the Qualcomm driver nor Turnip has
// VK_EXT_external_memory_host). Every stage then reaches global memory through the GMap table (translate.c,
// maxwell_gmem_map_all): before a draw or dispatch whose shaders access it, the storage buffers bound to their stages
// are copied by the CPU into the transient ring (on Adreno the same memory as the CPU's) and the table points there.
// What a storing shader wrote goes back to guest memory once its submission is done (gcopy_retire: from vk_transient
// before the ring reuses a chunk, and after every wait). Without this, global loads read zero: the game's text is
// drawn by a vertex shader that reads its vertices that way (nothing of it showed).
// (shadow, bseq: the arena's; pre: outside it, the range as it was when copied for the GPU - gcopy_back_changed)
typedef struct { const uint8_t *src; uint64_t addr, len, seq; uint8_t *shadow; const uint64_t *bseq; uint8_t *pre; } GcBack;
static GcBack *gc_back;
static int gc_nback, gc_back_capacity;
static pthread_mutex_t gc_lock = PTHREAD_MUTEX_INITIALIZER;

// Called with gc_lock held. Every queued entry owns a store that must reach guest memory.
static void append_writeback(GcBack entry) {
    if (gc_nback == gc_back_capacity) {
        if (gc_back_capacity > INT_MAX / 2) FATAL("too many pending GPU writebacks\n");
        int capacity = gc_back_capacity ? gc_back_capacity * 2 : 1024;
        GcBack *larger = realloc(gc_back, (size_t)capacity * sizeof *gc_back);
        if (!larger) FATAL("cannot allocate %d pending GPU writebacks\n", capacity);
        gc_back = larger;
        gc_back_capacity = capacity;
    }
    gc_back[gc_nback++] = entry;
}

// Partial overlaps stay ordered. All exact repeats in the same submission share
// the final contents of the same resident slot, even with other entries in between.
static void append_resident_writeback(GcBack entry) {
    for (int i = gc_nback - 1; i >= 0 && gc_back[i].seq == entry.seq; i--) {
        if (gc_back[i].src == entry.src && gc_back[i].addr == entry.addr &&
            gc_back[i].len == entry.len && gc_back[i].shadow == entry.shadow)
            return;
    }
    append_writeback(entry);
}

// Opt-in (LARECOMP_VK_RESIDENT_LOOKUP_CACHE=1, off by default): cache resident slot lookups and skip unchanged 4 KB
// pages during gres_sync / gcopy_retire.
static bool resident_lookup_cache_on(void) {
#ifdef __ANDROID__
    static _Atomic int cached;
    int value = atomic_load_explicit(&cached, memory_order_relaxed);
    if (!value) {
        const char *option = getenv("LARECOMP_VK_RESIDENT_LOOKUP_CACHE");
        value = option && atoi(option) ? 1 : -1;
        atomic_store_explicit(&cached, value, memory_order_relaxed);
    }
    return value > 0;
#else
    return false;
#endif
}

// One 256-byte block of the arena back into guest memory: only the 8-byte words the GPU changed (src against the
// shadow), each with a compare-and-swap that expects the shadow's value, so a word the game's threads wrote since -
// even while this runs - stays theirs. The check before (gcopy_retire: the CPU didn't write the block) and a plain
// memcpy after it left a window: a game thread writing the block in between lost that write. The ranges have a
// 4 KB margin before each bound buffer and gaps of up to 4 KB merged in (gcopy_ranges), where the game's heap keeps
// its block headers and free-list links: #401 (Mali-G1, copy mode, 0.4.9 with core turns on) hung walking a heap's
// free list that looped (main+0x4e824, a block of size x1 with alignment x2 from the list at heap+0x180), on core 2
// and in the effect system's frame start alike, after 5-20 minutes of fights with many effects. Turnip (the heap
// placed) never copies back, and never hung. LARECOMP_GA_BACK_WHOLE=1: the whole block, as before.
static void ga_back_block(uint8_t *g, const uint8_t *src, uint8_t *sh, uint64_t n) {
    static int whole = -1;
    if (whole < 0) whole = getenv("LARECOMP_GA_BACK_WHOLE") && atoi(getenv("LARECOMP_GA_BACK_WHOLE"));
    if (whole || ((uintptr_t)g & 7) || (n & 7)) {
        memcpy(g, src, n);
        return;
    }
    uint64_t *gw = (uint64_t *)g;
    const uint64_t *sw = (const uint64_t *)src, *hw = (const uint64_t *)sh;
    for (uint64_t w = 0; w < n / 8; w++) {
        uint64_t s = sw[w], expect = hw[w];
        if (s == expect) continue;  // (the GPU didn't change it: the game's, whatever it holds now)
        if (__atomic_compare_exchange_n(&gw[w], &expect, s, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
        // (the game wrote it since the check: kept. Before, this write was lost - logged, the evidence for #401)
        static int told;
        if (told < 20) {
            told++;
            LOG("[vk] arena copy-back: a word the game wrote meanwhile kept, at heap+%llx (GPU %016llx, game %016llx)\n",
                (unsigned long long)((uintptr_t)&gw[w] - HEAP_BASE), (unsigned long long)s, (unsigned long long)expect);
        }
    }
}

// Outside the arena (on a Mali whose driver offers the host import the arena is off: device.c), what a storing shader
// wrote went back as a whole-range memcpy of the copy it worked on, taken when the call was translated: every word the
// game's threads wrote since - in the 4 KB margin before each bound buffer and the gaps merged in (gcopy_ranges), where
// the game's heap keeps its block headers and free-list links - went back to its old value. #401 (Mali-G1, 0.4.10 and
// 0.4.11, Native and Recompiled alike) hung walking the heap's free list that looped, after a few minutes of fights;
// 0.4.10's fix was only in the arena, which never started on that phone. Now only the 8-byte words the GPU changed
// (src against pre, the range as it was copied) go back, each by compare-and-swap expecting pre's value: a word the game
// wrote meanwhile stays the game's (counted, the first ones logged). Unaligned ends byte by byte, the same rule.
// LARECOMP_GCOPY_WHOLE=1: the whole range, as before.
static void gcopy_back_changed(uint8_t *g, const uint8_t *src, const uint8_t *pre, uint64_t n) {
    static uint64_t kept, told;
    uint64_t k0 = kept, i = 0;
    for (; i < n && ((uintptr_t)(g + i) & 7); i++) {  // (the head, to 8-byte alignment)
        if (src[i] == pre[i]) continue;
        if (g[i] == pre[i]) g[i] = src[i]; else kept++;
    }
    for (; i + 8 <= n; i += 8) {
        uint64_t s, p;
        memcpy(&s, src + i, 8);
        memcpy(&p, pre + i, 8);
        if (s == p) continue;  // (the GPU didn't change it: the game's, whatever it holds now)
        uint64_t expect = p;
        if (__atomic_compare_exchange_n((uint64_t *)(g + i), &expect, s, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) continue;
        kept++;  // (the game wrote it since the copy: kept - the whole-range copy undid it)
        if (told < 20) {
            told++;
            LOG("[vk] copy-back: a word the game wrote meanwhile kept, at heap+%llx (GPU %016llx, game %016llx, before %016llx)\n",
                (unsigned long long)((uintptr_t)(g + i) - HEAP_BASE), (unsigned long long)s, (unsigned long long)expect,
                (unsigned long long)p);
        }
    }
    for (; i < n; i++) {  // (the tail)
        if (src[i] == pre[i]) continue;
        if (g[i] == pre[i]) g[i] = src[i]; else kept++;
    }
    static uint64_t next_log = 1;
    if (kept != k0 && kept >= next_log) {  // (1, 2, 4, 8... so far)
        next_log = kept * 2;
        LOG("[vk] copy-back: %llu game writes kept so far (the whole-range copy undid them)\n", (unsigned long long)kept);
    }
}

static void gcopy_retire(uint64_t done) {
    pthread_mutex_lock(&gc_lock);
    bool any_ready = false;
    for (int i = 0; i < gc_nback; i++)
        if (gc_back[i].seq <= done) { any_ready = true; break; }
#ifdef __ANDROID__
    bool cbwin_armed = any_ready && atomic_load_explicit(&cbwin_retire_armed, memory_order_acquire);
    if (cbwin_armed) cbwin_write_begin();
#endif
    int k = 0;
    for (int i = 0; i < gc_nback; i++) {
        if (gc_back[i].seq <= done) {
            if (!gc_back[i].shadow) {
                if (gc_back[i].pre) {
                    gcopy_back_changed((uint8_t *)(uintptr_t)gc_back[i].addr, gc_back[i].src, gc_back[i].pre, gc_back[i].len);
                    free(gc_back[i].pre);
                } else memcpy((void *)(uintptr_t)gc_back[i].addr, gc_back[i].src, gc_back[i].len);
                continue;
            }
            // (the arena: 256 bytes at a time, what the GPU changed since the last upload - the shadow - and the CPU
            // didn't: a block the CPU wrote meanwhile stays the CPU's (gres_sync uploads it); copying whole ranges
            // back undid the CPU's writes made since, for good - wrong shadows while moving)
            uint8_t *g = (uint8_t *)(uintptr_t)gc_back[i].addr, *sh = gc_back[i].shadow;
            const uint8_t *src = gc_back[i].src;
            ga_invalidate(src, gc_back[i].len);
            for (uint64_t b = 0; b < gc_back[i].len; b += 256) {
                if (resident_lookup_cache_on() && !(b & 4095) && gc_back[i].len - b >= 4096) {
                    int kk = 0;
                    while (kk < 16 && gc_back[i].bseq[b / 256 + kk] <= gc_back[i].seq) kk++;
                    if (kk == 16 && !memcmp(src + b, sh + b, 4096)) {
                        b += 4096 - 256;
                        continue;
                    }
                }
                uint64_t n = gc_back[i].len - b < 256 ? gc_back[i].len - b : 256;
                // (a block the CPU's newer data was uploaded into after this submission: the shadow is that data
                // already while the slot may not have it yet - comparing them took the slot's older bytes for the
                // GPU's and wrote them over the CPU's: the game's allocator lists looped, the game hung)
                if (gc_back[i].bseq[b / 256] > gc_back[i].seq) continue;
                _Alignas(8) uint8_t now[256];  // (read once: a later submission may be storing into the slot, and the
                memcpy(now, src + b, n);       // shadow must get the bytes that went back)
                if (!memcmp(now, sh + b, n) || memcmp(g + b, sh + b, n)) continue;  // (GPU unchanged / CPU wrote)
                ga_back_block(g + b, now, sh + b, n);
                memcpy(sh + b, now, n);
            }
        } else gc_back[k++] = gc_back[i];
    }
    gc_nback = k;
#ifdef __ANDROID__
    if (cbwin_armed) cbwin_write_end();
#endif
    pthread_mutex_unlock(&gc_lock);
}


// ---- the arena: shader global memory that stays on the GPU (LARECOMP_VK_NO_GRES=1: off)
// The copies above are taken when a draw is translated, but a compute shader's output only reaches guest memory once
// its submission is done. The game's lighting is such a case: each frame a compute dispatch writes the light list
// (~34 KB) and then over a hundred draws' fragment shaders read it - from copies made before the dispatch had run:
// no lighting on Qualcomm's driver (Turnip reads the heap itself). So every draw and dispatch reaches global memory
// through one buffer, the arena: a range a shader stores to gets a slot there for good (resident), and everything
// after it that touches that range - the dispatch itself next frame, the draws - uses the slot, in GPU order; the
// other ranges are copied per draw into the arena's ring, as before. The CPU's writes to a resident range (the game
// clearing a counter each frame) are found by comparing the range with what was last uploaded, 256 bytes at a time,
// and copied into the slot by the GPU at the start of the submission. What a shader stored also goes back to guest
// memory once its submission is done (the game reads some of it as uniform buffers, vertices, textures), and to the
// range's last-uploaded copy, so that isn't taken for the CPU's write.
typedef struct { uint64_t lo, hi; bool store, learned; uint8_t age; } GcRange;  // heap offsets, 256-aligned; learned:
                                                                                // gres_learn (age 1: the newest)
#define GA_SIZE (128ull << 20)  // (the minimum maxStorageBufferRange)
#define GA_RES (48ull << 20)    // [0, GA_RES): resident slots; the rest: the ring
#define GA_SEG (8ull << 20)
#define GA_NRES 512
typedef struct {
    uint64_t lo, hi, off, checked;
    uint8_t *shadow;
    bool live;
    uint64_t *bseq;  // (per 256 B)
    bool learned, stored;  // (made by gres_learn; a shader has stored into it: never let go)
    bool spare;            // (a learned window out of gl_learned: let go when the space runs out - ga_res_alloc)
    uint64_t dead_seq;     // (let go: its space reusable once that submission is done - ga_free)
} GaRes;
static GaRes ga_res[GA_NRES];
static int ga_nres;
static uint64_t gres_gen = 1;
static VkBuffer ga_buf;
static VmaAllocation ga_mem;
static uint8_t *ga_ptr;
static uint64_t ga_res_top, ga_head = GA_RES, ga_seg_seq[GA_SIZE / GA_SEG];
static int gres_state = -1;
static uint64_t stat_gres_res, stat_gres_sync;  // (resident ranges used, CPU-changed bytes uploaded)

// The arena's memory not coherent (Mali: its cached type 0xb; no type is both cached and coherent): what the CPU
// writes there is flushed before the next submission (ga_wrote, ga_flush_dirty), what the GPU stored is invalidated
// before the CPU reads it (ga_invalidate). Without them the GPU read copies still in the CPU's cache and the CPU took
// stale lines for the GPU's results - null pointers, doubled text (#71); 0.2.3 used the coherent type instead, which
// on Mali is uncached: the CPU's reads and writes there crawled, 2-9 fps in the world (#88, #89, #93).
#define GA_NDIRTY 64
static bool ga_noncoherent;
static struct { uint64_t lo, hi; } ga_dirty[GA_NDIRTY];
static int ga_ndirty;

static void ga_flush_dirty(void) {
    if (!ga_ndirty) return;
    VmaAllocation a[GA_NDIRTY];
    VkDeviceSize o[GA_NDIRTY], sz[GA_NDIRTY];
    for (int i = 0; i < ga_ndirty; i++) a[i] = ga_mem, o[i] = ga_dirty[i].lo, sz[i] = ga_dirty[i].hi - ga_dirty[i].lo;
    vmaFlushAllocations(g_vk.vma, (uint32_t)ga_ndirty, a, o, sz);
    ga_ndirty = 0;
}

// The CPU wrote [off, off + len) of the arena (render thread): flushed with the next submission. The ring's copies
// follow each other, so they mostly extend the last range.
static void ga_wrote(uint64_t off, uint64_t len) {
    if (!ga_noncoherent || !len) return;
    if (ga_ndirty && ga_dirty[ga_ndirty - 1].hi == off) { ga_dirty[ga_ndirty - 1].hi = off + len; return; }
    if (ga_ndirty == GA_NDIRTY) ga_flush_dirty();
    ga_dirty[ga_ndirty].lo = off, ga_dirty[ga_ndirty].hi = off + len;
    ga_ndirty++;
}

// The GPU's stores in the arena at p, once their submission is done, before the CPU reads them
static void ga_invalidate(const void *p, uint64_t len) {
    if (ga_noncoherent) vmaInvalidateAllocation(g_vk.vma, ga_mem, (VkDeviceSize)((const uint8_t *)p - ga_ptr), len);
}
static uint64_t stat_gres_fail[5];  // (fell back to the plain copies: 0 no entry/space, 1 table full, 2 ring, 3 too big;
                                     // 4 not a fall-back: a learned range left out for lack of table slots)

static bool gres_init(void) {
    if (gres_state >= 0) return gres_state;
    gres_state = 0;
    if (getenv("LARECOMP_VK_NO_GRES")) return false;
    if (g_vk.props.limits.maxStorageBufferRange < GA_SIZE) return false;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = GA_SIZE,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    // (cached: the CPU reads the GPU's stores back. Adreno's Turnip has a cached coherent type; Mali's cached one
    // isn't coherent - flushed and invalidated by hand, ga_noncoherent)
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
                                  .flags = (getenv("LARECOMP_GA_UNCACHED") ? VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                                                                           : VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT) |
                                           VMA_ALLOCATION_CREATE_MAPPED_BIT};  // (LARECOMP_GA_UNCACHED=1, a test)
    if (getenv("LARECOMP_GA_NONCOHERENT")) {  // (a test: Mali's case on an Adreno - a cached type that isn't coherent)
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
                ai.memoryTypeBits |= 1u << i;
    }
    VmaAllocationInfo inf;
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &ga_buf, &ga_mem, &inf) != VK_SUCCESS || !inf.pMappedData) {
        LOG("[vk] global memory arena: not available\n");
        return false;
    }
    ga_ptr = inf.pMappedData;
    gres_state = 1;
    VkMemoryPropertyFlags mf;
    vmaGetMemoryTypeProperties(g_vk.vma, inf.memoryType, &mf);
    ga_noncoherent = !(mf & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    LOG("[vk] global memory arena: %llu MB (what shaders store stays on the GPU), memory type %u (flags 0x%x%s)\n",
        (unsigned long long)(GA_SIZE >> 20), inf.memoryType, (unsigned)mf, ga_noncoherent ? ": flushed and invalidated" : "");
    return true;
}

// A copy's place in the arena's ring (~0: none - too big, or the ring went round within one submission)
static uint64_t ga_ring(uint64_t size) {
    size = (size + 255) & ~255ull;
    if (size > GA_SEG) return ~0ull;
    if (ga_head / GA_SEG != (ga_head + size - 1) / GA_SEG || ga_head + size > GA_SIZE - 4096) {  // (the last 4 KB: GMISS)
        ga_head = (ga_head / GA_SEG + 1) * GA_SEG;
        if (ga_head >= GA_SIZE) ga_head = GA_RES;
        uint64_t q = ga_seg_seq[ga_head / GA_SEG];
        if (q >= vk_pending_seq()) return ~0ull;
        if (q) vk_wait_seq(q);  // (the segment's last readers done)
    }
    uint64_t off = ga_head;
    ga_head += size;
    ga_seg_seq[off / GA_SEG] = vk_pending_seq();
    return off;
}

// The CPU's writes to a resident range since its last upload, into its slot (by the GPU, first thing in the
// submission: once per frame - its first submission using the range - before any of its uses; once per submission
// compared the learned ranges, hundreds of KB, ~6 times a frame with the chunked submissions: memcmp was ~8% of
// the render thread)
static void gres_sync(GaRes *e) {
    uint64_t pend = vk_pending_seq(), frame = renderer_present_count() + 1;
    if (e->checked == frame) return;
    e->checked = frame;
    const uint8_t *g = (const uint8_t *)(uintptr_t)(HEAP_BASE + e->lo);
    uint64_t len = e->hi - e->lo;
    VkCommandBuffer barrier_cb = VK_NULL_HANDLE;
    for (uint64_t b = 0; b < len;) {
        if (resident_lookup_cache_on() && !(b & 4095) && len - b >= 4096 && !memcmp(g + b, e->shadow + b, 4096)) {
            b += 4096;
            continue;
        }
        if (!memcmp(g + b, e->shadow + b, 256)) { b += 256; continue; }
        uint64_t s0 = b;
        while (b < len && memcmp(g + b, e->shadow + b, 256)) b += 256;
        VkSpan sp = vk_transient(b - s0, 256);  // (before the lock: it retires too)
        VkCommandBuffer up = vk_upload_cmd();
        if (up != barrier_cb) { vk_full_barrier(up); barrier_cb = up; }  // once per upload command buffer
        // (a write-back on another thread - a SyncWait - moves guest memory and the shadow together under the lock:
        // blocks it has made equal meanwhile aren't the CPU's. The first run of different ones now; the loop goes on
        // from its end)
        pthread_mutex_lock(&gc_lock);
        uint64_t end = b;
        while (s0 < end && !memcmp(g + s0, e->shadow + s0, 256)) s0 += 256;
        for (b = s0; b < end && memcmp(g + b, e->shadow + b, 256);) b += 256;
        uint64_t n = b - s0;
        // (the game's memory read once, the slot's copy taken from the shadow: a game write between two reads left the
        // slot with older bytes than the shadow, which the write-back took for the GPU's and put over the game's)
        memcpy(e->shadow + s0, g + s0, n);
        memcpy(sp.ptr, e->shadow + s0, n);
        for (uint64_t k = s0 / 256; k < (s0 + n + 255) / 256; k++) e->bseq[k] = pend;
        pthread_mutex_unlock(&gc_lock);
        if (!n) continue;
        VkBufferCopy cp = {sp.off, e->off + s0, n};
        copy_buffer(up, sp.buf, ga_buf, 1, &cp);
        stat_gres_sync += n;
    }
}

// The resident part's space let go (merged slots, spare learned windows - gres_learn) and taken again: a slot only
// ever took new space, and a long session filled the 48 MB - every learned window stayed resident (114 in 6 minutes
// in Hateno, #89): new ranges no longer fit, the draws fell back to plain copies and the shaders' misses went
// unlearned, the frame rate falling until the game restarted. A dead slot's space and index come back once its
// submission is done and no write-back still points into it (gc_back).
static bool ga_backs_into(uint64_t off, uint64_t len) {  // (a write-back still to come reads arena [off, off + len))
    bool any = false;
    pthread_mutex_lock(&gc_lock);
    for (int i = 0; i < gc_nback && !any; i++) {
        uint64_t s = (uint64_t)(gc_back[i].src - ga_ptr);
        any = s < off + len && off < s + gc_back[i].len;
    }
    pthread_mutex_unlock(&gc_lock);
    return any;
}
static void gres_reclaim(void) {
    uint64_t done = vk_completed_seq();
    for (int i = 0; i < ga_nres; i++) {
        GaRes *e = &ga_res[i];
        if (e->live || !e->shadow || e->dead_seq > done || ga_backs_into(e->off, e->hi - e->lo)) continue;
        free(e->shadow), free(e->bseq);
        e->shadow = NULL, e->bseq = NULL;  // (its index free: gres_get)
    }
    while (ga_nres && !ga_res[ga_nres - 1].live && !ga_res[ga_nres - 1].shadow) ga_nres--;
}

// Space for len bytes in the resident part: the top if it fits there, else the lowest gap between the slots in use
// (live, or dead but not reclaimed yet) - ~0 when none
static uint64_t ga_res_alloc(uint64_t len) {
    static uint64_t cap;  // (LARECOMP_GA_RES_MB=<n>, a test: a smaller resident part, to see it reused)
    if (!cap) { const char *e = getenv("LARECOMP_GA_RES_MB"); cap = e && atoi(e) > 0 && ((uint64_t)atoi(e) << 20) < GA_RES ? (uint64_t)atoi(e) << 20 : GA_RES; }
    len = (len + 255) & ~255ull;
    if (ga_res_top + len <= cap) { uint64_t off = ga_res_top; ga_res_top += len; return off; }
    // (out of room: the spare learned windows let go - a miss there learns it again. Not one shaders store into: its
    // write-backs still to land would look like the CPU's writes to the slot made in its place)
    for (int i = 0; i < ga_nres; i++)
        if (ga_res[i].live && ga_res[i].spare && !ga_res[i].stored) ga_res[i].live = false, ga_res[i].dead_seq = vk_pending_seq(), gres_gen++;
    gres_reclaim();
    uint64_t at = 0;
    for (;;) {  // (first fit: the slots in use sorted by place, a gap before each)
        uint64_t next = ~0ull, end = 0;
        for (int i = 0; i < ga_nres; i++) {
            GaRes *e = &ga_res[i];
            if (!e->live && !e->shadow) continue;
            uint64_t eo = e->off, ee = e->off + ((e->hi - e->lo + 255) & ~255ull);
            if (ee > at && eo < next) next = eo, end = ee;
        }
        if (next == ~0ull) {  // (nothing in use from here on: up to the resident part's end)
            if (at + len > cap) return ~0ull;
            if (at + len > ga_res_top) ga_res_top = at + len;
            return at;
        }
        if (next >= at + len) return at;
        at = end;
    }
}

// The live resident entry covering heap [lo, hi); create: else a new one for it (and any it overlaps)
static bool gres_in_draw;  // (draw_ past begin_pass: a merge would end the draw's own pass - refused, the plain copies instead)
static GaRes *gres_get(uint64_t lo, uint64_t hi, bool create) {
    for (int i = 0; i < ga_nres; i++)
        if (ga_res[i].live && ga_res[i].lo <= lo && hi <= ga_res[i].hi) return &ga_res[i];
    if (!create) return NULL;
    uint64_t ulo = lo, uhi = hi;
    int over[GA_NRES], no = 0;
    for (bool grew = true; grew;) {  // (the union of the range and the entries it overlaps)
        grew = false;
        no = 0;
        for (int i = 0; i < ga_nres; i++) {
            GaRes *e = &ga_res[i];
            if (!e->live || e->hi <= ulo || e->lo >= uhi) continue;
            over[no++] = i;
            if (e->lo < ulo) { ulo = e->lo; grew = true; }
            if (e->hi > uhi) { uhi = e->hi; grew = true; }
        }
    }
    if (no && in_pass && gres_in_draw) {
        static int told;
        if (!told++) LOG("[vk] global memory arena: a merge inside a draw's pass refused (%llx+%llx)\n", (unsigned long long)ulo,
                         (unsigned long long)(uhi - ulo));
        return NULL;
    }
    if (no && in_pass) vk_end_pass();  // (merging copies slot to slot: outside any render pass)
    uint64_t len = uhi - ulo;
    int slot = -1;
    for (int pass = 0; pass < 2 && slot < 0; pass++) {
        if (pass) gres_reclaim();
        for (int i = 0; i < ga_nres; i++) if (!ga_res[i].live && !ga_res[i].shadow) { slot = i; break; }
        if (slot < 0 && ga_nres < GA_NRES) slot = ga_nres++;
    }
    uint64_t at = slot < 0 ? ~0ull : ga_res_alloc(len);
    // (with the part full, gres_reclaim in there trims ga_nres down past this slot, still empty: the new slot was then in
    // no loop's reach, and the next one got the same space - two ranges' stores mixed, and landed in each other's memory)
    if (at != ~0ull && ga_nres <= slot) ga_nres = slot + 1;
    if (at == ~0ull) {
        static int told;
        if (!told++) LOG("[vk] global memory arena: its resident part is full (%d slots, %.1f of %llu MB in use)\n", ga_nres,
                         ga_res_top / 1048576.0, (unsigned long long)(GA_RES >> 20));
        if (slot >= 0 && slot == ga_nres - 1 && !ga_res[slot].shadow) ga_nres--;  // (the index taken back)
        return NULL;
    }
    GaRes *n = &ga_res[slot];
    uint8_t *shadow = malloc(len);
    uint64_t *bseq = calloc((len + 255) / 256, sizeof *bseq);
    if (!shadow || !bseq) { free(shadow); free(bseq); if (slot == ga_nres - 1) ga_nres--; return NULL; }
    const uint8_t *g = (const uint8_t *)(uintptr_t)(HEAP_BASE + ulo);
    *n = (GaRes){ulo, uhi, at, renderer_present_count() + 1, shadow, true, bseq};  // (synced: this frame)
    memcpy(shadow, g, len);
    memcpy(ga_ptr + n->off, shadow, len);  // (a new slot: nothing on the GPU uses it yet; the same bytes as the shadow)
    ga_wrote(n->off, len);
    if (no) {  // the overlapped slots may hold the GPU's results: into the new one, in GPU order
        VkCommandBuffer cb = vk_cmd();
        vk_full_barrier(cb);
        for (int k = 0; k < no; k++) {
            GaRes *e = &ga_res[over[k]];
            gres_sync(e);
            VkBufferCopy cp = {e->off, n->off + (e->lo - ulo), e->hi - e->lo};
            copy_buffer(cb, ga_buf, ga_buf, 1, &cp);
            n->stored |= e->stored;
            // (the shadow goes with the slot's bytes - a fresh one of guest memory called the old slot's bytes
            // uploaded, and they were written back over the game's - and the write-backs still to land move to it: on
            // the old one, landing left the new range looking written by the CPU, and the next gres_sync put those
            // bytes over newer stores. They still read the old slot, kept until then: ga_backs_into)
            pthread_mutex_lock(&gc_lock);
            uint64_t el = e->hi - e->lo, at_n = e->lo - ulo;
            memcpy(shadow + at_n, e->shadow, el);
            memcpy(bseq + at_n / 256, e->bseq, (el + 255) / 256 * sizeof *bseq);
            for (int q = 0; q < gc_nback; q++) {
                uint64_t d = (uintptr_t)gc_back[q].shadow - (uintptr_t)e->shadow;
                if (!gc_back[q].shadow || d >= el) continue;
                gc_back[q].shadow = shadow + at_n + d;
                gc_back[q].bseq = bseq + (at_n + d) / 256;
            }
            pthread_mutex_unlock(&gc_lock);
            e->live = false, e->dead_seq = vk_pending_seq();  // (its space and index back once that's done: gres_reclaim)
        }
        vk_full_barrier(cb);
        dchain_after = false;
    }
    gres_gen++;
    return n;
}

// This draw's / dispatch's ranges through the arena: false - not possible here, the plain copies instead
// Learned ranges: shaders also reach global memory through pointers, outside the storage buffers bound to them -
// the lighting's draws read the light count, next to a light list a compute dispatch writes, without having the list
// bound (~950k reads a frame, all zero: a dark scene). The shaders record such misses (gmiss, at the arena's end); a
// miss inside a resident range makes that range part of every table from then on, pointing at its slot.
// (2026-12-11, #674) 32, was 16: Mali logs (a G925's, a G720's for 2 h) learned the same ~30 windows over and over -
// 150 and 204 times, each time after a draw read zeros there. The table takes only what its slots leave (gres_prepare:
// newest first), so more of them costs no failed draws; the arena holds them (up to 320 KB each, 128 MB).
#define GL_MAX 32
static GcRange gl_learned[GL_MAX];
static int gl_n;

// (#607) The learned windows near a new one joined into one slot, so one table entry: a Mali-G615's lighting learned
// ~20 windows of 320 KB in two clusters (0x97740000-0x97c10000, 0x9e4e0000-0x9ec30000), more than the 32 entries
// left them with the draws' own ranges - some always out, the scene dark with only what glows, whichever were out.
// [*lo, *hi) widened over the live learned slots within GL_JOIN_GAP of it, while the whole stays within GL_JOIN_SPAN
// and covers no other resident slot (a range shaders store to stays as it is); gres_get then merges them. Each slot
// is compared with guest memory once a frame (gres_sync), so the span is capped. LARECOMP_GL_JOIN=0: off (a test).
// The number joined, 0: none.
#define GL_JOIN_GAP (1ull << 20)
#define GL_JOIN_SPAN (8ull << 20)
static int gl_join(uint64_t *lo, uint64_t *hi) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("LARECOMP_GL_JOIN"); on = !e || atoi(e) != 0; }
    if (!on) return 0;
    int joined = 0;
    for (bool grew = true; grew;) {
        grew = false;
        for (int i = 0; i < ga_nres; i++) {
            GaRes *e = &ga_res[i];
            if (!e->live || !e->learned || (e->lo >= *lo && e->hi <= *hi)) continue;
            uint64_t gap = e->hi <= *lo ? *lo - e->hi : e->lo >= *hi ? e->lo - *hi : 0;
            uint64_t nlo = e->lo < *lo ? e->lo : *lo, nhi = e->hi > *hi ? e->hi : *hi;
            if (gap > GL_JOIN_GAP || nhi - nlo > GL_JOIN_SPAN) continue;
            bool other = false;  // (a slot not learned in between: left as it is)
            for (int k = 0; k < ga_nres && !other; k++) {
                GaRes *f = &ga_res[k];
                other = f->live && !f->learned && f->lo < nhi && nlo < f->hi;
            }
            if (other) continue;
            *lo = nlo, *hi = nhi;
            joined++;
            grew = true;
        }
    }
    return joined;
}

static void gres_learn(uint32_t off) {
    for (int i = 0; i < gl_n; i++)
        if (gl_learned[i].lo <= off && off < gl_learned[i].hi) {
            // (#607: a miss inside a window already learned - one the table had no room for, left out at the oldest
            // end: the lighting read zeros there for as long as the set of windows stayed the same, a black scene with
            // only what glows on a Mali-G615 after a shrine. It goes to the newest end, into the next tables.)
            if (i < gl_n - 1) {
                GcRange t = gl_learned[i];
                memmove(gl_learned + i, gl_learned + i + 1, sizeof gl_learned[0] * (size_t)(gl_n - 1 - i));
                gl_learned[gl_n - 1] = t;
                static unsigned logs;
                if (logs++ < 20)
                    LOG("[vk] global memory: shaders reach heap %x in a learned window left out of their tables - %llx+%llx "
                        "back to the front\n", off, (unsigned long long)t.lo, (unsigned long long)(t.hi - t.lo));
            }
            return;
        }
    GaRes *in = NULL;
    for (int i = 0; i < ga_nres && !in; i++)
        if (ga_res[i].live && ga_res[i].lo <= off && off < ga_res[i].hi) in = &ga_res[i];
    if (in) in->spare = false;
    if (!in) {  // (data the CPU writes, reached by pointer - the lights' parameters, objects' data: resident too, a
                // window around it between the ranges already resident - 64 KB before, 256 KB after: the objects'
                // data grows upward as the game allocates (walking around: a miss, and wrong shadows, for every
                // 16 KB until learned); gres_sync keeps it current)
        uint64_t base = off & ~0xFFFFull;
        uint64_t lo = base > 0x10000 ? base - 0x10000 : 0, hi = base + 0x40000;
        if (hi > HEAP_MAX) hi = HEAP_MAX;
        for (int i = 0; i < ga_nres; i++) {
            GaRes *e = &ga_res[i];
            if (!e->live) continue;
            if (e->hi <= off && e->hi > lo) lo = e->hi;
            if (e->lo > off && e->lo < hi) hi = e->lo;
        }
        if (hi <= lo) return;
        uint64_t wlo = lo, whi = hi;
        int joined = gl_join(&lo, &hi);
        if (!(in = gres_get(lo, hi, true)) && joined) joined = 0, in = gres_get(wlo, whi, true);  // (no room for the whole: alone)
        if (!in) return;
        in->learned = true;
        in->spare = false;
        if (joined) {  // (their entries: the one slot's now)
            int k = 0;
            for (int i = 0; i < gl_n; i++)
                if (!(in->lo <= gl_learned[i].lo && gl_learned[i].hi <= in->hi)) gl_learned[k++] = gl_learned[i];
            gl_n = k;
            static unsigned logs;
            if (logs++ < 40)
                LOG("[vk] global memory: learned window at heap %x joined with %d near it - %llx+%llx, one table entry\n", off,
                    joined, (unsigned long long)in->lo, (unsigned long long)(in->hi - in->lo));
        }
    }
    if (gl_n == GL_MAX) {  // (the oldest out - its window a spare, if only learning made it: ga_res_alloc)
        for (int i = 0; i < ga_nres; i++) {
            GaRes *e = &ga_res[i];
            if (e->live && e->learned && !e->stored && e->lo == gl_learned[0].lo && e->hi == gl_learned[0].hi) e->spare = true;
        }
        memmove(gl_learned, gl_learned + 1, sizeof gl_learned[0] * --gl_n);
    }
    gl_learned[gl_n++] = (GcRange){in->lo, in->hi};
    LOG("[vk] global memory: shaders reach heap %x outside their tables - %llx+%llx goes in every table\n", off,
        (unsigned long long)in->lo, (unsigned long long)(in->hi - in->lo));
}

// Load-only arena copies are immutable until their submission retires. Compare against that exact copy;
// no assumption that guest memory remains unchanged between draws.
static uint64_t ga_load_copy(uint64_t at, uint64_t size) {
    static struct { uint64_t at, size, off, seq, gen; bool valid; } cache[64];
    static int reuse = -1;
    if (reuse < 0) { const char *e = getenv("LARECOMP_GCOPY_REUSE"); reuse = !e || atoi(e) != 0; }
    uint64_t seq = vk_pending_seq();
    unsigned slot = (unsigned)((at >> 8) ^ (size >> 8)) & 63;
    const uint8_t *src = (const uint8_t *)(uintptr_t)(HEAP_BASE + at);
    if (reuse && cache[slot].valid && cache[slot].seq == seq && cache[slot].gen == gcopy_gen &&
        cache[slot].at == at && cache[slot].size == size && !memcmp(ga_ptr + cache[slot].off, src, size))
        return cache[slot].off;
    uint64_t off = ga_ring(size);
    if (off == ~0ull) return off;
    memcpy(ga_ptr + off, src, size);
    ga_wrote(off, size);
    cache[slot].at = at; cache[slot].size = size; cache[slot].off = off;
    cache[slot].seq = seq; cache[slot].gen = gcopy_gen; cache[slot].valid = true;
    return off;
}

// The plan and its emission look up the same starts for thousands of draws. Both the containing
// slot and the end of a gap stay valid until a resident slot is created, merged or released.
typedef struct { uint64_t at, end, gen; GaRes *slot; } GaLookup;
static const GaLookup *gres_lookup(uint64_t at) {
    static GaLookup cache[256];
    GaLookup *hit = &cache[((at >> 8) ^ (at >> 18) ^ (at >> 28)) & 255];
    if (resident_lookup_cache_on() && hit->end && hit->gen == gres_gen && hit->at == at) return hit;
    *hit = (GaLookup){at, UINT64_MAX, gres_gen, NULL};
    for (int k = 0; k < ga_nres; k++) {
        GaRes *e = &ga_res[k];
        if (!e->live) continue;
        if (e->lo <= at && at < e->hi) {
            hit->slot = e;
            hit->end = e->hi;
            break;
        }
        if (e->lo > at && e->lo < hit->end) hit->end = e->lo;
    }
    return hit;
}

// The table entries a load range takes (gres_prepare: its resident parts and the gaps between them, one each)
static int gres_need(uint64_t lo, uint64_t hi) {
    int n = 0;
    for (uint64_t at = lo; at < hi; n++) {
        uint64_t end = gres_lookup(at)->end;
        at = end < hi ? end : hi;
    }
    return n;
}

// The accesses outside the tables lately (the shaders' notes at the arena's end): learned, and logged with LARECOMP_GMISS.
// Called before a draw's render pass opens and before a dispatch: a window joined with the learned ones near it (gl_join)
// is a merge, copied slot to slot outside any pass. From inside draw_ (0.9.0, 0.9.1) it ended the pass and the draw was
// recorded outside any: a null read in Turnip's vkCmdDraw on an Adreno 650, opening the inventory (#831).
static void gres_learn_misses(void) {
    if (!maxwell_gmem_miss_log || !gres_init()) return;
    static uint64_t calls, last_frame;
    if (++calls % 256 == 0 && renderer_present_count() - last_frame >= 30) {
        last_frame = renderer_present_count();
        static int logit = -1;
        if (logit < 0) logit = getenv("LARECOMP_GMISS") != NULL;
        uint32_t *w = (uint32_t *)(ga_ptr + (uint64_t)GMISS_WORD * 4);
        ga_invalidate(w, 4096);
        uint32_t cnt = __atomic_load_n(&w[0], __ATOMIC_RELAXED);
        if (cnt) {
            char b[1024];
            int o = 0, ns = 0;
            uint32_t seen[64];
            for (uint32_t i = 0; i < cnt && i < 64; i++) {
                uint32_t a = w[1 + i] & ~255u;
                bool dup = false;
                for (int k = 0; k < ns; k++) dup |= seen[k] == a;
                if (dup) continue;
                seen[ns++] = a;
                if (o < 980) o += snprintf(b + o, sizeof b - o, " %x", w[1 + i]);
                gres_learn(w[1 + i]);
            }
            if (logit) LOG("[gmiss] frame %llu: %u accesses outside the tables, at:%s\n", (unsigned long long)last_frame, cnt, b);
            w[0] = 0;
            ga_wrote((uint64_t)GMISS_WORD * 4, 4);
        }
    }
}

static bool gres_prepare(const GcRange *r, int m, bool store) {
    if (!gres_init()) return false;
    {   // LARECOMP_GMISS: the arena's state every ~5 s
        static uint64_t last;
        if (getenv("LARECOMP_GMISS") && renderer_present_count() - last >= 300) {
            last = renderer_present_count();
            int live = 0;
            for (int i = 0; i < ga_nres; i++) live += ga_res[i].live;
            LOG("[gres] frame %llu: %d resident ranges (%d entries), %.1f of %llu MB, %d learned, %.1f KB synced; plain copies "
                "instead: %llu no entry/space, %llu table full, %llu ring, %llu too big; %llu learned ranges left out\n",
                (unsigned long long)last, live, ga_nres, ga_res_top / 1048576.0, (unsigned long long)(GA_RES >> 20), gl_n,
                stat_gres_sync / 1024.0, (unsigned long long)stat_gres_fail[0], (unsigned long long)stat_gres_fail[1],
                (unsigned long long)stat_gres_fail[2], (unsigned long long)stat_gres_fail[3], (unsigned long long)stat_gres_fail[4]);
            stat_gres_sync = 0;
            memset(stat_gres_fail, 0, sizeof stat_gres_fail);
        }
    }
    // The stored ranges' slots first: a later range's merge would leave an earlier one's table entry (and write-back)
    // on the slot it was copied out of (a dispatch: draws merge before the pass, gres_premerge)
    for (int i = 0; i < m; i++)
        if (r[i].store) gres_get(r[i].lo, r[i].hi, true);
    // Learned ranges take only the slots the draw's own ranges leave: a table they filled failed the whole draw over
    // to the plain copies - every range copied by the CPU, megabytes a draw. After loads (a teleport, out of a shrine)
    // the learned ranges fill up: 15 GB of copies every 2 s and 6 fps on a Mali-G925 until the game restarted (#89),
    // the same on a Mali-G720 before its crashes (#131). A learned range left out reads zero there, as before learning.
    int need[6 * 16 + GL_MAX], after[6 * 16 + GL_MAX + 1];  // (entries each range takes; the bound ones' from i on)
    after[m] = 0;
    for (int i = m - 1; i >= 0; i--) {
        need[i] = r[i].store ? 1 : gres_need(r[i].lo, r[i].hi);
        after[i] = after[i + 1] + (r[i].learned ? 0 : need[i]);
    }
    // (#607) The learned ranges that fit, newest first: by address, the low ones always won and a window learned
    // again high in the heap could stay out of every table.
    bool take[6 * 16 + GL_MAX];
    {
        int room = GMAP_MAX - after[0], want = 0, nl = 0, li[GL_MAX];
        for (int i = 0; i < m; i++) {
            take[i] = true;
            if (r[i].learned && nl < GL_MAX) want += need[i], li[nl++] = i;
        }
        if (want > room) {  // (not all of them: sorted by age, at most GL_MAX of them)
            for (int a = 1; a < nl; a++)
                for (int b = a; b > 0 && r[li[b]].age < r[li[b - 1]].age; b--) { int t = li[b]; li[b] = li[b - 1], li[b - 1] = t; }
            for (int k = 0; k < nl; k++) {
                int i = li[k];
                take[i] = need[i] <= room;
                if (take[i]) room -= need[i];
            }
        }
    }
    uint32_t tab[(GMAP_MAX + 1) * 4];
    memset(tab, 0, sizeof tab);
    int n = 0;
#define GRES_ADD(at, len, off)                                                                                        \
    do {                                                                                                               \
        if (n == GMAP_MAX) { stat_gres_fail[1]++; return false; }                                                      \
        tab[n * 4 + 0] = (uint32_t)(at);                                                                               \
        tab[n * 4 + 1] = (uint32_t)(len);                                                                              \
        tab[n * 4 + 2] = (uint32_t)((off) >> 2);                                                                       \
        n++;                                                                                                           \
    } while (0)
    for (int i = 0; i < m; i++) {
        uint64_t lo = r[i].lo, hi = r[i].hi;
        if (r[i].learned && (!take[i] || n + need[i] + after[i + 1] > GMAP_MAX) && AB("glskip") != 0) {
            stat_gres_fail[4]++;
            continue;
        }
        if (r[i].store) {  // a storing shader's bound ranges: resident from now on
            GaRes *e = gres_get(lo, hi, true);
            if (!e) { stat_gres_fail[0]++; return false; }
            e->stored = true;
            gres_sync(e);
            GRES_ADD(lo, hi - lo, e->off + (lo - e->lo));
            stat_gres_res++;
            // and back into guest memory once done, as on Turnip (where the GPU writes the heap itself): the game
            // also reads what its compute shaders wrote as uniform buffers, vertices and textures, which come from
            // guest memory (gcopy_retire, at the game's waits)
            pthread_mutex_lock(&gc_lock);
            append_resident_writeback((GcBack){ga_ptr + e->off + (lo - e->lo), HEAP_BASE + lo, hi - lo, vk_pending_seq(),
                                               e->shadow + (lo - e->lo), e->bseq + (lo - e->lo) / 256, NULL});
            pthread_mutex_unlock(&gc_lock);
            continue;
        }
        for (uint64_t at = lo; at < hi;) {  // loads: resident parts from their slots, the rest copied
            const GaLookup *lookup = gres_lookup(at);
            GaRes *in = lookup->slot;
            uint64_t next = lookup->end < hi ? lookup->end : hi;
            if (in) {
                uint64_t end = next;
                if (end < hi && n == GMAP_MAX - 1) {  // (one table slot left: copy the whole tail rather than overflow)
                    uint64_t off = ga_load_copy(at, hi - at);
                    if (off == ~0ull) { stat_gres_fail[hi - at > GA_SEG ? 3 : 2]++; return false; }
                    GRES_ADD(at, hi - at, off);
                    break;
                }
                gres_sync(in);
                GRES_ADD(at, end - at, in->off + (at - in->lo));
                stat_gres_res++;
                at = end;
                continue;
            }
            if (next < hi && n == GMAP_MAX - 1) next = hi;
            uint64_t off = ga_load_copy(at, next - at);
            if (off == ~0ull) { stat_gres_fail[next - at > GA_SEG ? 3 : 2]++; return false; }
            GRES_ADD(at, next - at, off);
            at = next;
        }
    }
#undef GRES_ADD
    tab[GMAP_MAX * 4] = (uint32_t)n;
    memcpy(gmap_tab, tab, sizeof tab);
    gc_span = (VkSpan){.buf = ga_buf, .off = 0, .ptr = ga_ptr};
    gc_size = GA_SIZE;
    return true;
}

// The shaders' miss log (binding GMISS_BUFFER_INDEX): the arena's last 4 KB, else (no arena) a scratch buffer
static VkDescriptorBufferInfo gmiss_info(void) {
    if (gres_init()) return (VkDescriptorBufferInfo){ga_buf, (uint64_t)GMISS_WORD * 4, 4096};
    static const uint32_t zero[1024];
    VkSpan sp = vk_transient_copy(zero, sizeof zero, 256);
    return (VkDescriptorBufferInfo){sp.buf, sp.off, sizeof zero};
}

static void gres_reset(void) {
    gres_gen++;
    pthread_mutex_lock(&gc_lock);
    for (int i = 0; i < gc_nback; i++) free(gc_back[i].pre);
    free(gc_back);
    gc_back = NULL;
    gc_back_capacity = 0;
    gc_nback = 0;  // (their shadow / bseq pointers and guest addresses belong to the boot being torn down)
    pthread_mutex_unlock(&gc_lock);
    for (int i = 0; i < ga_nres; i++) { free(ga_res[i].shadow); free(ga_res[i].bseq); }
    memset(ga_res, 0, sizeof ga_res);
    ga_nres = 0;
    ga_res_top = 0;
    ga_head = GA_RES;
    ga_ndirty = 0;
    gl_n = 0;
    memset(ga_seg_seq, 0, sizeof ga_seg_seq);
}

// The storage buffers of the stages in stage_mask (bit = st.sbuf index) into the ring; store: copied back later.
// The heap placed in GPU memory but larger than one storage buffer reaches (maxStorageBufferRange, 2 GB on Adreno;
// BOTW's heap is ~3 GB): a vertex or fragment shader's global loads past that read zero - BOTW's text, whose glyphs a
// vertex shader reads from a buffer ~2.7 GB into the heap, didn't show. Draws then work like gfast_prepare's window:
// the table (GMap) lists the storage buffers bound to the draw's stages (with gcopy_prepare's margin before each), all
// inside one window of the heap that starts at the first of them (GFast's descriptor: gmem_buf from that offset).
// Accesses outside the table go to the heap from its start, as before.
static void gwin_prepare(unsigned stage_mask) {
    memset(gmap_tab, 0, sizeof gmap_tab);
    gfast_n = 0;
    gc_size = 0;
    gmem_info();
    uint64_t reach = g_vk.props.limits.maxStorageBufferRange & ~3ull;
    gfast_win = (VkDescriptorBufferInfo){gmem_buf, 0, reach < gmem_size ? reach : gmem_size};
    if (!gmem_buf) return;
    GfastWinRange r[6 * 16];
    int n = 0;
    for (int s = 0; s < 6; s++) {
        if (!(stage_mask & (1u << s))) continue;
        gwin_collect_bank(st.sbuf[s], 16, 4096, r, &n);
    }
    int m = gfast_merge(r, n);
    if (!m) return;
    uint64_t base = 0, win_reach = 0;
    int k = gfast_win_build(r, m, gmem_size, g_vk.props.limits.maxStorageBufferRange,
                            g_vk.props.limits.minStorageBufferOffsetAlignment, GMAP_MAX, gmap_tab, &base, &win_reach);
    if (k > 0) gfast_win = (VkDescriptorBufferInfo){gmem_buf, base, win_reach};
}

// The heap placed (gwin_mode), a draw whose only global memory is its vertex shader's loads, a little of it: those
// ranges copied as the draw is recorded, as its constant buffers are, instead of read through the heap's window when
// the GPU runs. BOTW's text draws its glyphs from a buffer the game fills each frame: with the sync lag the CPU was
// already writing the next frame's into it, and the Game Over title showed only "ME" - other glyphs' places - until
// the game left the screen (2026-10-28). false: too much, or nothing bound (gwin_prepare then).
// (test, 2026-11-28: the rain in slow motion with the heap placed - its particles are simulated by compute dispatches
// that read and write the heap in place when the GPU runs them, late after the translation; in the copy mode they read
// a snapshot taken at translation, with the frame's constants, and the rain is right) LARECOMP_VK_CS_SNAP=1: with the
// heap placed, a storing / loading dispatch's storage ranges (64 KB .. 4 MB in all) copied at translation like
// gsnap_prepare; what it stores goes back to the heap by a GPU copy after it (cs_snap_finish).
static GcRange cs_snap_r[GMAP_MAX];
static uint64_t cs_snap_off[GMAP_MAX];
static int cs_snap_n;
static bool cs_snap_wanted(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_VK_CS_SNAP") && atoi(getenv("LARECOMP_VK_CS_SNAP"));
    return on && gwin_mode && gmem_buf;
}
static bool cs_snap_prepare(void) {
    cs_snap_n = 0;
    if (!cs_snap_wanted()) return false;
    GcRange r[16];
    int n = 0;
    for (int i = 0; i < 16; i++) {
        uint64_t a = st.sbuf[5][i].addr, sz = st.sbuf[5][i].size;
        if (!a || !sz || a < HEAP_BASE || a - HEAP_BASE + sz > gmem_size) continue;
        uint64_t lo = (a - HEAP_BASE) & ~255ull, hi = (a - HEAP_BASE + sz + 255) & ~255ull;
        if (hi > gmem_size) hi = gmem_size;
        int k = n++;
        while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }
        r[k].lo = lo; r[k].hi = hi;
    }
    int m = 0;
    uint64_t total = 0;
    for (int i = 0; i < n; i++) {
        if (m && r[i].lo <= r[m - 1].hi) { if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi; }
        else r[m++] = r[i];
    }
    for (int i = 0; i < m; i++) total += r[i].hi - r[i].lo;
    if (!m || m > GMAP_MAX || total > (4u << 20)) return false;
    memset(gmap_tab, 0, sizeof gmap_tab);
    gfast_n = 0;
    gfast_win = (VkDescriptorBufferInfo){0};
    gc_span = vk_transient(total, 256);
    uint64_t off = 0;
    for (int i = 0; i < m; i++) {
        uint64_t len = r[i].hi - r[i].lo;
        memcpy((uint8_t *)gc_span.ptr + off, (const void *)(uintptr_t)(HEAP_BASE + r[i].lo), len);
        gmap_tab[i * 4 + 0] = (uint32_t)r[i].lo;
        gmap_tab[i * 4 + 1] = (uint32_t)len;
        gmap_tab[i * 4 + 2] = (uint32_t)(off >> 2);
        cs_snap_r[i] = r[i], cs_snap_off[i] = off;
        off += len;
    }
    gc_size = total;
    gmap_tab[GMAP_MAX * 4] = (uint32_t)m;
    cs_snap_n = m;
    return true;
}
static void cs_snap_finish(VkCommandBuffer cb, bool store) {
    if (store && cs_snap_n) {
        VkBufferCopy back[GMAP_MAX];
        for (int i = 0; i < cs_snap_n; i++)
            back[i] = (VkBufferCopy){gc_span.off + cs_snap_off[i], cs_snap_r[i].lo, cs_snap_r[i].hi - cs_snap_r[i].lo};
        vk_full_barrier(cb);
        copy_buffer(cb, gc_span.buf, gmem_buf, (uint32_t)cs_snap_n, back);
        vk_full_barrier(cb);
    }
    cs_snap_n = 0;
    gc_size = 0;
}

static bool gsnap_prepare(void) {
    memset(gmap_tab, 0, sizeof gmap_tab);
    gfast_n = 0;
    gc_size = 0;
    GcRange r[16];
    int n = 0;
    for (int i = 0; i < 16; i++) {
        uint64_t a = st.sbuf[0][i].addr, sz = st.sbuf[0][i].size;
        if (!a || !sz || a < HEAP_BASE || a - HEAP_BASE + sz > gmem_size) continue;
        uint64_t lo = (a - HEAP_BASE) & ~255ull, hi = (a - HEAP_BASE + sz + 255) & ~255ull;
        if (hi > gmem_size) hi = gmem_size;
        int k = n++;
        while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }
        r[k].lo = lo; r[k].hi = hi;
    }
    int m = 0;
    uint64_t total = 0;
    for (int i = 0; i < n; i++) {
        if (m && r[i].lo <= r[m - 1].hi) { if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi; }
        else r[m++] = r[i];
    }
    for (int i = 0; i < m; i++) total += r[i].hi - r[i].lo;
    if (!m || m > GMAP_MAX || total > (64u << 10)) return false;
    gc_span = vk_transient(total, 256);
    uint64_t off = 0;
    for (int i = 0; i < m; i++) {
        uint64_t len = r[i].hi - r[i].lo;
        memcpy((uint8_t *)gc_span.ptr + off, (const void *)(uintptr_t)(HEAP_BASE + r[i].lo), len);
        gmap_tab[i * 4 + 0] = (uint32_t)r[i].lo;
        gmap_tab[i * 4 + 1] = (uint32_t)len;
        gmap_tab[i * 4 + 2] = (uint32_t)(off >> 2);
        off += len;
    }
    gc_size = total;
    gmap_tab[GMAP_MAX * 4] = (uint32_t)m;
    return true;
}

// The bound storage buffers of the stages in stage_mask as heap ranges (with gcopy_prepare's margin), sorted and merged
static int gcopy_ranges(unsigned stage_mask, bool store, GcRange *r);

// A storing draw's ranges made resident before its render pass opens (copy mode, the arena: Mali, whose shared-file heap
// fails, or LARECOMP_VK_NO_PLACED=1). gres_get merges a new range with the resident ones it overlaps by copying slot to
// slot, which needs no render pass open: inside draw_ it ended the pass, and the draw was then recorded outside any
// render pass (draw_ opens the pass before it prepares the arena). Now the pass is ended, if at all, before begin_pass;
// from then on the range is resident and needs nothing. In TOTKRecompAndroid (27be190), whose gres_get refused the merge
// instead, ~95 draws a frame took the plain copies and the light flashed every other frame on Mali.
// LARECOMP_GRES_PREMERGE=0: off.
static void gres_premerge(unsigned stage_mask) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_GRES_PREMERGE") || atoi(getenv("LARECOMP_GRES_PREMERGE"));
    if (!on || !gres_init()) return;
    GcRange r[6 * 16];
    int m = gcopy_ranges(stage_mask, true, r);
    for (int i = 0; i < m; i++) {
        if (gres_get(r[i].lo, r[i].hi, false)) continue;  // (covered already)
        bool overlaps = false;
        for (int k = 0; k < ga_nres && !overlaps; k++)
            overlaps = ga_res[k].live && ga_res[k].lo < r[i].hi && r[i].lo < ga_res[k].hi;
        if (!overlaps) continue;  // (a new slot needs no copies: gres_get makes it inside the pass too)
        if (in_pass) vk_end_pass();
        gres_get(r[i].lo, r[i].hi, true);
    }
}

static int gcopy_ranges(unsigned stage_mask, bool store, GcRange *r) {
    int n = 0;
    // a margin before each bound range (LARECOMP_GMARGIN bytes, 4 KB): the lighting's shaders read a header 0x100-0x200
    // bytes before the light list's bound address (the light count: ~950k reads a frame outside the tables - zero
    // lights, a dark scene - LARECOMP_GMISS); on Turnip the heap itself is there
    static long margin = -1;
    if (margin < 0) { const char *e = getenv("LARECOMP_GMARGIN"); margin = e ? atol(e) : 4096; }
    for (int s = 0; s < 6; s++) {
        if (!(stage_mask & (1u << s))) continue;
        for (int i = 0; i < 16; i++) {  // heap offsets, 256-aligned
            uint64_t a = st.sbuf[s][i].addr, sz = st.sbuf[s][i].size;
            if (!a || !sz || a < HEAP_BASE || a - HEAP_BASE + sz > HEAP_MAX) continue;
            uint64_t lo = (a - HEAP_BASE) & ~255ull, hi = (a - HEAP_BASE + sz + 255) & ~255ull;
            lo = lo > (uint64_t)margin ? (lo - (uint64_t)margin) & ~255ull : 0;
            int k = n++;
            while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }
            r[k] = (GcRange){lo, hi, store};
        }
    }
    int m = 0;
    for (int i = 0; i < n; i++) {  // merged (nearby bound ranges too: a table entry costs more than a small gap)
        if (m && r[i].lo <= r[m - 1].hi + 4096) { if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi; }
        else r[m++] = r[i];
    }
    if (m > GMAP_MAX) m = GMAP_MAX;
    return m;
}

static void gcopy_prepare(unsigned stage_mask, bool store) {
    memset(gmap_tab, 0, sizeof gmap_tab);
    gfast_n = 0;
#ifdef __ANDROID__
    gfast_win = (VkDescriptorBufferInfo){0};
#endif
    gc_size = 0;
    GcRange r[6 * 16];
    int m = gcopy_ranges(stage_mask, store, r);
    // The learned ranges (reached through pointers - gres_learn): newest first while table slots remain, never
    // expanding a storing range's write-back or collapsing unrelated heap regions into one multi-megabyte span.
    int gi = gl_n - 1;
    for (; gi >= 0 && m < GMAP_MAX - 2; gi--) {
        uint64_t lo = gl_learned[gi].lo, hi = gl_learned[gi].hi;
        bool covered = false;
        for (int k = 0; k < m && !covered; k++) {
            if (r[k].lo <= lo && hi <= r[k].hi) { covered = true; break; }
            if (!r[k].store && lo <= r[k].hi + 4096 && hi + 4096 >= r[k].lo) {
                if (lo < r[k].lo) r[k].lo = lo;
                if (hi > r[k].hi) r[k].hi = hi;
                covered = true;
            }
        }
        if (covered) continue;
        int k = m++;
        while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }
        r[k] = (GcRange){lo, hi, false, true, (uint8_t)(gl_n - gi)};
    }
    if (gi >= 0) stat_gres_fail[4] += (uint64_t)(gi + 1);  // (the oldest learned ones, no slot left: counted as left out)
    uint64_t total = 0;
    for (int i = 0; i < m; i++) total += (r[i].hi - r[i].lo + 255) & ~255ull;
    {   // LARECOMP_LOG_GCOPY=n: every copy of one frame in n (which stages, storing or not, the ranges) - diagnostics
        static long logn = -1;
        if (logn < 0) { const char *e = getenv("LARECOMP_LOG_GCOPY"); logn = e ? atol(e) : 0; }
        if (logn > 0 && renderer_present_count() % (uint64_t)logn == 0) {
            char b[512];
            int o = 0;
            for (int i = 0; i < m && o < 440; i++)
                o += snprintf(b + o, sizeof b - o, " %llx+%llx", (unsigned long long)r[i].lo, (unsigned long long)(r[i].hi - r[i].lo));
            LOG("[gcopy] frame %llu stages %x %s %d ranges %.1f KB:%s%s\n", (unsigned long long)renderer_present_count(),
                stage_mask, store ? "STORE" : "load", m, total / 1024.0, b, total > (64ull << 20) ? " (TOO MUCH: skipped)" : "");
        }
    }
    if (m && gres_prepare(r, m, store)) return;  // (the arena: what shaders store stays on the GPU)
    memset(gmap_tab, 0, sizeof gmap_tab);
    gc_size = 0;
    if (!m || total > (64ull << 20)) return;  // (too much: those loads read zero, as without this)
    gc_span = vk_transient(total, 256);
    gc_size = total;
    uint64_t off = 0, seq = vk_pending_seq();
    pthread_mutex_lock(&gc_lock);
    for (int i = 0; i < m; i++) {
        uint64_t len = r[i].hi - r[i].lo;
        memcpy((uint8_t *)gc_span.ptr + off, (const void *)(uintptr_t)(HEAP_BASE + r[i].lo), len);
        gmap_tab[i * 4 + 0] = (uint32_t)r[i].lo;
        gmap_tab[i * 4 + 1] = (uint32_t)len;
        gmap_tab[i * 4 + 2] = (uint32_t)(off >> 2);
        if (r[i].store && !gres_init()) {
            // (the range as it is now, kept: gcopy_retire writes back only what the GPU changed from it - #401)
            static int whole = -1;
            if (whole < 0) whole = getenv("LARECOMP_GCOPY_WHOLE") && atoi(getenv("LARECOMP_GCOPY_WHOLE"));
            uint8_t *pre = whole ? NULL : malloc(len);
            if (pre) memcpy(pre, (const uint8_t *)gc_span.ptr + off, len);
            if (!whole && !pre) FATAL("cannot preserve original GPU writeback bytes\n");
            append_writeback((GcBack){(const uint8_t *)gc_span.ptr + off, HEAP_BASE + r[i].lo, len, seq, NULL, NULL, pre});
        }
        off += (len + 255) & ~255ull;
    }
    pthread_mutex_unlock(&gc_lock);
    gmap_tab[GMAP_MAX * 4] = (uint32_t)m;
}
#endif

// ---- vertex / index cache
// Reading vertex / index data in place from the imported heap crosses PCIe for every vertex fetched on a discrete GPU
// (outdoors at 3x internal resolution on an RTX 3080 Ti: ~0.7-1.9 ms of GPU a frame; more on PCIe 3.0), and copying it
// per draw instead moves about as much onto the CPU. So each range bound for drawing gets a device-local copy, refreshed
// only where the CPU wrote since (the OS's page write tracking, plat_written_pages, asked at submission: vc_flush): one
// sequential GPU copy of the written pages in the submission's upload buffer (which completes before its draws) instead
// of fetches across the bus. Overlapping ranges are separate entries; the per-page generation keeps them all current.
// Pages the GPU writes itself (a compute dispatch's copy-back, gfast_finish) are never cached: draws over them read the
// heap in place as before, and so does everything when the OS gives no write tracking. LARECOMP_VK_VCACHE=0: off.
#define VC_PAGE 4096ull
#define VC_TAB 8192                   // entries (open addressing)
#define VC_MAX_RANGE (64ull << 20)    // larger bound ranges: read in place
// Device-local bytes kept; the least recently used go first. 768 MB normally, or a twelfth of the RAM on the
// 4 GB low-RAM path (~280 MB on a Galaxy Tab A9+ reporting 3.4 GB, 2026-11-08).
// LARECOMP_VC_BUDGET_MB=<n>: that many.
static uint64_t vc_budget(void) {
    static uint64_t b;
    if (!b) {
        const char *e = getenv("LARECOMP_VC_BUDGET_MB");
        long total_kb = 0;
        FILE *f = fopen("/proc/meminfo", "r");
        if (f) {
            if (fscanf(f, "MemTotal: %ld kB", &total_kb) != 1) total_kb = 0;
            fclose(f);
        }
        b = 768ull << 20;
        if (vk_low_ram() && total_kb && (uint64_t)total_kb * 1024 / 12 < b)
            b = (uint64_t)total_kb * 1024 / 12;
        if (e && atol(e) > 0) b = (uint64_t)atol(e) << 20;
        LOG("[vk] buffer cache: up to %llu MB on the GPU\n", (unsigned long long)(b >> 20));
    }
    return b;
}
#define VC_BUDGET vc_budget()
// (frame: the presented frame it was last drawn from. An entry drawn from in this frame or the last isn't evicted: with
// more ranges in use than the budget holds, the least recently used went every frame and came back copied whole - in
// TOTK on a Dimensity 9500 in copy mode, 5-8 GB a 2 s window, 2-3 fps. Those draws are copied per draw instead.)
typedef struct { uint64_t lo, hi, used_seq, frame; uint32_t gen, epoch; VkBuffer buf; VmaAllocation mem; bool gpu; } VcEnt;
#define VC_KEEP_FRAMES 2
static VcEnt vc_tab[VC_TAB];
static uint32_t vc_pend[VC_TAB];  // entries the pending submission draws from (vc_flush brings them up to date)
static int vc_npend;
static uint32_t *vc_page_gen;  // per heap page: the generation of its last CPU write seen (vc_gen when observed)
static uint8_t *vc_page_gpu;   // per heap page: written by the GPU
static uint32_t vc_gen = 1, vc_epoch = 1;  // (epoch: bumped when pages turn GPU-written: entries check again)
static uint64_t vc_bytes;
#define VC_DEAD 1024
static struct { VkBuffer b; VmaAllocation m; uint64_t seq; } vc_dead[VC_DEAD];
static int vc_ndead;
static int vc_on = -1;
// (profiler: draws served / read in place, bytes refreshed, write tracking queries, written pages seen, query time)
uint64_t prof_vc_hits, prof_vc_bypass, prof_vc_copied, prof_vc_queries, prof_vc_scan_pages, prof_vc_scan_ns;

static void vc_free_dead(bool all) {
    uint64_t done = vk_completed_seq();
    int k = 0;
    for (int i = 0; i < vc_ndead; i++) {
        if (!all && vc_dead[i].seq > done) { vc_dead[k++] = vc_dead[i]; continue; }
        vmaDestroyBuffer(g_vk.vma, vc_dead[i].b, vc_dead[i].m);
    }
    vc_ndead = k;
}

static bool vc_drop(VcEnt *e) {  // (freed once the submissions that may read it are done)
    if (vc_ndead == VC_DEAD) { vk_wait_seq(vk_pending_seq() - 1); vc_free_dead(false); }
    if (vc_ndead == VC_DEAD) return false;  // (all read by the pending submission: keep it)
    vc_dead[vc_ndead].b = e->buf; vc_dead[vc_ndead].m = e->mem; vc_dead[vc_ndead++].seq = e->used_seq;
    vc_bytes -= e->hi - e->lo;
    memset(e, 0, sizeof *e);
    return true;
}

// The page tables (vc_page_gen / vc_page_gpu) exist whenever the OS gives write tracking: the vertex cache and the
// texture upload checks (vk_pages_changed) share them. Each write tracking query resets the OS bits, so every query
// stamps the pages it saw written with a new generation, and each user compares against the generation it last saw.
static int pt_state = -1;  // 1: tracking, 0: none
static bool pt_init(void) {
    if (pt_state >= 0) return pt_state;
    uint64_t pg = VC_PAGE, one;
    int n = plat_written_pages(HEAP_BASE, VC_PAGE, &one, 1, &pg);  // (is there write tracking?)
    pt_state = n >= 0 && pg == VC_PAGE;
    if (!pt_state) { LOG("[vk] no page write tracking (%d, page %llu)\n", n, (unsigned long long)pg); return false; }
    vc_page_gen = calloc(HEAP_MAX / VC_PAGE, sizeof *vc_page_gen);
    vc_page_gpu = calloc(HEAP_MAX / VC_PAGE, 1);
    vc_page_gen[0] = ++vc_gen;  // (the probe took page 0's tracking)
    return true;
}

// Texture upload checks (textures.c): may guest memory [addr, addr + size) have changed since generation `since`?
// 0: no CPU write since, 1: written, -1: unknown (no tracking, outside the heap, or pages the GPU writes).
// *now: the generation to pass next time.
int vk_pages_changed(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now) {
    if (!size || addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX || !pt_init()) return -1;
    uint64_t lo = (addr - HEAP_BASE) & ~(VC_PAGE - 1), hi = (addr - HEAP_BASE + size + VC_PAGE - 1) & ~(VC_PAGE - 1);
    static uint64_t pages[4096];
    uint64_t pg = VC_PAGE;
    int n = plat_written_pages(HEAP_BASE + lo, hi - lo, pages, 4096, &pg);
    if (n < 0) return -1;
    uint32_t g = ++vc_gen;
    if (n >= 4096) for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) vc_page_gen[p] = g;
    else for (int k = 0; k < n; k++) vc_page_gen[(pages[k] - HEAP_BASE) / VC_PAGE] = g;
    *now = g;
    int changed = 0;
    for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) {
        if (vc_page_gpu[p]) return -1;
        if (vc_page_gen[p] > since) changed = 1;
    }
    return changed;
}

// Heap pages [lo, hi) (offsets) written by the GPU: never cached from now on.
static void vc_mark_gpu(uint64_t lo, uint64_t hi) {
    if (!pt_init()) return;
    for (uint64_t p = lo / VC_PAGE; p < (hi + VC_PAGE - 1) / VC_PAGE && p < HEAP_MAX / VC_PAGE; p++) vc_page_gpu[p] = 1;
    vc_epoch++;
}

// A storing shader (stage 0 / 1 / 5) may write any of its bound storage buffers.
// The last store's submission (sync lag), and LARECOMP_LOG_STORES=<frame>: that frame's storing draws and dispatches -
// the stage, its shader's code address, the submission and the storage buffers bound (where its stores may land)
static void note_gmem_store(int stage) {
    atomic_store(&g_gmem_store_seq, vk_pending_seq());
    static long at = -2;
    if (at == -2) at = getenv("LARECOMP_LOG_STORES") ? atol(getenv("LARECOMP_LOG_STORES")) : -1;
    if (at < 0 || (long)renderer_present_count() != at || !st.program) return;
    char line[700];
    int o = snprintf(line, sizeof line, "[stores] frame %ld seq %llu stage %d code %llx:", at, (unsigned long long)vk_pending_seq(),
                     stage, (unsigned long long)st.program->stages[stage].code_addr);
    for (int i = 0; i < 16 && o < (int)sizeof line - 48; i++)
        if (st.sbuf[stage][i].addr)
            o += snprintf(line + o, sizeof line - o, " sb%d %llx+%llx", i, (unsigned long long)st.sbuf[stage][i].addr,
                          (unsigned long long)st.sbuf[stage][i].size);
    LOG("%s\n", line);
}

static void vc_mark_sbufs(int stage) {
    for (int i = 0; i < 16; i++) {
        uint64_t a = st.sbuf[stage][i].addr, sz = st.sbuf[stage][i].size;
        if (a >= HEAP_BASE && sz && a - HEAP_BASE < HEAP_MAX) vc_mark_gpu(a - HEAP_BASE, a - HEAP_BASE + sz);
    }
}

static bool vcache_lookup(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (vc_on < 0) {
        const char *e = getenv("LARECOMP_VK_VCACHE");
        vc_on = !e || atoi(e) != 0;
        if (vc_on && !pt_init()) {
            LOG("[vk] vertex cache off: no page write tracking\n");
            vc_on = 0;
        }
    }
#ifdef __ANDROID__
    bool cpu_fill = !gmem_buf && atomic_load_explicit(&gcopy_mode, memory_order_relaxed);  // (Qualcomm's driver: filled from the CPU - vc_flush)
#else
    bool cpu_fill = false;
#endif
    if (!vc_on || (!gmem_buf && !cpu_fill) || size > VC_MAX_RANGE) return false;
    uint64_t lo = (addr - HEAP_BASE) & ~(VC_PAGE - 1), hi = (addr - HEAP_BASE + size + VC_PAGE - 1) & ~(VC_PAGE - 1);
    if (hi > (gmem_buf ? gmem_size : HEAP_MAX)) return false;
    uint64_t pend = vk_pending_seq(), frame = renderer_present_count();
    uint64_t h = (lo * 0x9E3779B97F4A7C15ull) ^ (hi * 0xC2B2AE3D27D4EB4Full);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (VC_TAB - 1), free_slot = ~0u, old_slot = ~0u;
    VcEnt *e = NULL;
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VC_TAB - 1)) {
        VcEnt *c = &vc_tab[slot];
        if (c->buf && c->lo == lo && c->hi == hi) { e = c; break; }
        if (!c->buf && free_slot == ~0u) free_slot = slot;
        if (c->buf && c->used_seq < pend && c->frame + VC_KEEP_FRAMES <= frame &&
            (old_slot == ~0u || c->used_seq < vc_tab[old_slot].used_seq)) old_slot = slot;
    }
    if (!e) {  // a new range: its own device-local buffer (gen 0: copied whole at the submission)
        if (vc_npend == VC_TAB) return false;
        if (vc_ndead) vc_free_dead(false);
        if (free_slot == ~0u) {
            if (old_slot == ~0u || !vc_drop(&vc_tab[old_slot])) return false;
            free_slot = old_slot;
        }
        while (vc_bytes + (hi - lo) > VC_BUDGET) {  // over budget: the least recently used entry goes
            int lru = -1;
            for (int i = 0; i < VC_TAB; i++)
                if (vc_tab[i].buf && vc_tab[i].used_seq < pend && vc_tab[i].frame + VC_KEEP_FRAMES <= frame &&
                    (lru < 0 || vc_tab[i].used_seq < vc_tab[lru].used_seq)) lru = i;
            if (lru < 0 || !vc_drop(&vc_tab[lru])) return false;
        }
        e = &vc_tab[free_slot];
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = hi - lo,
                                 .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &e->buf, &e->mem, NULL) != VK_SUCCESS) { memset(e, 0, sizeof *e); return false; }
        e->lo = lo; e->hi = hi;
        vc_bytes += hi - lo;
    }
    if (e->epoch != vc_epoch) {  // (pages turned GPU-written since: is this range one of them?)
        e->gpu = false;
        for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE && !e->gpu; p++) e->gpu = vc_page_gpu[p];
        e->epoch = vc_epoch;
    }
    if (e->gpu) { prof_vc_bypass++; return false; }
    if (e->used_seq != pend) {  // first use in this submission: brought up to date by vc_flush before it runs
        e->used_seq = pend;
        vc_pend[vc_npend++] = (uint32_t)(e - vc_tab);
    }
    e->frame = frame;
    prof_vc_hits++;
    *buf = e->buf;
    *off = addr - HEAP_BASE - lo;
    return true;
}

static int vc_pend_cmp(const void *a, const void *b) {
    uint64_t x = vc_tab[*(const uint32_t *)a].lo, y = vc_tab[*(const uint32_t *)b].lo;
    return x < y ? -1 : x > y;
}

// At submission (vk_submit_extra, before the upload buffer closes): the pages the CPU wrote in the ranges this
// submission draws from - one write tracking query per run of nearby ranges (a query costs about as much as scanning
// ~64 pages: ranges closer than that share one) - and their copies into the cache, ahead of the draws.
void vc_flush(void) {
    if (!vc_npend) return;
    qsort(vc_pend, (size_t)vc_npend, sizeof vc_pend[0], vc_pend_cmp);
    uint32_t g = ++vc_gen;
    static uint64_t pages[4096];
    uint64_t t0 = SDL_GetTicksNS();
    for (int i = 0; i < vc_npend;) {
        uint64_t lo = vc_tab[vc_pend[i]].lo, hi = vc_tab[vc_pend[i]].hi;
        int j = i + 1;
        for (; j < vc_npend && vc_tab[vc_pend[j]].lo <= hi + 64 * VC_PAGE; j++)
            if (vc_tab[vc_pend[j]].hi > hi) hi = vc_tab[vc_pend[j]].hi;
        uint64_t pg = VC_PAGE;
        int n = plat_written_pages(HEAP_BASE + lo, hi - lo, pages, 4096, &pg);
        prof_vc_queries++;
        if (n < 0 || n >= 4096) for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) vc_page_gen[p] = g;  // (all)
        else for (int k = 0; k < n; k++) vc_page_gen[(pages[k] - HEAP_BASE) / VC_PAGE] = g;
        if (n > 0) prof_vc_scan_pages += (uint64_t)n;
        i = j;
    }
    prof_vc_scan_ns += SDL_GetTicksNS() - t0;
    VkCommandBuffer cb = vk_upload_cmd();
    for (int i = 0; i < vc_npend; i++) {
        VcEnt *e = &vc_tab[vc_pend[i]];
        VkBufferCopy cp[64];
        int nc = 0;
        for (uint64_t p = e->lo / VC_PAGE; p < e->hi / VC_PAGE; p++) {
            if (e->gen && vc_page_gen[p] <= e->gen) continue;
            uint64_t o = p * VC_PAGE;
            if (nc && cp[nc - 1].srcOffset + cp[nc - 1].size == o) { cp[nc - 1].size += VC_PAGE; continue; }
            if (nc == 64) { nc = 1; cp[0] = (VkBufferCopy){e->lo, 0, e->hi - e->lo}; break; }  // (scattered: the whole range)
            cp[nc++] = (VkBufferCopy){o, o - e->lo, VC_PAGE};
        }
        if (nc && gmem_buf) copy_buffer(cb, gmem_buf, e->buf, (uint32_t)nc, cp);
        else if (nc) {  // (copy mode: no heap buffer - the written pages go through the upload ring)
            uint64_t tot = 0, o = 0;
            for (int k = 0; k < nc; k++) tot += cp[k].size;
            VkSpan sp = vk_transient(tot, 256);
            for (int k = 0; k < nc; k++) {
                memcpy((uint8_t *)sp.ptr + o, (const void *)(uintptr_t)(HEAP_BASE + cp[k].srcOffset), cp[k].size);
                cp[k].srcOffset = sp.off + o;
                o += cp[k].size;
            }
            copy_buffer(cb, sp.buf, e->buf, (uint32_t)nc, cp);
        }
        for (int k = 0; k < nc; k++) prof_vc_copied += cp[k].size;
        e->gen = g;
    }
    vc_npend = 0;
}

// Vertex / index data from the imported guest heap (renderer.m bind_guest reads g_guest_buffer the same way): the
// device-local cache above, else read in place - no per-draw copy, no index scan for the copy size. The game fences its
// CPU writes as on the Switch. Falls back to copies outside the heap or without the import; LARECOMP_VK_COPY_VERTICES=1
// forces copies.
static bool guest_direct(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    static int copy = -1;
    if (copy < 0) copy = getenv("LARECOMP_VK_COPY_VERTICES") != NULL;
    if (copy || addr < HEAP_BASE) return false;
#ifdef __ANDROID__
    if (atomic_load_explicit(&gcopy_mode, memory_order_relaxed) && !gmem_buf) return addr + size <= HEAP_BASE + HEAP_MAX && vcache_lookup(addr, size, buf, off);  // (else copied)
#endif
    if (addr + size > HEAP_BASE + gmem_size && kernel_heap_size() != gmem_tried) { gmem_tried = kernel_heap_size(); gmem_info(); }
    if (!gmem_buf || addr + size > HEAP_BASE + gmem_size) return false;
    if (vcache_lookup(addr, size, buf, off)) return true;
    *buf = gmem_buf;
    *off = addr - HEAP_BASE;
    return true;
}

static VkObjectCache compute_cache;  // (compute programs below)

static int compute_reset(void);  // (below compute_program)

// In-place reboot (device.c backend_reset; GPU idle): drain build workers first (so nothing reads HEAP_BASE across
// vkFreeMemory(gmem_mem), reads orphaned guest code, or writes stale .smeta entries across reset), then drop what
// is keyed by guest addresses (programs by code address, their pipelines, compute programs, shared copies) and the
// heap import.
static int g_present_scaled;
#ifdef __ANDROID__
static void hit_warm_reset(void);  // (hit_warm.inc)
#endif
void vk_exec_reset(void) {
    jobs_drain();
    pthread_mutex_lock(&build_done_lock);
    nstuck_shaders = 0;  // (by guest address too)
    pthread_mutex_unlock(&build_done_lock);
    g_present_scaled = -1;  // (back at the start screen: the Scaling filter's row was left greyed out by the last game image, #788)
#ifdef __ANDROID__
    vk_precompile_stop_and_drain();
    prewarm_reset();
    cw_reset();
    hit_warm_reset();
    vk_warm_budget_reset(&warm_budget);
    warm_budget_fps_frame = ~0ull;
#ifdef __ANDROID__
    mali_dclear_reset(&g_mali_dclears);
    mali_dclear_publish_count();
    mali_active_pass_reset(&g_mali_active_pass);
    mali_fs_meta_reset();
    mali_vs_meta_reset();
    mali_roaa_hint_reset();
    g_mali_pass_draws = 0;
    g_mali_pass_store_none_mask = 0;
    g_mali_last_fs_code = 0;
    g_mali_last_vs_code = 0;
    g_exec_depth = 0;
    g_mali_ct_lclear = false;
#endif
    pass_had_nonfrag_store = false;
    wb_host_barrier_pending = false;
    vk_mali_bar_reset(&g_mali_bar);
    pass_roaa_mode = VK_RP_ROAA_NONE;
    pass_subpass = 0;
    warm_burst_prev_scene = 0;
    warm_burst_until_frame = 0;
    vk_pipe_manifest_flush();
    vk_shader_pack_flush();
#endif
    vk_shader_build_report("reboot");
    int np = 0, ng = 0, kept = 0;
    for (size_t i = 0; i < prog_cache.capacity; i++) {
        Prog *p = prog_cache.entries[i].object;
        if (p) p->evict = atomic_load(&p->state) != 0;
    }
    for (size_t i = 0; i < pipe_cache.capacity; i++) {
        Pipe *pp = pipe_cache.entries[i].object;
        if (!pp) continue;
        if (atomic_load(&pp->state) == 0 && !pp->evicted) { pp->k.prog->evict = 2; kept++; continue; }
        pipe_free(pp);
        ng++;
    }
    for (size_t i = 0; i < prog_cache.capacity; i++) {
        Prog *p = prog_cache.entries[i].object;
        if (!p) continue;
        if (p->evict == 1) { prog_free(p); np++; }
        else kept++;
    }
    last_prog = NULL, last_pipeline = NULL;
    free(prog_cache.entries);
    prog_cache = (VkObjectCache){0};
    free(pipe_cache.entries);
    pipe_cache = (VkObjectCache){0};
    atomic_store(&program_keys, 0);
    atomic_store(&pipeline_keys, 0);
    int nc = compute_reset();
    LOG("[vk] reboot: %d programs, %d pipelines and %d compute programs freed (%d kept)\n", np, ng, nc, kept);
    guest_copy_flush();
    if (gmem_buf) {
        vkDestroyBuffer(g_vk.dev, gmem_buf, NULL);
        vkFreeMemory(g_vk.dev, gmem_mem, NULL);
        gmem_buf = VK_NULL_HANDLE;
        gmem_mem = VK_NULL_HANDLE;
    }
    gmem_size = gmem_tried = 0;
    g_inplace_copy = -1;  // (the next boot reads the setting again: resolve_feedback)
    cbpatch_dedupe_reset(&g_cbpatch_dedupe);
#ifdef __ANDROID__
    gwin_mode = false;
    gfast_win = (VkDescriptorBufferInfo){0};
    atomic_store_explicit(&cbwin_env, -2, memory_order_relaxed);
    atomic_store_explicit(&cbwin_snap_env, -1, memory_order_relaxed);
    atomic_store_explicit(&cbwin_retire_armed, false, memory_order_release);
    gmem_placed = false;
    gcopy_mode = !g_vk.host_import && !getenv("LARECOMP_VK_NO_GCOPY");  // (until the next heap is placed: vk_heap_place)
    atomic_store_explicit(&heap_place_done, false, memory_order_release);
    gres_reset();  // (the arena's resident ranges: keyed by the old heap's addresses)
#endif
    pthread_mutex_lock(&wb_lock);
    for (int i = 0; i < WB_SLOTS; i++) wb_ent[i].busy = false;
    pthread_mutex_unlock(&wb_lock);
    pthread_mutex_lock(&cq_lock);
    for (int i = 0; i < SUBS; i++) { cq[i].n = 0; cq[i].ts = false; }
    pthread_mutex_unlock(&cq_lock);
    for (int i = 0; i < VC_TAB; i++)  // (the vertex cache: copies of the old pages)
        if (vc_tab[i].buf) vmaDestroyBuffer(g_vk.vma, vc_tab[i].buf, vc_tab[i].mem);
    memset(vc_tab, 0, sizeof vc_tab);
    vc_npend = 0;
    vc_free_dead(true);
    vc_bytes = 0;
    if (vc_page_gpu) memset(vc_page_gpu, 0, HEAP_MAX / VC_PAGE);
    vc_epoch++;
    dchain = false;
    dchain_after = false;
    dchain_cb = VK_NULL_HANDLE;
    dchain_env = -1;
    st_defaults();
}

_Static_assert(offsetof(ShaderKey, soft_linear_rep_v) - offsetof(ShaderKey, soft_linear) == 3 * sizeof(uint64_t),
               "ShaderKey soft_linear fields must remain contiguous");

static void stage_fill_soft_linear(int stage, const ShaderInfo *si, ShaderKey *k) {
    k->soft_linear = k->soft_linear_mip = k->soft_linear_rep_u = k->soft_linear_rep_v = 0;
    if (!vk_any_format_no_linear() || !si || !si->ntex || !st.tpool || !st.spool) return;
    for (int i = 0; i < si->ntex && i < 64; i++) {
        const ShaderTexture *t_ = &si->tex[i];
        if (!t_->sampled || t_->shadow || t_->is_image ||
            (t_->type != TEXTYPE_2D && t_->type != TEXTYPE_2D_ARRAY))
            continue;
        uint64_t h = shader_texture_handle(stage, t_);
        if (!h) continue;
        uint32_t tic = h & 0xFFFFF, tsc = (uint32_t)(h >> 20) & 0xFFF;
        if (tic >= (uint32_t)st.tpool->count || tsc >= (uint32_t)st.spool->count) continue;
        const NvnSamplerDesc *sd = &((const NvnSamplerDesc *)st.spool->entries)[tsc];
        if (!(sd->mag_filter == 1 || sd->min_filter == 1 || sd->min_filter == 3 || sd->min_filter == 5)) continue;
        uint32_t wu = sd->wrap[0], wv = sd->wrap[1];
        // Emulate CLAMP/CLAMP_TO_EDGE (0, 7) and REPEAT (1); skip MIRROR* and CLAMP_TO_BORDER.
        if ((wu != 0 && wu != 1 && wu != 7) || (wv != 0 && wv != 1 && wv != 7)) continue;
        const NvnTexEntry *te = &((const NvnTexEntry *)st.tpool->entries)[tic];
        if (!te->tex) continue;
        NvnTexture *rt = naliases ? alias_read(te->tex) : te->tex;
        VkFormat tfmt = vk_sampled_format(rt, &te->view, te->has_view);
        if (tfmt == VK_FORMAT_UNDEFINED || vk_format_is_int(tfmt) || vk_format_filters_linear(tfmt)) continue;
        uint64_t bit = 1ULL << i;
        k->soft_linear |= bit;
        if (sd->min_filter > 1) k->soft_linear_mip |= bit;
        if (wu == 1) k->soft_linear_rep_u |= bit;
        if (wv == 1) k->soft_linear_rep_v |= bit;
    }
}

static void texture_info(int stage, ShaderInfo *si, int i, VkDescriptorImageInfo *out, float sc[2], uint32_t wh[2]) {
    ShaderTexture *st_ = &si->tex[i];
    uint64_t h = shader_texture_handle(stage, st_);
    VkImageView view = VK_NULL_HANDLE;
    VkSampler smp = VK_NULL_HANDLE;
    uint32_t tic = h & 0xFFFFF, tsc = (uint32_t)(h >> 20) & 0xFFF;
    sc[0] = sc[1] = 1;
    wh[0] = wh[1] = 0;
    VkFormat tfmt = VK_FORMAT_UNDEFINED;  // (the image's: vk_format_filters_linear below)
    if (h && st.tpool && tic < (uint32_t)st.tpool->count) {
        NvnTexEntry *e = &((NvnTexEntry *)st.tpool->entries)[tic];
        if (e->tex) {
            // Per-frame memo: ~2400 lookups per overworld frame recomputed the view (format / range math, cache
            // probe). The first lookup of a frame still runs vk_view (upload check); a view that may have been
            // destroyed (eviction, image re-created) bumps vk_view_gen. LARECOMP_VK_NO_TEX_MEMO=1 disables.
            extern uint32_t vk_view_gen;
            extern uint64_t vk_frame_counter(void);
            static int nomemo = -1;
            if (nomemo < 0) nomemo = getenv("LARECOMP_VK_NO_TEX_MEMO") != NULL;
            static struct { NvnTexture *tex; uint64_t vh, frame; uint32_t gen; uint8_t type, has_view; VkFormat tfmt; VkImageView view; } memo[1024];
            uint64_t vh = e->has_view ? hash_words(0, &e->view, sizeof e->view) : 0, frame = vk_frame_counter();
            uint32_t ms = (uint32_t)((((uintptr_t)e->tex >> 4) ^ vh ^ (uint64_t)st_->type * 0x9E3779B97F4A7C15ull) & 1023);
            if (!nomemo && memo[ms].tex == e->tex && memo[ms].vh == vh && memo[ms].frame == frame && memo[ms].gen == vk_view_gen &&
                memo[ms].type == st_->type && memo[ms].has_view == e->has_view) {
                view = memo[ms].view;
                tfmt = memo[ms].tfmt;
            } else {
                NvnTexture *rt = naliases ? alias_read(e->tex) : e->tex;
                view = vk_view(rt, &e->view, e->has_view, false, st_->type);
                tfmt = rt && rt->backend ? vk_sampled_format(rt, &e->view, e->has_view) : VK_FORMAT_UNDEFINED;
                memo[ms].tex = e->tex; memo[ms].vh = vh; memo[ms].frame = frame; memo[ms].gen = vk_view_gen;
                memo[ms].type = (uint8_t)st_->type; memo[ms].has_view = e->has_view; memo[ms].tfmt = tfmt; memo[ms].view = view;
            }
            renderer_texture_scale(e->tex, &sc[0], &sc[1]);
            if (e->tex == scene_up.t && stage == 1) { view = scene_up_view(e); sc[0] = scene_up.sx; sc[1] = scene_up.sy; }
            wh[0] = e->tex->width; wh[1] = e->tex->height;
            for (int k = 0; k < nfeedback; k++)
                if (e->tex == feedback_tex[k] && is_attachment_entry(e) && (st_->type == TEXTYPE_2D || st_->type == TEXTYPE_2D_ARRAY)) {
                    view = feedback_view[k];
                    TexBackend *sn = feedback_snap[k];
                    if (sn && (st_->type == TEXTYPE_2D_ARRAY || sn->layers > 1 || sn->levels > 1)) {
                        // (the entry's own levels / layers, as vk_view takes them, over the full copy)
                        const NvnTextureView *v = e->has_view ? &e->view : NULL;
                        uint32_t lv0 = v && (v->setmask & 1) ? v->base_level : 0, ly0 = v && (v->setmask & 2) ? v->min_layer : 0;
                        if (lv0 >= sn->levels) lv0 = sn->levels - 1;
                        if (ly0 >= sn->layers) ly0 = sn->layers - 1;
                        uint32_t nlv = v && (v->setmask & 1) && v->num_levels ? v->num_levels : sn->levels - lv0;
                        uint32_t nly = v && (v->setmask & 2) && v->num_layers ? v->num_layers : sn->layers - ly0;
                        if (lv0 + nlv > sn->levels) nlv = sn->levels - lv0;
                        if (ly0 + nly > sn->layers) nly = sn->layers - ly0;
                        static const VkComponentMapping idm = {0};
                        VkImageAspectFlags sa2 = sn->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : sn->aspect;
                        view = st_->type == TEXTYPE_2D_ARRAY
                             ? vk_image_view(sn, VK_IMAGE_VIEW_TYPE_2D_ARRAY, sn->format, lv0, nlv, ly0, nly, idm, sa2)
                             : vk_image_view(sn, VK_IMAGE_VIEW_TYPE_2D, sn->format, lv0, nlv, ly0, 1, idm, sa2);
                    } else if (st_->type == TEXTYPE_2D_ARRAY) view = vk_dummy_view(TEXTYPE_2D_ARRAY);
                }
        }
#ifdef __ANDROID__
        else if (stage < 2 && g_vk.mali_rp_merge_opt && in_pass && !g_mali_active_pass.read_overflow && st_->bindless) {
            g_mali_active_pass.read_overflow = true;
        }
#endif
    }
#ifdef __ANDROID__
    else if (stage < 2 && g_vk.mali_rp_merge_opt && in_pass && !g_mali_active_pass.read_overflow &&
             (st_->is_image || st_->bindless)) {
        g_mali_active_pass.read_overflow = true;
    }
#endif
    if (h && st.spool && tsc < (uint32_t)st.spool->count) {
        NvnSamplerDesc *sd = &((NvnSamplerDesc *)st.spool->entries)[tsc];
        smp = st_->shadow ? vk_sampler(sd) : vk_sampler_plain(sd);
    }
    {   // (diagnosis) LARECOMP_VS_NEAREST=1: the vertex stage's textures through a nearest, clamped sampler - the terrain
        // reads its heights there, and a seam between two tiles that closes with it comes from the filtering
        static int nearest = -1;
        static VkSampler ns;
        if (nearest < 0) nearest = getenv("LARECOMP_VS_NEAREST") != NULL;
        if (nearest && stage == 0 && !st_->shadow) {
            if (!ns) {
                VkSamplerCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST,
                                          .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                          .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                          .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                          .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 16};
                vkCreateSampler(g_vk.dev, &ci, NULL, &ns);
            }
            smp = ns;
        }
    }
    if (smp && tfmt != VK_FORMAT_UNDEFINED && h && st.spool && tsc < (uint32_t)st.spool->count) {
        // (a format the GPU doesn't filter linearly: the sampler's nearest twin - textures.c vk_format_filters_linear. A
        // depth comparison keeps its filter: Vulkan asks for a filterable format only without one, and the Xclipse mixes
        // the four results over D16, which it doesn't list as filterable: the game's soft shadow edges)
        NvnSamplerDesc *sd = &((NvnSamplerDesc *)st.spool->entries)[tsc];
        if (!(st_->shadow && sd->compare_mode) && !vk_format_filters_linear(tfmt))
            smp = vk_sampler_nearest(sd, st_->shadow);
    }
    if (!view) view = vk_dummy_view(st_->type);
    if (!smp) smp = vk_default_sampler(true);
    *out = (VkDescriptorImageInfo){smp, view, VK_IMAGE_LAYOUT_GENERAL};
}

// Writes the descriptor set of one stage. gx..gz: compute group counts (driver constants).
// pre_ii: texture descriptors already resolved by the caller (draw: fragment textures, needed earlier for the
// viewport decision), or NULL.
static float g_mirror_w;  // mirror mode's composite: its render target width (rscale[65].x; 0 otherwise)

static bool is_ubo(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; }

#ifdef __ANDROID__
typedef union { VkDescriptorBufferInfo b; VkDescriptorImageInfo i; } StageVal;
static struct { uint64_t seq, h1, h2; VkDescriptorSet ds; } ds_set_cache[4096];

static inline bool ds_is_img(VkDescriptorType t) {
    return t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
}

__attribute__((noinline)) static VkDescriptorSet stage_set_miss(VkDescriptorSetLayout layout, const Prog *p,
                                                                const DescriptorPlan *plan, const StageVal *val, int n,
                                                                uint64_t seq, uint64_t h1, uint64_t h2, uint32_t slot) {
    prof_set_miss++;
    uint64_t tw_ = prof > 0 ? plat_now_ns() : 0;
    VkDescriptorSet ds = vk_alloc_set(layout);
    VkWriteDescriptorSet w[MAX_BIND];
    int k = 0;
    for (int i = 0; i < plan->nregular; i++, k++) {
        const VkBindingInfo *b = &p->binds[plan->regular[i]];
        w[k] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type};
        if (ds_is_img(b->type)) w[k].pImageInfo = &val[k].i;
        else w[k].pBufferInfo = &val[k].b;
    }
    for (int i = 0; i < plan->ndeferred; i++, k++) {
        const VkBindingInfo *b = &p->binds[plan->deferred[i]];
        w[k] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type, .pBufferInfo = &val[k].b};
    }
    if (n) vkUpdateDescriptorSets(g_vk.dev, (uint32_t)n, w, 0, NULL);
    if (prof > 0) prof_dsw += plat_now_ns() - tw_;
    ds_set_cache[slot].seq = seq, ds_set_cache[slot].h1 = h1, ds_set_cache[slot].h2 = h2, ds_set_cache[slot].ds = ds;
    return ds;
}

// Fast stage_set (default on Android; LARECOMP_VK_FAST_SET=0 disables, LARECOMP_AB=<frames>:fastset alternates): uses
// DescriptorPlan, hashes descriptors inline without filling the 6 KB VkWriteDescriptorSet[MAX_BIND] array on the ~88%
// cache-hit path, and builds VkWriteDescriptorSet only in the noinline stage_set_miss helper.
static VkDescriptorSet stage_set_fast(Prog *p, VkDescriptorSetLayout layout, uint32_t set, int stage, ShaderInfo *si,
                                      const float *rscale_row0, const float tint[8], uint32_t gx, uint32_t gy, uint32_t gz,
                                      const VkDescriptorImageInfo *pre_ii, uint32_t *dyn, uint32_t *ndyn) {
    static int cache_off = -1;
    if (cache_off < 0) cache_off = getenv("LARECOMP_NO_SET_CACHE") != NULL;
    const DescriptorPlan *plan = &p->descriptor_plans[set];
    StageVal val[MAX_BIND];
    uint32_t dyn_bind[MAX_BIND], nd = 0;
    int n = 0, sg = stage == 1 ? 1 : 0;
    uint64_t h1 = (uint64_t)(uintptr_t)layout * 0x9E3779B97F4A7C15ull;
    uint64_t h2 = (uint64_t)(uintptr_t)layout ^ 0xC2B2AE3D27D4EB4Full;
#define DS_MIX(v) do { uint64_t v_ = (uint64_t)(v); h1 = (h1 ^ v_) * 0x100000001B3ull; h1 ^= h1 >> 29; \
                       h2 = (h2 + v_) * 0xFF51AFD7ED558CCDull; h2 ^= h2 >> 33; } while (0)
    for (int i = 0; i < plan->nregular; i++) {
        const VkBindingInfo *b = &p->binds[plan->regular[i]];
        DS_MIX(b->binding | (uint64_t)b->type << 32);
        if (ds_is_img(b->type)) {
            int ti = (int)b->binding - 32;
            float sc[2]; uint32_t wh[2];
            if (ti < si->ntex && pre_ii && ti < 64) { val[n].i = pre_ii[ti]; sc[0] = tex_sc[sg][ti][0]; sc[1] = tex_sc[sg][ti][1]; wh[0] = tex_wh[sg][ti][0]; wh[1] = tex_wh[sg][ti][1]; }
            else if (ti < si->ntex) texture_info(stage, si, ti, &val[n].i, sc, wh);
            else { val[n].i = (VkDescriptorImageInfo){vk_default_sampler(true), vk_dummy_view(TEXTYPE_2D), VK_IMAGE_LAYOUT_GENERAL}; sc[0] = sc[1] = 1; wh[0] = wh[1] = 0; }
            if (ti < 64) {
                tex_sc[sg][ti][0] = sc[0]; tex_sc[sg][ti][1] = sc[1];
                tex_wh[sg][ti][0] = wh[0]; tex_wh[sg][ti][1] = wh[1];
            }
            if (b->type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) {
                VkImageView iv = VK_NULL_HANDLE;
                if (p->fetch_n) {
                    for (int k = 0; k < p->fetch_n; k++) if (p->fetch_slot[k] == ti) iv = pass_cview_vk[p->fetch_att[k] & 7];
                } else if (ti < si->ntex) {
                    int att = vk_local_read_slot_att(p->fkey.local_read_slot, p->fkey.local_read_att, ti);
                    if (att >= 0 && att < (int)pass_ncolor) iv = pass_color_view[att];
                }
                val[n].i = (VkDescriptorImageInfo){VK_NULL_HANDLE, iv ? iv : vk_dummy_view(TEXTYPE_2D), VK_IMAGE_LAYOUT_GENERAL};
            }
            DS_MIX((uintptr_t)val[n].i.sampler); DS_MIX((uintptr_t)val[n].i.imageView); DS_MIX(val[n].i.imageLayout);
        } else if (is_ubo(b->type)) {
            uint64_t tc_ = prof > 0 ? plat_now_ns() : 0;
            val[n].b = cbuf_info(stage, si, (int)b->binding, gx, gy, gz);
            if (prof > 0) prof_cbuf += plat_now_ns() - tc_;
            if (b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
                uint32_t k = nd++;
                while (k > 0 && dyn_bind[k - 1] > b->binding) { dyn_bind[k] = dyn_bind[k - 1]; if (dyn) dyn[k] = dyn[k - 1]; k--; }
                dyn_bind[k] = b->binding;
                if (dyn) dyn[k] = (uint32_t)val[n].b.offset;
                val[n].b.offset = 0;
            }
            DS_MIX((uintptr_t)val[n].b.buffer); DS_MIX(val[n].b.offset); DS_MIX(val[n].b.range);
        } else {
            if (b->binding == GMISS_BUFFER_INDEX) val[n].b = gmiss_info();
            else val[n].b = b->binding == GFAST_BUFFER_INDEX ? gfast_info() : gmem_info();
            DS_MIX((uintptr_t)val[n].b.buffer); DS_MIX(val[n].b.offset); DS_MIX(val[n].b.range);
        }
        n++;
    }
    for (int i = 0; i < plan->ndeferred; i++) {
        const VkBindingInfo *b = &p->binds[plan->deferred[i]];
        DS_MIX(b->binding | (uint64_t)b->type << 32);
        if (b->binding == CBPATCH_BUFFER_INDEX) {
            uint64_t cbp_seq = vk_pending_seq();
            uint32_t cbp_active = 0;
            VkSpan cbp_sp;
            if (!cbpatch_lookup(&g_cbpatch_dedupe, sg, cbp_seq, &cbw_patch[sg], &cbp_active, &cbp_sp)) {
                cbp_sp = vk_transient(sizeof cbw_patch[sg], 256);
                cbpatch_commit(&g_cbpatch_dedupe, sg, cbp_seq, &cbw_patch[sg], cbp_active, cbp_sp);
            }
            val[n].b = ubo_span(cbp_sp, sizeof cbw_patch[sg]);
        } else if (b->binding == GMAP_BUFFER_INDEX) {
            val[n].b = ubo_span(gmap_copy(), sizeof gmap_tab);
        } else if (b->binding == 18) {
            static struct { uint64_t seq; int nt; float r0[4], mw; float sc[64][2]; VkSpan span; } rl[2];
            int nt = si->ntex < 64 ? si->ntex : 64;
            float r0[4] = {1, 1, 0, 0};
            if (rscale_row0) memcpy(r0, rscale_row0, 16);
            uint64_t rseq = vk_pending_seq();
            if (AB("rscache") != 0 && rl[sg].seq == rseq && rl[sg].nt == nt && rl[sg].mw == g_mirror_w &&
                !memcmp(rl[sg].r0, r0, sizeof r0) && !memcmp(rl[sg].sc, tex_sc[sg], (size_t)nt * sizeof rl[sg].sc[0])) {
                val[n].b = ubo_span(rl[sg].span, 66 * 16);
            } else {
                float rs[66][4];
                memset(rs, 0, sizeof rs);
                rs[0][0] = rs[0][1] = 1;
                if (rscale_row0) memcpy(rs[0], rscale_row0, 16);
                rs[65][0] = g_mirror_w;
                for (int t = 0; t < nt; t++) { rs[1 + t][0] = tex_sc[sg][t][0]; rs[1 + t][1] = tex_sc[sg][t][1]; }
                VkSpan rspan = copy_dedupe(sg ? DEDUPE_RSCALE_F : DEDUPE_RSCALE_V, rs, sizeof rs, 256);
                rl[sg].seq = rseq, rl[sg].nt = nt, rl[sg].mw = g_mirror_w, rl[sg].span = rspan;
                memcpy(rl[sg].r0, r0, sizeof r0);
                memcpy(rl[sg].sc, tex_sc[sg], (size_t)nt * sizeof rl[sg].sc[0]);
                val[n].b = ubo_span(rspan, sizeof rs);
            }
        } else {
            float zero[8] = {0};
            val[n].b = ubo_span(copy_dedupe(DEDUPE_TINT, tint ? tint : zero, 32, 256), 32);
        }
        if (b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) {
            uint32_t k = nd++;
            while (k > 0 && dyn_bind[k - 1] > b->binding) { dyn_bind[k] = dyn_bind[k - 1]; if (dyn) dyn[k] = dyn[k - 1]; k--; }
            dyn_bind[k] = b->binding;
            if (dyn) dyn[k] = (uint32_t)val[n].b.offset;
            val[n].b.offset = 0;
        }
        DS_MIX((uintptr_t)val[n].b.buffer); DS_MIX(val[n].b.offset); DS_MIX(val[n].b.range);
        n++;
    }
#undef DS_MIX
    if (ndyn) *ndyn = nd;
    uint64_t seq = vk_pending_seq();
    uint32_t slot = (uint32_t)(h1 ^ (h1 >> 32)) & 4095;
    if (!cache_off && ds_set_cache[slot].seq == seq && ds_set_cache[slot].h1 == h1 && ds_set_cache[slot].h2 == h2) {
        prof_set_hits++;
        return ds_set_cache[slot].ds;
    }
    return stage_set_miss(layout, p, plan, val, n, seq, h1, h2, slot);
}
#endif

// dyn / ndyn: the set's dynamic uniform buffer offsets, in binding order (its bindings of that type: compile_program)
static VkDescriptorSet stage_set(Prog *p, VkDescriptorSetLayout layout, uint32_t set, int stage, ShaderInfo *si, const float *rscale_row0,
                                 const float tint[8], uint32_t gx, uint32_t gy, uint32_t gz, const VkDescriptorImageInfo *pre_ii,
                                 uint32_t *dyn, uint32_t *ndyn) {
#ifdef __ANDROID__
    static int fast_set = -1;
    if (fast_set < 0) {
        const char *e = getenv("LARECOMP_VK_FAST_SET");
        fast_set = !e || atoi(e) != 0;
        if (!fast_set) LOG("[vk] stage_set fast path off (LARECOMP_VK_FAST_SET=0)\n");
        else if (e) LOG("[vk] stage_set fast path (plan + inline hash, deferred VkWriteDescriptorSet: LARECOMP_VK_FAST_SET)\n");
    }
    if (fast_set ? AB("fastset") != 0 : AB("fastset") == 1)
        return stage_set_fast(p, layout, set, stage, si, rscale_row0, tint, gx, gy, gz, pre_ii, dyn, ndyn);
    VkDescriptorSet ds = VK_NULL_HANDLE;  // (allocated at the end, unless this submission already wrote the same set)
#else
    VkDescriptorSet ds = vk_alloc_set(layout);
#endif
    VkWriteDescriptorSet w[MAX_BIND];
    VkDescriptorBufferInfo bi[MAX_BIND];
    VkDescriptorImageInfo ii[MAX_BIND];
    int n = 0;
    int sg = stage == 1 ? 1 : 0;
#ifdef __ANDROID__
    static int planned = -1;
    if (planned < 0) {
        const char *e = getenv("LARECOMP_VK_DESCRIPTOR_PLAN");
        planned = e && atoi(e) != 0;  // experimental: keep the measured stable path as the default
    }
    const DescriptorPlan *plan = &p->descriptor_plans[set];
#endif
#ifdef __ANDROID__
    float rs[66][4];  // (filled when the shader has the table: binding 18 below)
#else
    float rs[66][4] = {{1, 1, 0, 0}};  // ([65]: mirror mode, renderer.m)
    if (rscale_row0) memcpy(rs[0], rscale_row0, 16);
    rs[65][0] = g_mirror_w;
#endif
#ifdef __ANDROID__
    int regular_count = planned ? plan->nregular : p->nbinds;
    for (int i = 0; i < regular_count; i++) {
        VkBindingInfo *b = &p->binds[planned ? plan->regular[i] : i];
#else
    for (int i = 0; i < p->nbinds; i++) {
        VkBindingInfo *b = &p->binds[i];
#endif
        if (b->set != set) continue;
        w[n] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type};
        if ((b->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b->type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) && b->binding >= 32) {
            int ti = (int)b->binding - 32;
            float sc[2]; uint32_t wh[2];
            if (ti < si->ntex && pre_ii && ti < 64) { ii[n] = pre_ii[ti]; sc[0] = tex_sc[sg][ti][0]; sc[1] = tex_sc[sg][ti][1]; wh[0] = tex_wh[sg][ti][0]; wh[1] = tex_wh[sg][ti][1]; }
            else if (ti < si->ntex) texture_info(stage, si, ti, &ii[n], sc, wh);
            else { ii[n] = (VkDescriptorImageInfo){vk_default_sampler(true), vk_dummy_view(TEXTYPE_2D), VK_IMAGE_LAYOUT_GENERAL}; sc[0] = sc[1] = 1; wh[0] = wh[1] = 0; }
            if (ti < 64) {
                tex_sc[sg][ti][0] = sc[0]; tex_sc[sg][ti][1] = sc[1];
                tex_wh[sg][ti][0] = wh[0]; tex_wh[sg][ti][1] = wh[1];
            }
            if (b->type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) {
                VkImageView iv = VK_NULL_HANDLE;
                if (p->fetch_n) {
                    for (int k = 0; k < p->fetch_n; k++) if (p->fetch_slot[k] == ti) iv = pass_cview_vk[p->fetch_att[k] & 7];
                } else if (ti < si->ntex) {
                    int att = vk_local_read_slot_att(p->fkey.local_read_slot, p->fkey.local_read_att, ti);
                    if (att >= 0 && att < (int)pass_ncolor) iv = pass_color_view[att];
                }
                ii[n] = (VkDescriptorImageInfo){VK_NULL_HANDLE, iv ? iv : vk_dummy_view(TEXTYPE_2D), VK_IMAGE_LAYOUT_GENERAL};
            }
            w[n].pImageInfo = &ii[n];
        } else if (is_ubo(b->type) && b->binding < 17) {
            uint64_t tc_ = prof > 0 ? plat_now_ns() : 0;
            bi[n] = cbuf_info(stage, si, (int)b->binding, gx, gy, gz);
            if (prof > 0) prof_cbuf += plat_now_ns() - tc_;
            w[n].pBufferInfo = &bi[n];
        } else if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
#ifdef __ANDROID__
            if (b->binding == GMISS_BUFFER_INDEX) bi[n] = gmiss_info();
            else
#endif
            bi[n] = b->binding == GFAST_BUFFER_INDEX ? gfast_info() : gmem_info();
            w[n].pBufferInfo = &bi[n];
#ifdef __ANDROID__
            if (!gmem_buf && b->binding != GFAST_BUFFER_INDEX && b->binding != GMISS_BUFFER_INDEX) {  // (diagnostic: global memory without the heap import)
                static const void *seen[256];
                static int nseen;
                bool known = false;
                for (int k = 0; k < nseen && !known; k++) known = seen[k] == si;
                if (!known && nseen < 256) {
                    seen[nseen++] = si;
                    LOG("[vk] gmem off: stage %d shader %p %s (%d such shaders)\n", stage, (const void *)si,
                        si->uses_gmem_store ? "STORES" : "loads", nseen);
                }
            }
#endif
        } else {
            continue;  // rscale / tint: written below, once the textures (and their scales) are known
        }
        n++;
    }
#ifdef __ANDROID__
    int deferred_count = planned ? plan->ndeferred : p->nbinds;
    for (int i = 0; i < deferred_count; i++) {
        VkBindingInfo *b = &p->binds[planned ? plan->deferred[i] : i];
#else
    for (int i = 0; i < p->nbinds; i++) {
        VkBindingInfo *b = &p->binds[i];
#endif
        if (b->set != set || !is_ubo(b->type) ||
            (b->binding != 18 && b->binding != 19 && b->binding != GMAP_BUFFER_INDEX && b->binding != CBPATCH_BUFFER_INDEX)) continue;
        w[n] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = b->binding,
                                      .descriptorCount = 1, .descriptorType = b->type};
        if (b->binding == CBPATCH_BUFFER_INDEX) {  // the rows cbwin_bind took for this stage (its cbuf_info calls: above)
            uint64_t cbp_seq = vk_pending_seq();
            uint32_t cbp_active = 0;
            VkSpan cbp_sp;
            if (!cbpatch_lookup(&g_cbpatch_dedupe, sg, cbp_seq, &cbw_patch[sg], &cbp_active, &cbp_sp)) {
                cbp_sp = vk_transient(sizeof cbw_patch[sg], 256);
                cbpatch_commit(&g_cbpatch_dedupe, sg, cbp_seq, &cbw_patch[sg], cbp_active, cbp_sp);
            }
            bi[n] = ubo_span(cbp_sp, sizeof cbw_patch[sg]);
        } else if (b->binding == GMAP_BUFFER_INDEX) {  // (compute) this dispatch's fast-copy table: gfast_prepare
#ifdef __ANDROID__
            bi[n] = ubo_span(gmap_copy(), sizeof gmap_tab);
#else
            bi[n] = ubo_span(vk_transient_copy(gmap_tab, sizeof gmap_tab, 256), sizeof gmap_tab);
#endif
        } else if (b->binding == 18) {
#ifdef __ANDROID__
            memset(rs, 0, sizeof rs);
            rs[0][0] = rs[0][1] = 1;  // ([65]: mirror mode, renderer.m)
            if (rscale_row0) memcpy(rs[0], rscale_row0, 16);
            rs[65][0] = g_mirror_w;
#endif
            for (int t = 0; t < si->ntex && t < 64; t++) { rs[1 + t][0] = tex_sc[sg][t][0]; rs[1 + t][1] = tex_sc[sg][t][1]; }
            bi[n] = ubo_span(copy_dedupe(sg ? DEDUPE_RSCALE_F : DEDUPE_RSCALE_V, rs, sizeof rs, 256), sizeof rs);
        } else {
            float zero[8] = {0};
            bi[n] = ubo_span(copy_dedupe(DEDUPE_TINT, tint ? tint : zero, 32, 256), 32);
        }
        w[n].pBufferInfo = &bi[n];
        n++;
    }
    {   // dynamic uniform buffers: their offsets out of the set (in binding order), the descriptors at offset 0
        uint32_t nd = 0, bind[MAX_BIND];
        for (int i = 0; i < n; i++) {
            if (w[i].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) continue;
            uint32_t k = nd++;
            while (k > 0 && bind[k - 1] > w[i].dstBinding) { bind[k] = bind[k - 1]; if (dyn) dyn[k] = dyn[k - 1]; k--; }
            bind[k] = w[i].dstBinding;
            if (dyn) dyn[k] = (uint32_t)bi[i].offset;
            bi[i].offset = 0;
        }
        if (ndyn) *ndyn = nd;
    }
#ifdef __ANDROID__
    // Draws of one material in a row write the same set over and over (same buffers / offsets / views / samplers): a
    // set written this submission with the same contents (two independent 64-bit hashes of them) is bound again
    // instead of allocating and writing another - the descriptor writes were a good part of the driver's time per
    // draw. Sets live as long as the submission's pools. LARECOMP_NO_SET_CACHE=1: off.
    {
        static int off = -1;
        if (off < 0) off = getenv("LARECOMP_NO_SET_CACHE") != NULL;
        uint64_t h1 = (uint64_t)(uintptr_t)layout * 0x9E3779B97F4A7C15ull, h2 = (uint64_t)(uintptr_t)layout ^ 0xC2B2AE3D27D4EB4Full;
#define DS_MIX(v) do { uint64_t v_ = (uint64_t)(v); h1 = (h1 ^ v_) * 0x100000001B3ull; h1 ^= h1 >> 29; \
                       h2 = (h2 + v_) * 0xFF51AFD7ED558CCDull; h2 ^= h2 >> 33; } while (0)
        for (int i = 0; i < n; i++) {
            DS_MIX(w[i].dstBinding | (uint64_t)w[i].descriptorType << 32);
            if (w[i].pImageInfo) { DS_MIX((uintptr_t)w[i].pImageInfo->sampler); DS_MIX((uintptr_t)w[i].pImageInfo->imageView); DS_MIX(w[i].pImageInfo->imageLayout); }
            else { DS_MIX((uintptr_t)w[i].pBufferInfo->buffer); DS_MIX(w[i].pBufferInfo->offset); DS_MIX(w[i].pBufferInfo->range); }
        }
#undef DS_MIX
        uint64_t seq = vk_pending_seq();
        uint32_t slot = (uint32_t)(h1 ^ (h1 >> 32)) & 4095;
        if (!off && ds_set_cache[slot].seq == seq && ds_set_cache[slot].h1 == h1 && ds_set_cache[slot].h2 == h2) {
            prof_set_hits++;
            return ds_set_cache[slot].ds;
        }
        prof_set_miss++;
        uint64_t tw_ = prof > 0 ? plat_now_ns() : 0;
        ds = vk_alloc_set(layout);
        for (int i = 0; i < n; i++) w[i].dstSet = ds;
        if (n) vkUpdateDescriptorSets(g_vk.dev, (uint32_t)n, w, 0, NULL);
        if (prof > 0) prof_dsw += plat_now_ns() - tw_;
        ds_set_cache[slot].seq = seq, ds_set_cache[slot].h1 = h1, ds_set_cache[slot].h2 = h2, ds_set_cache[slot].ds = ds;
        return ds;
    }
#else
    if (n) vkUpdateDescriptorSets(g_vk.dev, (uint32_t)n, w, 0, NULL);
    return ds;
#endif
}

// ================================================================== compute
typedef struct { Prog p; ShaderInfo *si; VkPipeline pipe; uint32_t local[3]; uint64_t code_addr; bool warmed, warm_seen; void *next; } CsProg;

#ifdef __ANDROID__
// PanVK (faux123 v1.1.8, Mesa 26.3, Mali-G68, 2026-12-12): Bifrost's compiler never returns for some of the game's
// compute shaders - bi_find_loop_blocks spins, called from the register allocator (SSA or not: BIFROST_MESA_DEBUG=nossara
// the same), on the translator's switch in a loop. Each took a compile worker for good; ~105 s in all four were gone,
// every shader after that stayed unbuilt and the world black. The watchdog (watchdog.c) reports a compile over 10 s: a
// compute one is written to cache/panvk_cs_hangs.txt (its SPIR-V's hash), a new worker replaces the stuck one, and that
// shader isn't compiled again under PanVK - its dispatches are skipped. LARECOMP_PANVK_CS_HANGS=0: off.
#define CS_HANG_FILE "cache/panvk_cs_hangs.txt"
static pthread_mutex_t cs_hang_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t cs_hang[512];
static int cs_hang_n = -1;
static bool cs_hang_on(void) {
    static int on = -1;
    if (on < 0) {
        extern bool vk_driver_is_panvk(void);
        const char *e = getenv("LARECOMP_PANVK_CS_HANGS");
        on = (e ? atoi(e) != 0 : 1) && vk_driver_is_panvk();
    }
    return on;
}
static void cs_hang_load_locked(void) {
    if (cs_hang_n >= 0) return;
    extern const char *vk_driver_info(void);
    const char *drv = vk_driver_info();
    bool stale = false;
    cs_hang_n = panvk_cs_hangs_load(CS_HANG_FILE, drv, cs_hang, 512, &stale);
    if (stale)
        LOG("[compute] PanVK: cleared stale %s (driver changed to '%s')\n", CS_HANG_FILE, drv);
    if (cs_hang_n) LOG("[compute] PanVK: %d compute shader%s not compiled (they never finished before: %s)\n", cs_hang_n,
                       cs_hang_n == 1 ? "" : "s", CS_HANG_FILE);
}
static bool cs_hang_known(uint64_t h) {
    bool hit = false;
    pthread_mutex_lock(&cs_hang_lock);
    cs_hang_load_locked();
    for (int i = 0; i < cs_hang_n && !hit; i++) hit = cs_hang[i] == h;
    pthread_mutex_unlock(&cs_hang_lock);
    return hit;
}
static void *worker(void *a);
// (watchdog.c, its thread) a compile job noted with vk_wd_job_note has run for 10 s
void vk_job_stuck(uint64_t what) {
    if (!what || !cs_hang_on()) return;
    extern const char *vk_driver_info(void);
    const char *drv = vk_driver_info();
    pthread_mutex_lock(&cs_hang_lock);
    cs_hang_load_locked();
    bool known = false;
    for (int i = 0; i < cs_hang_n && !known; i++) known = cs_hang[i] == what;
    if (!known && cs_hang_n < 512) {
        cs_hang[cs_hang_n++] = what;
        panvk_cs_hangs_record(CS_HANG_FILE, drv, what);
    }
    pthread_mutex_unlock(&cs_hang_lock);
    LOG("[compute] PanVK: compute shader %016llx never finished compiling (Bifrost's loop finder): not compiled from now "
        "on (%s); a new compile worker takes the stuck one's place\n", (unsigned long long)what, CS_HANG_FILE);
    pthread_t t;
    if (pthread_create(&t, NULL, worker, NULL) == 0) {
        pthread_detach(t);
        pthread_mutex_lock(&jobs_lock);
        jobs_workers++;
        pthread_mutex_unlock(&jobs_lock);
    }
}
#endif

static void build_compute(void *arg) {
    CsProg *cp = arg;
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        if (cp->si) { free(cp->si->msl); cp->si->msl = NULL; }
        signal_build_done(&cp->p.state, 2);
        return;
    }
    BENCH_BUILD();
    size_t n = 0;
    uint32_t *spv = vk_glsl_to_spirv(cp->si->msl, STAGE_COMPUTE, "cs", &n);
    free(cp->si->msl); cp->si->msl = NULL;
    if (!spv) { signal_build_done(&cp->p.state, 2); return; }
#ifdef __ANDROID__
    uint64_t hang_h = 0;
    if (cs_hang_on()) {
        hang_h = hash_words(0xcbf29ce484222325ull, spv, n * sizeof *spv);
        if (!hang_h) hang_h = 1;
        if (cs_hang_known(hang_h)) {
            free(spv);
            signal_build_done(&cp->p.state, 2);
            return;
        }
    }
#endif
    cp->p.nbinds = vk_reflect(spv, n, cp->p.binds, MAX_BIND);
    VkShaderModule m = vk_module(spv, n);
    if (!m) {
        free(spv);
        signal_build_done(&cp->p.state, 2);
        return;
    }
    cp->p.layout = make_layout(&cp->p, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0);
    VkSpecializationMapEntry me[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    VkSpecializationInfo spec = {3, me, 12, cp->local};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main",
                                                .pSpecializationInfo = &spec},
                                      .layout = cp->p.layout};
    long long mg0 = vk_mnow();
#ifdef __ANDROID__
    if (hang_h) vk_wd_job_note(t_wd_slot, hang_h);  // (a compile that doesn't come back: vk_job_stuck)
#endif
    VkResult r = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &ci, NULL, &cp->pipe);
#ifdef __ANDROID__
    if (hang_h) vk_wd_job_note(t_wd_slot, 0);
#endif
    vk_mgrow_add(MG_CPIPE, mg0);
    atomic_fetch_add(&stat_compiles, 1);
    if (r == VK_SUCCESS) atomic_fetch_add(&live_cpipes, 1);
    if (r != VK_SUCCESS || getenv("LARECOMP_LOG_CS_PIPELINES"))
        LOG("[compute] pipeline %llx: result %d, local %ux%ux%u, %zu SPIR-V words, %d bindings\n",
            (unsigned long long)cp->code_addr, r, cp->local[0], cp->local[1], cp->local[2], n, cp->p.nbinds);
    if (r != VK_SUCCESS && getenv("LARECOMP_SAVE_MSL")) {
        char path[1100];
        snprintf(path, sizeof path, "%s/build/glsl/%llx_cs.spv", rt_data_root(), (unsigned long long)cp->code_addr);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(spv, 4, n, f); fclose(f); }
    }
    vkDestroyShaderModule(g_vk.dev, m, NULL);
    free(spv);
    signal_build_done(&cp->p.state, r == VK_SUCCESS ? 1 : 2);  // (last: from here vk_exec_reset may free it)
}

static void cs_free(CsProg *cp) {
    if (cp->pipe) {
        long long mg0 = vk_mnow();
        vkDestroyPipeline(g_vk.dev, cp->pipe, NULL);
        vk_mgrow_add(MG_CPIPE, mg0);
        atomic_fetch_sub(&live_cpipes, 1);
    }
    if (cp->p.layout) vkDestroyPipelineLayout(g_vk.dev, cp->p.layout, NULL);
    if (cp->p.set_layout[0]) vkDestroyDescriptorSetLayout(g_vk.dev, cp->p.set_layout[0], NULL);
    maxwell_free(cp->si);  // (cp->p.vi: the same)
    free(cp);
}

// Where pipelines are compiled one at a time (vk_compile_lock.h) one worker at most is at the compute shaders: 2-3 s each on
// a Mali-G68, eight in the first seconds of a game, they kept all four from the scene's pipelines.
#ifdef __ANDROID__
static pthread_mutex_t compute_line_lock = PTHREAD_MUTEX_INITIALIZER;
static CsProg *compute_line, *compute_line_last;
static _Atomic bool compute_line_on;  // (written under the lock; hit_warm.inc reads it)
static void build_compute_line(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&compute_line_lock);
        CsProg *cp = compute_line;
        if (cp) compute_line = cp->next;
        else compute_line_on = false;
        pthread_mutex_unlock(&compute_line_lock);
        if (!cp) return;
        vk_wd_job_begin(t_wd_slot, (void *)build_compute);  // (its 10 s are for each)
        build_compute(cp);
    }
}
#endif
static void compute_queue(CsProg *cp) {
#ifdef __ANDROID__
    if (vk_compile_lock_on() && !sync_shaders() && !g_inline_steal) {
        pthread_mutex_lock(&compute_line_lock);
        if (compute_line) compute_line_last->next = cp;
        else compute_line = cp;
        compute_line_last = cp;
        bool start = !compute_line_on;
        compute_line_on = true;
        pthread_mutex_unlock(&compute_line_lock);
        if (start) run_job(build_compute_line, &compute_line);
        return;
    }
#endif
    run_job(build_compute, cp);
}

// The compute index is read by the render thread and by the warm lane (compute_warm_job): its lock covers the slot only,
// not the translation that follows (the entry is in the index with state 0 meanwhile, as for any program being made).
static pthread_mutex_t compute_cache_lock = PTHREAD_MUTEX_INITIALIZER;

// warm: called on the warm lane (compute_warm_job): NULL for one already in the index, else translated and built on this
// thread (not queued to the workers), the program with its state set.
static CsProg *compute_program_ex(NvnProgram *np, const ShaderKey *slk, bool warm) {
    NvnShaderStage *ss = &np->stages[5];
    if (!ss->code_addr) return NULL;
    uint64_t key = ss->code_addr;
    if (slk && (slk->soft_linear || slk->tex_uint || slk->tex_sint)) {
        if (slk->soft_linear) key = hash_words(key, &slk->soft_linear, 4 * sizeof(uint64_t));
        if (slk->tex_uint || slk->tex_sint) key = hash_words(key ^ 0x17, &slk->tex_uint, 8);
        if (!key) key = 1;
    }
    pthread_mutex_lock(&compute_cache_lock);
    VkObjectEntry *entry = vk_object_slot(&compute_cache, key);
    if (entry->object) {
        void *have = warm ? NULL : entry->object;
        pthread_mutex_unlock(&compute_cache_lock);
        return have;
    }
    CsProg *cp = calloc(1, sizeof *cp);
    cp->code_addr = ss->code_addr;
    cp->warmed = warm;
    entry->object = cp;
    pthread_mutex_unlock(&compute_cache_lock);
#ifdef __ANDROID__
    if (!warm) atomic_fetch_add_explicit(&cw_stat_cold, 1, memory_order_relaxed);
#endif
    pthread_mutex_lock(&translate_lock);  // (the translator's globals too: the translator thread sets them for graphics)
    maxwell_gmem_base = HEAP_BASE;
    maxwell_gmem_size = HEAP_MAX;
#ifdef __ANDROID__
    maxwell_no_int64 = !g_vk.shader_int64 || g_settings.shader_int32 || getenv("LARECOMP_VK_INT32") != NULL;
    maxwell_gmem_map_all = gcopy_mode || gwin_mode;
    maxwell_gmem_miss_log = gmem_miss_log_on();
    if (getenv("LARECOMP_GMISS_STAGES"))  // (a test: which stages log misses - 1 vertex, 2 fragment, 32 compute)
        maxwell_gmem_miss_stages = (unsigned)strtoul(getenv("LARECOMP_GMISS_STAGES"), NULL, 0);
    maxwell_brx_window = !getenv("LARECOMP_BRX_ALL_LABELS");
    maxwell_static_stacks = !getenv("LARECOMP_DYN_STACKS");
    maxwell_structured = structure_on();
    maxwell_struct_skips = !getenv("LARECOMP_NO_STRUCT_SKIPS");
    maxwell_no_switch = qcom_no_switch();
    maxwell_no_local_struct = qcom_no_switch() && !getenv("LARECOMP_QCOM_LOCAL");
    maxwell_native_half = !getenv("LARECOMP_BITWISE_HALF");
    maxwell_fast_minmax = !getenv("LARECOMP_SAFE_MATH");
#endif
    ShaderKey k = {0};
    k.glsl = 1;
    if (slk) {
        k.soft_linear = slk->soft_linear;
        k.soft_linear_mip = slk->soft_linear_mip;
        k.soft_linear_rep_u = slk->soft_linear_rep_u;
        k.soft_linear_rep_v = slk->soft_linear_rep_v;
        k.tex_uint = slk->tex_uint;
        k.tex_sint = slk->tex_sint;
    }
#ifdef __ANDROID__
    {   // Keep the cached binary lookup for graphics and Turnip; Qualcomm rejects it in large compute shaders.
        extern bool vk_driver_is_qualcomm(void);
        k.gmem_linear_lookup = vk_driver_is_qualcomm();
    }
#endif
    cp->si = maxwell_translate((const uint8_t *)(uintptr_t)ss->code_addr, ss->const_offset ? ss->const_offset : 0x10000, STAGE_COMPUTE, &k);
    pthread_mutex_unlock(&translate_lock);
    cp->p.vi = cp->si;
    if (!cp->si->msl) {
        LOG("[compute] translate failed: %s (code %llx)\n", cp->si->error, (unsigned long long)ss->code_addr);
        signal_build_done(&cp->p.state, 2);
        return cp;
    }
    for (int i = 0; i < 3; i++) {
        cp->local[i] = ss->control ? *(const uint32_t *)(ss->control + 0x748 + 4 * i) : 1;
        if (!cp->local[i]) cp->local[i] = 1;
    }
    save_glsl(cp->si->msl, ss->code_addr, "cs");
#ifdef __ANDROID__
    if (sync_shaders() && !g_inline_steal) {
        WdMark wm = vk_wd_enter(WD_R_BUILD_WAIT, ss->code_addr);
        run_job(build_compute, cp);
        vk_wd_leave(wm);
        return cp;
    }
#endif
    if (warm) {
        build_compute(cp);
        return cp;
    }
    compute_queue(cp);
    return cp;
}

static CsProg *compute_program(NvnProgram *np, const ShaderKey *slk) { return compute_program_ex(np, slk, false); }

#ifdef __ANDROID__
// (romfs_precompile.c, on the start screen) a compute shader from the game's files translated and built as its first dispatch
// will ask for it (compute_program_ex without a variant), for the pipeline cache only. The translator's switches are those
// vk_exec_prepare_maxwell_globals set.
bool vk_exec_precompile_compute(const uint8_t *code, uint32_t const_off, const uint32_t local[3]) {
    extern bool vk_driver_is_qualcomm(void);
    if (!g_vk.dev || !g_vk.pcache) return false;
    vk_compile_job = code;
    ShaderKey k = {.glsl = 1, .gmem_linear_lookup = vk_driver_is_qualcomm()};
    CsProg *cp = calloc(1, sizeof *cp);
    cp->si = cp->p.vi = maxwell_translate(code, const_off, STAGE_COMPUTE, &k);
    memcpy(cp->local, local, sizeof cp->local);
    if (cp->si->msl) build_compute(cp);
    bool ok = cp->pipe != VK_NULL_HANDLE;
    cs_free(cp);
    return ok;
}
#endif

// (vk_exec_reset) every compute program not still building freed, the index emptied
static int compute_reset(void) {
    int n = 0;
    pthread_mutex_lock(&compute_cache_lock);
    for (size_t i = 0; i < compute_cache.capacity; i++) {
        CsProg *cp = compute_cache.entries[i].object;
        if (cp && atomic_load(&cp->p.state) != 0) { cs_free(cp); n++; }
    }
    free(compute_cache.entries);
    compute_cache = (VkObjectCache){0};
    pthread_mutex_unlock(&compute_cache_lock);
    return n;
}

#ifdef __ANDROID__
static bool cs_writes_image(const ShaderInfo *si) {
    for (int i = 0; si && i < si->ntex; i++)
        if (si->tex[i].is_image) return true;
    return false;
}
static inline void mali_end_none_pass_on_skip(void) {
    if (g_vk.mali_rp_store_opt && in_pass && g_mali_pass_store_none_mask) vk_end_pass();
}
#else
static inline void mali_end_none_pass_on_skip(void) {}
#endif

#ifdef __ANDROID__
// ---- compute programs made ahead, off the frame path. A compute shader was translated and its pipeline made at its first
// dispatch: translation on the render thread, the pipeline (45-105 ms on Adreno, seconds for a large one on a cold cache)
// in a worker, the dispatch skipped meanwhile - effects and culling passes missing for those frames. The game hands its
// compute shaders over when it sets a program's shaders (objects.c set_shaders), long before most are dispatched: they are
// noted here (code address, control section, a hash of both to see that the memory is still what it was), and one at a time,
// while the workers and the translator are idle and the phone has memory, the warm lane (nice 10) translates one and makes
// its pipeline, the same CsProg a dispatch would make (compute_program_ex). Peanuts Native's compute warm-up, but its list is
// what the game sets, not a shader library. Default on for Adreno (Turnip and Qualcomm's driver), off elsewhere (Mali: the
// driver keeps memory for every pipeline); LARECOMP_CS_WARM=0/1 forces it, LARECOMP_CS_WARM_MAX (128) caps how many,
// LARECOMP_WARM_MEM_MB (1280) is the MemAvailable it waits above. [compute-warm] lines: how many, how long; the report
// (vk_shader_build_report) says how the first dispatches found them: hit (ready), late (still being made), cold (not warmed).
enum { CW_MAX = 512 };
typedef struct {
    uint64_t code, check;
    const uint8_t *control;
    uint32_t const_offset, const_size;
    uint8_t state;  // 0 noted, 1 queued or done, 2 forgotten
} CwEnt;
static CwEnt cw_ent[CW_MAX];
static unsigned cw_n, cw_scan;
static pthread_mutex_t cw_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int cw_inflight;
static bool cw_dead;
static uint64_t cw_last_frame;
static _Atomic unsigned cw_made, cw_had, cw_bad, cw_failed;
static _Atomic uint64_t cw_ns;
static unsigned cw_logged_made;

static uint64_t cw_check(uint64_t code, const uint8_t *control) {
    uint64_t h = hash_words(0xcbf29ce484222325ull, (const void *)(uintptr_t)code, 64);
    return hash_words(h, control + 0x6F0, 0x70);
}

void vk_compute_note(const NvnShaderStage *s) {
    if (!s || !s->code_addr || !s->control) return;
    pthread_mutex_lock(&cw_lock);
    bool have = false;
    for (unsigned i = 0; i < cw_n && !have; i++) have = cw_ent[i].code == s->code_addr && cw_ent[i].state != 2;
    if (!have && cw_n < CW_MAX) {
        CwEnt *e = &cw_ent[cw_n++];
        e->code = s->code_addr;
        e->control = s->control;
        e->const_offset = s->const_offset;
        e->const_size = s->const_size;
        e->check = cw_check(s->code_addr, s->control);
        e->state = 0;
    }
    pthread_mutex_unlock(&cw_lock);
}

void vk_compute_forget(uint64_t code) {
    pthread_mutex_lock(&cw_lock);
    for (unsigned i = 0; i < cw_n; i++)
        if (cw_ent[i].code == code && cw_ent[i].state == 0) cw_ent[i].state = 2;
    pthread_mutex_unlock(&cw_lock);
}

static void cw_reset(void) {  // (vk_exec_reset, workers drained: the guest's addresses mean nothing after a reboot)
    pthread_mutex_lock(&cw_lock);
    cw_n = cw_scan = 0;
    memset(cw_ent, 0, sizeof cw_ent);
    pthread_mutex_unlock(&cw_lock);
    atomic_store(&cw_inflight, 0);
    cw_last_frame = 0;
}

static bool cw_enabled(void) {
    static int on = -1;
    if (on < 0) {
        if (!g_vk.dev) return false;  // (the driver is not known yet)
        extern bool vk_driver_is_qualcomm(void);
        extern bool vk_driver_is_turnip(void);
        const char *e = getenv("LARECOMP_CS_WARM");
        on = e && *e ? atoi(e) != 0 : (vk_driver_is_qualcomm() || vk_driver_is_turnip());
        if (g_vk.exec_stats || sync_shaders()) on = 0;
        LOG("[compute-warm] %s (LARECOMP_CS_WARM)\n", on ? "on" : "off");
    }
    return on > 0;
}

static void compute_warm_job(void *arg) {
    unsigned idx = (unsigned)(uintptr_t)arg - 1;
    CwEnt e;
    pthread_mutex_lock(&cw_lock);
    e = cw_ent[idx];
    pthread_mutex_unlock(&cw_lock);
    uint64_t t0 = plat_now_ns();
    if (atomic_load_explicit(&jobs_abort, memory_order_acquire)) {
        atomic_fetch_add(&cw_bad, 1);
    } else if (cw_check(e.code, e.control) != e.check ||
               *(const uint32_t *)(e.control + 0x700) != e.const_offset || *(const uint32_t *)(e.control + 0x6FC) != e.const_size) {
        atomic_fetch_add(&cw_bad, 1);  // (the memory is not the shader it was: left alone)
    } else {
        NvnProgram np;
        memset(&np, 0, sizeof np);
        np.stages[5] = (NvnShaderStage){.stage = 5, .code_addr = e.code, .control = e.control,
                                        .const_offset = e.const_offset, .const_size = e.const_size};
        np.stage_mask = 1u << 5;
        CsProg *cp = compute_program_ex(&np, NULL, true);
        if (!cp) atomic_fetch_add(&cw_had, 1);
        else if (atomic_load(&cp->p.state) == 1) atomic_fetch_add(&cw_made, 1);
        else atomic_fetch_add(&cw_failed, 1);
    }
    atomic_fetch_add(&cw_ns, plat_now_ns() - t0);
    atomic_store_explicit(&cw_inflight, 0, memory_order_release);
}

// The render thread, once per submitted list: starts the next one when nothing else is building.
static void compute_warm_tick(void) {
    if (cw_dead || atomic_load_explicit(&cw_inflight, memory_order_acquire) || !cw_enabled()) return;
    uint64_t frame = renderer_present_count();
    if (frame < 120 || (cw_last_frame && frame - cw_last_frame < 2)) return;
    cw_last_frame = frame;
    int pick = -1;
    pthread_mutex_lock(&cw_lock);
    unsigned left = 0;
    for (unsigned i = cw_scan; i < cw_n; i++) {
        if (cw_ent[i].state != 0) {
            if (i == cw_scan) cw_scan++;
            continue;
        }
        left++;
        if (pick < 0) pick = (int)i;
    }
    unsigned cap = 128;
    const char *ce = getenv("LARECOMP_CS_WARM_MAX");
    if (ce && *ce) cap = (unsigned)strtoul(ce, NULL, 10);
    if (pick >= 0 && atomic_load(&cw_made) + atomic_load(&cw_had) + atomic_load(&cw_failed) >= cap) pick = -1;
    if (pick >= 0 && (!prewarm_workers_idle() || warm_lane_busy() || warm_mem_avail_mb() < warm_mem_floor_mb())) pick = -1;
    if (pick >= 0) cw_ent[pick].state = 1;
    pthread_mutex_unlock(&cw_lock);
    if (pick < 0) {
        unsigned made = atomic_load(&cw_made);
        if (!left && made != cw_logged_made && !atomic_load(&cw_inflight) && cw_logged_made < 1000000) {  // (the list is done: once per batch)
            cw_logged_made = made;
            LOG("[compute-warm] %u made ahead, %u already there, %u failed, %u memory changed or aborted, %.0f ms on the lane (%u noted)\n",
                made, atomic_load(&cw_had), atomic_load(&cw_failed), atomic_load(&cw_bad), atomic_load(&cw_ns) / 1e6, cw_n);
        }
        return;
    }
    atomic_store_explicit(&cw_inflight, 1, memory_order_release);
    if (!warm_lane_enqueue(compute_warm_job, (void *)(uintptr_t)(pick + 1))) {
        atomic_store_explicit(&cw_inflight, 0, memory_order_release);
        pthread_mutex_lock(&cw_lock);
        cw_ent[pick].state = 0;
        pthread_mutex_unlock(&cw_lock);
        if (!atomic_load_explicit(&jobs_abort, memory_order_acquire)) cw_dead = true;  // (no lane: nothing to warm with)
    }
}

static void warm_report(const char *where) {
    unsigned hit = atomic_exchange(&cw_stat_hit, 0), late = atomic_exchange(&cw_stat_late, 0), cold = atomic_exchange(&cw_stat_cold, 0);
    if (hit || late || cold || atomic_load(&cw_made))
        LOG("[compute-warm] (%s): first dispatches: %u ready, %u still being made, %u not made ahead; %u made ahead in %.0f ms on the lane\n",
            where ? where : "?", hit, late, cold, atomic_load(&cw_made), atomic_load(&cw_ns) / 1e6);
    prewarm_report(where);
}
#endif

// indirect: the guest address of the group counts (nvnCommandBufferDispatchComputeIndirect; gx..gz unused). The GPU
// reads them where the guest heap is its buffer - a dispatch before may have written them; otherwise (copy mode:
// shader stores reach guest memory when their submission is done) the CPU reads them now.
static void dispatch_compute(uint32_t gx, uint32_t gy, uint32_t gz, uint64_t indirect) {
    snap_reason = "compute"; snapshots_invalidate(NULL);
    if (indirect) {
#ifdef __ANDROID__
        if (!gmem_buf && !gcopy_mode) gmem_info();  // (the heap import, made on first use)
#else
        if (!gmem_buf) gmem_info();
#endif
        bool gpu = gmem_buf && indirect >= HEAP_BASE && indirect + 12 <= HEAP_BASE + gmem_size && !(indirect & 3);
#ifdef __ANDROID__
        gpu &= !gcopy_mode;
#endif
        if (!gpu) {
            if (indirect < HEAP_BASE || indirect + 12 > HEAP_BASE + kernel_heap_size() || indirect & 3) return;
            const uint32_t *g = (const uint32_t *)(uintptr_t)indirect;
            dispatch_compute(g[0], g[1], g[2], 0);
            return;
        }
        gx = gy = gz = 0;
    }
    if (!st.program || (!indirect && (!gx || !gy || !gz))) return;
    {   extern uint64_t nvn_watch_texaddr(void);
        uint64_t wa = nvn_watch_texaddr();
        for (int i = 0; wa && i < 16; i++)
            if (st.sbuf[5][i].addr <= wa && wa < st.sbuf[5][i].addr + st.sbuf[5][i].size)
                LOG("[watch] frame %llu: dispatch %ux%ux%u cs %llx, storage buffer %d %llx+%llx\n", (unsigned long long)renderer_present_count(),
                    gx, gy, gz, (unsigned long long)st.program->stages[5].code_addr, i, (unsigned long long)st.sbuf[5][i].addr,
                    (unsigned long long)st.sbuf[5][i].size);
    }
    CsProg *cp = compute_program(st.program, NULL);
#ifdef __ANDROID__
    if (cp && cp->warmed && !cp->warm_seen) {  // (made ahead: was it there at its first dispatch?)
        cp->warm_seen = true;
        atomic_fetch_add_explicit(atomic_load(&cp->p.state) == 1 ? &cw_stat_hit : &cw_stat_late, 1, memory_order_relaxed);
    }
#endif
    ShaderKey ivk = {0};
    if (cp && atomic_load(&cp->p.state) == 1 && cp->si->ntex) {  // (integer textures: their own variant)
        tex_int_kinds(5, cp->si, &ivk.tex_uint, &ivk.tex_sint);
        if (ivk.tex_uint | ivk.tex_sint) cp = compute_program(st.program, &ivk);
    }
    if (cp && !atomic_load(&cp->p.state)) stat_skipped_building++;
    if (!cp || atomic_load(&cp->p.state) != 1) { mali_end_none_pass_on_skip(); stat_skipped++; return; }
    if (vk_any_format_no_linear()) {
        ShaderKey ck = ivk;
        stage_fill_soft_linear(5, cp->si, &ck);
        if (ck.soft_linear) {
            CsProg *sl = compute_program(st.program, &ck);
            int sl_state = sl ? atomic_load(&sl->p.state) : 2;
            if (sl_state == 0) { mali_end_none_pass_on_skip(); stat_skipped_building++; stat_skipped++; return; }
            if (sl_state == 1) cp = sl;
        }
    }
    {   // LARECOMP_SKIP_CS=<code address hex>[,...] (debug): skip those compute shaders' dispatches, to see what they do;
        // "store": every one that stores to global memory
        static uint64_t skip[16];
        static int nskip = -1, skip_store;
        if (nskip < 0) {
            nskip = 0;
            const char *e = getenv("LARECOMP_SKIP_CS");
            if (e && !strcmp(e, "store")) skip_store = 1;
            else
                for (; e && *e && nskip < 16; e += *e == ',') skip[nskip++] = strtoull(e, (char **)&e, 16);
        }
        if (skip_store && cp->si->uses_gmem_store) { mali_end_none_pass_on_skip(); stat_skipped++; return; }
        for (int i = 0; i < nskip; i++)
            if (st.program->stages[5].code_addr == skip[i]) { mali_end_none_pass_on_skip(); stat_skipped++; return; }
    }
    if (cp->si->uses_gmem && getenv("LARECOMP_LOG_CS_SBUF")) {  // (debug) the storage buffers bound to gmem dispatches
        static uint64_t seen_cs[16];
        static int seen_n[16];
        int k = 0;
        while (k < 15 && seen_cs[k] && seen_cs[k] != st.program->stages[5].code_addr) k++;
        seen_cs[k] = st.program->stages[5].code_addr;
        if (seen_n[k]++ < 24) {
            LOG("[cs] %llx %ux%ux%u:", (unsigned long long)st.program->stages[5].code_addr, gx, gy, gz);
            for (int i = 0; i < 16; i++)
                if (st.sbuf[5][i].addr) LOG(" sb%d %llx+%llx", i, (unsigned long long)st.sbuf[5][i].addr, (unsigned long long)st.sbuf[5][i].size);
            LOG("\n");
        }
    }
    vk_end_pass();
#ifdef __ANDROID__
    if (g_mali_dclears.count > 0 && cp->si) {
        bool any_unresolved = false;
        for (int i = 0; i < cp->si->ntex && i < 64; i++) {
            NvnTexture *t = shader_texture_object(5, &cp->si->tex[i]);
            if (cp->si->tex[i].bindless && !t) {
                any_unresolved = true;
                break;
            }
            if (t) {
                NvnTexture *rt = naliases ? alias_read(t) : t;
                TexBackend *b = rt ? (TexBackend *)rt->backend : NULL;
                if (b && b->image && mali_dclear_has_image(&g_mali_dclears, b->image))
                    vk_mali_rp_flush_clears_for(b->image);
            }
        }
        if (any_unresolved) vk_mali_rp_flush_all_clears();
    }
    vk_bc_shadows_resolve(NULL, NULL, NULL, 0);  // (BC textures drawn into: decoded before anything outside a pass reads them)
#endif
    VkCommandBuffer cb = vk_cmd();
    bool chained = !indirect && dchain && cb == dchain_cb && dchain_ok();
    bool owe_after = chained && dchain_after;
    if (chained) stat_dchained++;
    else {
        vk_full_barrier(cb);
    }
    dchain = false;
    dchain_after = owe_after;
    gp_mark(cb, "dispatch %ux%ux%u (local %ux%ux%u) cs %llx gmem %d", gx, gy, gz, cp->local[0], cp->local[1], cp->local[2],
            (unsigned long long)st.program->stages[5].code_addr, cp->si->uses_gmem);
    dl_note("dispatch %ux%ux%u cs %llx gmem %d", gx, gy, gz, (unsigned long long)st.program->stages[5].code_addr, cp->si->uses_gmem);
    nfeedback = 0;
    if (ct_on()) {
        LOG("[ct] dispatch cs %llx %ux%ux%u | tex", (unsigned long long)st.program->stages[5].code_addr, gx, gy, gz);
        for (int i = 0; i < cp->si->ntex; i++) {
            NvnTexture *t = shader_texture_object(5, &cp->si->tex[i]);
            if (t) LOG(" %s%p/%#x", cp->si->tex[i].is_image ? "I:" : "", (void *)t, t->format);
        }
        LOG("\n");
    }
    bool cs_snapped = false, gcopied = false;
#ifdef __ANDROID__
    if (atomic_load_explicit(&gcopy_mode, memory_order_relaxed) && cp->si->uses_gmem_map)
        gres_learn_misses(), gcopy_prepare(1u << 5, cp->si->uses_gmem_store), gcopied = true;
    else if (cp->si->uses_gmem_map && cs_snap_wanted()) {
        if (dchain_after) {
            vk_full_barrier(cb);
            dchain_after = false;  // (the snapshot's copy-back follows earlier stores)
        }
        cs_snapped = cs_snap_prepare();
    }
#endif
    if (cp->si->uses_gmem_map && !cs_snapped && !gcopied) gfast_prepare(cb);
    VkDescriptorBufferInfo drv = {0};
    cs_drv_out = indirect ? &drv : NULL;
    VkDescriptorSet ds = stage_set(&cp->p, cp->p.set_layout[0], 0, 5, cp->si, NULL, NULL, gx, gy, gz, NULL, NULL, NULL);
    cs_drv_out = NULL;
    if (indirect && drv.buffer) {  // the group counts into the driver cbuf (0x200), as a direct dispatch has them
        VkBufferCopy bc = {indirect - HEAP_BASE, drv.offset + 0x200, 12};
        vkCmdCopyBuffer(cb, gmem_buf, drv.buffer, 1, &bc);
        vk_full_barrier(cb);
    }
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp->pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp->p.layout, 0, 1, &ds, 0, NULL);
    if (indirect) vkCmdDispatchIndirect(cb, gmem_buf, indirect - HEAP_BASE);
    else vkCmdDispatch(cb, gx, gy, gz);
#ifdef __ANDROID__
    if (cs_snapped) {
        cs_snap_finish(cb, cp->si->uses_gmem_store);
        if (cp->si->uses_gmem_store) vc_mark_sbufs(5), note_gmem_store(5);
        if (cp->si->uses_gmem_store || cs_writes_image(cp->si)) vk_mali_bar_on_nonfrag_prod(&g_mali_bar);
        stat_dispatches++;
        dchain = false;
        dchain_cb = cb;
        return;
    }
#endif
    if (cp->si->uses_gmem_map && cp->si->uses_gmem_store) {
#ifdef __ANDROID__
        bool gfast_handled = gfast_n > 0 || gfast_win.buffer != VK_NULL_HANDLE;
#endif
        gfast_finish(cb);
#ifdef __ANDROID__
        if (!gfast_handled && (cp->si->uses_gmem_store || cs_writes_image(cp->si))) {
            if (dchain_ok()) { vk_mali_bar_on_nonfrag_prod(&g_mali_bar); dchain_after = true; }
            else {
                vk_full_barrier(cb);
            }
        }
#endif
    } else {
#ifdef __ANDROID__
        if (cp->si->uses_gmem_store || cs_writes_image(cp->si)) {
            if (dchain_ok()) { vk_mali_bar_on_nonfrag_prod(&g_mali_bar); dchain_after = true; }
            else {
                vk_full_barrier(cb);
            }
        }
#endif
    }
    if (cp->si->uses_gmem_store) vc_mark_sbufs(5), note_gmem_store(5);
    stat_dispatches++;
#ifdef __ANDROID__
    dchain = !indirect && !gfast_n && vk_cmd() == cb && dchain_ok();
#endif
    dchain_cb = cb;
}

// ================================================================== draws
static void debug_draw(Prog *pr, CmdRec *r, bool indexed);

// Quads / fans / polygons as a 32-bit triangle index list.
static uint32_t *expand_indices(uint32_t mode, uint32_t count, const void *indices, int itype, uint32_t first, uint32_t *out_count) {
    uint32_t tris = mode == 7 ? count / 4 * 2 : count >= 3 ? count - 2 : 0;
    uint32_t *out = malloc(tris * 3 * 4 + 4);
    uint32_t n = 0;
#define IDX(i) (indices ? (itype == 0 ? ((const uint8_t *)indices)[i] : itype == 1 ? ((const uint16_t *)indices)[i] : ((const uint32_t *)indices)[i]) : first + (i))
    if (mode == 7) {
        for (uint32_t q = 0; q + 3 < count; q += 4) {
            out[n++] = IDX(q); out[n++] = IDX(q + 1); out[n++] = IDX(q + 2);
            out[n++] = IDX(q); out[n++] = IDX(q + 2); out[n++] = IDX(q + 3);
        }
    } else {
        for (uint32_t i = 1; i + 1 < count; i++) { out[n++] = IDX(0); out[n++] = IDX(i); out[n++] = IDX(i + 1); }
    }
#undef IDX
    *out_count = n;
    return out;
}

static bool topology(uint32_t mode, VkPrimitiveTopology *t, uint8_t *cls) {
    switch (mode) {
    case 0: *t = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; *cls = 0; return true;
    case 1: *t = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; *cls = 1; return true;
    case 3: *t = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; *cls = 1; return true;
    case 4: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; *cls = 2; return true;
    case 5: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; *cls = 2; return true;
    default: *t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; *cls = 2; return false;
    }
}

#ifdef __ANDROID__
#include "hit_warm.inc"
#endif

static void draw_(CmdRec *r, bool indexed);
// (diagnosis: dark frames) the first skipped draws into a large target - which passes still skip while their shaders
// build: their target's size and whether it has depth
static bool log_skips(void) {  // LARECOMP_LOG_SKIPS=1: every one, with its shaders (which parts are missing, for how many frames)
    static int all = -1;
    if (all < 0) all = getenv("LARECOMP_LOG_SKIPS") != NULL;
    return all != 0;
}
static void skip_note(const char *what) {
    if (log_skips() && st.program)
        LOG("[skip] frame %llu vs %llx fs %llx %s, target %u%s\n", (unsigned long long)renderer_present_count(),
            (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)st.program->stages[1].code_addr, what,
            st.rt.ncolor && st.rt.color[0] ? st.rt.color[0]->width : 0, st.rt.depth ? " with depth" : "");
    static int n;
    NvnTexture *t = st.rt.ncolor ? st.rt.color[0] : st.rt.depth;
    if (!t || t->width < 640 || n >= 40) return;
    n++;
    LOG("[vk] frame %llu: a draw into %ux%u%s skipped (%s still building)\n", (unsigned long long)renderer_present_count(),
        t->width, t->height, st.rt.depth ? " with depth" : "", what);
}
// (debugging, from SavageWindRecomp's SAVAGEWIND_DEBUG_PICK, MIT) LARECOMP_DEBUG_PICK=<x>,<y>[;<x>,<y>...] (up to 4
// points, in the game's 1600x900 coordinates): in a debug frame each draw copies those pixels of its target afterwards
// (ending its pass), and vk_pick_report logs per point the draws that changed it ("[pick]": the last one is what the
// frame shows there). LARECOMP_DEBUG_PICK_RT=<i>: each pass's target i instead of the first (a G-buffer's other ones).
typedef struct { uint64_t vs, fs, hash; void *img; uint32_t w, h, fmt, no; } PickRec;
static struct { VkBuffer buf; VmaAllocation mem; uint8_t *ptr; int n, npt, on, rt; int pt[4][2]; uint32_t draws; PickRec rec[4096]; } pick = {.on = -1};

static void pick_after_draw(void) {
    char file_pts[256] = "";
    if (pick.draws == 0) {  // (each debug frame: build/pick.txt, when there, in place of the variable - points picked
        FILE *f = fopen("build/pick.txt", "rb");  //  from a screenshot without starting again; adb can write build/)
        if (f) {
            file_pts[fread(file_pts, 1, sizeof file_pts - 1, f)] = 0;
            fclose(f);
            pick.on = -1, pick.npt = 0;
        }
    }
    if (pick.on < 0) {
        pick.on = 0;
        for (const char *e = file_pts[0] ? file_pts : getenv("LARECOMP_DEBUG_PICK"); e && *e && pick.npt < 4;) {
            if (sscanf(e, "%d,%d", &pick.pt[pick.npt][0], &pick.pt[pick.npt][1]) != 2) break;
            pick.npt++;
            e = strchr(e, ';');
            if (e) e++;
        }
        pick.on = pick.npt > 0;
        const char *rt = file_pts[0] ? strstr(file_pts, "rt=") : NULL;  // (pick.txt: "rt=<i>" anywhere after the points)
        rt = rt ? rt + 3 : getenv("LARECOMP_DEBUG_PICK_RT");
        pick.rt = rt ? atoi(rt) : 0;
        if (pick.rt < 0 || pick.rt > 7) pick.rt = 0;
    }
    pick.draws++;
    const int t = pick.rt;
    if (!pick.on || st.rt.ncolor <= t || !st.rt.color[t] || !st.rt.color[t]->backend || pick.n >= 4096) return;
    TexBackend *b = st.rt.color[t]->backend;
    if ((b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT) || b->samples > 1 || b->width < 64) return;
    if (!pick.buf) {
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4096 * 4 * 16, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                                      .requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
        VmaAllocationInfo info;
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &pick.buf, &pick.mem, &info));
        pick.ptr = info.pMappedData;
    }
    uint32_t layer = st.rt.has_cview[t] && (st.rt.cview[t].setmask & 2) ? st.rt.cview[t].min_layer : 0;
    uint32_t level = st.rt.has_cview[t] && (st.rt.cview[t].setmask & 1) ? st.rt.cview[t].base_level : 0;
    if (level >= b->levels || layer >= b->layers) return;
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    for (int k = 0; k < pick.npt; k++) {
        uint32_t x = (uint32_t)pick.pt[k][0] * b->width / 1600 >> level, y = (uint32_t)pick.pt[k][1] * b->height / 900 >> level;
        memset(pick.ptr + ((size_t)pick.n * 4 + k) * 16, 0, 16);
        if (x >= level_extent(b->width, level) || y >= level_extent(b->height, level)) continue;
        VkBufferImageCopy c = {.bufferOffset = ((VkDeviceSize)pick.n * 4 + k) * 16,
                               .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1},
                               .imageOffset = {(int32_t)x, (int32_t)y, 0}, .imageExtent = {1, 1, 1}};
        vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, pick.buf, 1, &c);
    }
    PickRec *pr = &pick.rec[pick.n++];
    pr->vs = st.program->stages[0].code_addr;
    pr->fs = st.program->stages[1].code_addr;
    pr->hash = g_cur_fs_hash;
    pr->img = (void *)b->image;
    pr->w = b->width; pr->h = b->height; pr->fmt = st.rt.color[t]->format; pr->no = pick.draws;
}

void vk_pick_report(void) {
    if (!pick.n) return;
    renderer_flush();
    for (int k = 0; k < pick.npt; k++) {
        LOG("[pick] point %d (%d,%d of 1600x900): draws that changed it\n", k, pick.pt[k][0], pick.pt[k][1]);
        for (int i = 0; i < pick.n; i++) {
            const uint8_t *v = pick.ptr + ((size_t)i * 4 + k) * 16;
            int j = i - 1;  // the previous draw into the same image
            while (j >= 0 && pick.rec[j].img != pick.rec[i].img) j--;
            if (j >= 0 && !memcmp(v, pick.ptr + ((size_t)j * 4 + k) * 16, 16)) continue;
            const uint32_t *u = (const uint32_t *)v;
            LOG("[pick]   draw %u fs %llx hash %016llx vs %llx | target %ux%u f%#x [%p] | %08x %08x %08x %08x\n", pick.rec[i].no,
                (unsigned long long)pick.rec[i].fs, (unsigned long long)pick.rec[i].hash, (unsigned long long)pick.rec[i].vs,
                pick.rec[i].w, pick.rec[i].h, pick.rec[i].fmt, pick.rec[i].img, u[0], u[1], u[2], u[3]);
        }
    }
    pick.n = 0;
    pick.draws = 0;
}



static void pipe_key_fill(Prog *pr, uint32_t nc, const VkFormat pcolor[8], VkFormat pdepth, VkFormat pstencil,
                          uint32_t psamples, uint32_t chmask, uint8_t color_state0, const uint8_t blend[8][8], bool a2c,
                          uint8_t cls, bool poly_fill, bool depth_clamp, uint8_t pre_key, const PipeFx *fx,
                          int nattrib, const uint32_t *attrib, int nstream, const uint32_t (*stream)[2],
                          const uint32_t rt_fmt[8], PipeKey *k) {
    memset(k, 0, sizeof *k);
    k->prog = pr;
    k->prim_restart = pre_key;
    k->fx = *fx;
    k->ncolor = nc;
    memcpy(k->color, pcolor, sizeof k->color);
    k->depth = pdepth;
    k->stencil = pstencil;
    k->samples = psamples;
    if (!g_vk.dyn_vi) {
        for (int i = 0; i < 32; i++) {
            if (!(pr->vi->attr_mask & (1u << i))) continue;
            k->attr_mask |= 1u << i;
            uint32_t a = i < nattrib ? attrib[i] : 0x2E;
            uint32_t fmt = a & 0xFF, s_idx = (a >> 8) & 0x1F, off = a >> 13;
            if (i >= nattrib || fmt == 0 || s_idx >= 16) {
                k->attr_fmt[i] = VK_FORMAT_R32G32B32A32_SFLOAT;
                k->attr_bind[i] = ZERO_BINDING;
                k->used_streams |= 1u << ZERO_BINDING;
                continue;
            }
            k->attr_fmt[i] = vertex_format_supported(vertex_format(fmt));
            k->attr_off[i] = off;
            k->attr_bind[i] = s_idx;
            k->used_streams |= 1u << s_idx;
        }
        for (int s_idx = 0; s_idx < 16; s_idx++) {
            if (!(k->used_streams & (1u << s_idx))) continue;
            k->stride[s_idx] = s_idx < nstream ? stream[s_idx][0] : 0;
            uint32_t want = s_idx < nstream && k->stride[s_idx] ? stream[s_idx][1] : 0;
            k->divisor[s_idx] = vk_divisor_map(&g_vk.divisor_caps, want, NULL);
        }
    }
    for (uint32_t i = 0; i < k->ncolor && i < 8; i++) {
        if (k->color[i] == VK_FORMAT_UNDEFINED) continue;
        k->write_mask[i] = ((pr->fs_out_mask >> (i * 4)) & 0xF) ? (chmask >> (i * 4)) & 0xF : 0;
        if (((color_state0 >> i) & 1) && !rt_kind(rt_fmt[i])) {
            k->blend_on |= (uint8_t)(1u << i);
            memcpy(k->blend[i], blend[i], 8);
        }
    }
    k->a2c = a2c;
    k->topo_class = cls;
    k->poly_fill = poly_fill;
    k->depth_clamp = depth_clamp;
}

#ifdef __ANDROID__
static uint8_t trsw_perf(void);
// On a cold keep==true pipeline miss, scan upcoming draws in this pass read-only and pre-enqueue
// cold Prog/Pipe compiles with urgent=true across the 4 vk-shaderc workers while Thread-5 compiles pp.
static uint32_t keep_lookahead_dispatch(void) {
    if (!g_cur_rec || atomic_load_explicit(&jobs_abort, memory_order_acquire)) return 0;
    const CmdRec *q = (const CmdRec *)g_cur_rec;
    q = q->size ? (const CmdRec *)((const uint8_t *)q + q->size) : NULL;
    if (!q) return 0;

    static int nodt = -1;
    if (nodt < 0) nodt = getenv("LARECOMP_NO_DEPTH_TEST") != NULL;
    static int flipw = -1;
    if (flipw < 0) flipw = getenv("LARECOMP_VK_FLIP_WINDING") != NULL;

    NvnProgram *la_prog = st.program;
    uint8_t la_blend[8][8];
    memcpy(la_blend, st.blend, sizeof la_blend);
    uint32_t la_chmask = st.channel_mask;
    uint8_t la_color_state[4];
    memcpy(la_color_state, st.color_state, sizeof la_color_state);
    uint8_t la_ds[8];
    memcpy(la_ds, st.ds, sizeof la_ds);
    uint32_t la_smask[2] = {st.stencil_mask[0], st.stencil_mask[1]};
    uint8_t la_ms_a2c = st.ms[0xC] != 0;
    uint8_t la_poly[4];
    memcpy(la_poly, st.poly, sizeof la_poly);
    bool la_depth_clamp = st.depth_clamp;
    bool la_prim_restart = st.prim_restart;
    int la_nattrib = st.nattrib;
    uint32_t la_attrib[16];
    memcpy(la_attrib, st.attrib, sizeof la_attrib);
    int la_nstream = st.nstream;
    uint32_t la_stream[16][2];
    memcpy(la_stream, st.stream, sizeof la_stream);

    RtState la_rt = st.rt;
    uint32_t la_ncolor = pass_ncolor;
    VkFormat la_color[8];
    memcpy(la_color, pass_color, sizeof la_color);
    VkFormat la_depth = pass_depth, la_stencil = pass_stencil;
    uint32_t la_samples = pass_samples;
    uint32_t la_rt_fmt[8] = {0};
    bool la_has_c[8] = {false};
    for (uint32_t i = 0; i < la_ncolor && i < 8; i++) {
        if (st.rt.color[i] && la_color[i] != VK_FORMAT_UNDEFINED) {
            la_has_c[i] = true;
            la_rt_fmt[i] = rt_format((int)i);
        }
    }

    const CmdRec *seen_jumps[8] = {0};
    int n_jumps = 0;
    const CmdRec *ret_q = NULL;
    const uint64_t *call_h = NULL;
    uint64_t call_i = 0, call_n = 0;
    uint32_t enqueued = 0;
    bool flip_y = nvn_window_origin() == 0;
    bool depth_minus_one = nvn_depth_mode() == 0;
    bool miss_log = gmem_miss_log_on();

    for (int step = 0; step < 256 && q && enqueued < 16; step++) {
        switch (q->op) {
        case CMD_END:
            if (call_h && call_i < call_n) {
                q = (const CmdRec *)(uintptr_t)call_h[call_i++];
                continue;
            }
            if (ret_q) {
                q = ret_q;
                ret_q = NULL;
                call_h = NULL;
                q = q->size ? (const CmdRec *)((const uint8_t *)q + q->size) : NULL;
                continue;
            }
            return enqueued;
        case CMD_CALL:
            if (!call_h && q->x[0] > 0) {
                call_h = (const uint64_t *)q->extra;
                call_n = q->x[0] > 8 ? 8 : q->x[0];
                call_i = 0;
                ret_q = q;
                q = (const CmdRec *)(uintptr_t)call_h[call_i++];
                continue;
            }
            return enqueued;
        case CMD_JUMP: {
            const CmdRec *tgt = (const CmdRec *)(uintptr_t)q->x[0];
            if (!tgt || tgt <= q || n_jumps >= 8) return enqueued;
            for (int ji = 0; ji < n_jumps; ji++) if (seen_jumps[ji] == tgt) return enqueued;
            seen_jumps[n_jumps++] = tgt;
            q = tgt;
            continue;
        }
        case CMD_BIND_PROGRAM:
            la_prog = (NvnProgram *)(uintptr_t)q->x[0];
            break;
        case CMD_BIND_BLEND: {
            const uint8_t *b = (const uint8_t *)q->extra;
            memcpy(la_blend[b[0] & 7], b, 8);
            break;
        }
        case CMD_BIND_CHANNEL_MASK:
            memcpy(&la_chmask, q->extra, 4);
            break;
        case CMD_BIND_COLOR:
            memcpy(la_color_state, q->extra, 4);
            break;
        case CMD_BIND_DEPTH_STENCIL:
            memcpy(la_ds, q->extra, 8);
            break;
        case CMD_BIND_MULTISAMPLE:
            la_ms_a2c = ((const uint8_t *)q->extra)[0xC] != 0;
            break;
        case CMD_BIND_POLYGON:
            memcpy(la_poly, q->extra, 4);
            break;
        case CMD_BIND_VERTEX_ATTRIB: {
            int n = (int)q->x[0] > 16 ? 16 : (int)q->x[0];
            la_nattrib = n;
            memcpy(la_attrib, q->extra, (size_t)n * 4);
            break;
        }
        case CMD_BIND_VERTEX_STREAM: {
            int n = (int)q->x[0] > 16 ? 16 : (int)q->x[0];
            la_nstream = n;
            memcpy(la_stream, q->extra, (size_t)n * 8);
            break;
        }
        case CMD_SET_STENCIL: {
            if (q->x[6] == 1) {
                int face = (int)q->x[0];
                for (int f = 0; f < 2; f++)
                    if (face & (1 << f)) la_smask[f] = (uint32_t)q->x[1];
            }
            break;
        }
        case CMD_SET_PRIMITIVE_RESTART:
            la_prim_restart = q->x[0] != 0;
            break;
        case CMD_SET_DEPTH_CLAMP:
            la_depth_clamp = q->x[0] != 0;
            break;
        case CMD_SET_RENDER_TARGETS: {
            const struct { uint64_t tex[8]; NvnTextureView views[8]; uint8_t has_view[8]; uint64_t depth;
                           NvnTextureView dview; uint8_t has_dview; } *rt = (const void *)q->extra;
            RtState cand;
            memset(&cand, 0, sizeof cand);
            cand.ncolor = (int)q->x[0] > 8 ? 8 : (int)q->x[0];
            for (int i = 0; i < cand.ncolor; i++) {
                cand.color[i] = (NvnTexture *)(uintptr_t)rt->tex[i];
                cand.cview[i] = rt->views[i];
                cand.has_cview[i] = rt->has_view[i];
            }
            cand.depth = (NvnTexture *)(uintptr_t)rt->depth;
            cand.dview = rt->dview;
            cand.has_dview = rt->has_dview;
            if (!memcmp(&cand, &la_rt, sizeof cand)) break;
            if (!wait_no_depth() || cand.depth || !cand.ncolor || naliases) return enqueued;
            bool ok = true;
            VkFormat nc[8];
            uint32_t nrf[8] = {0};
            bool nhc[8] = {false};
            uint32_t nsamp = 1;
            for (int i = 0; i < 8; i++) nc[i] = VK_FORMAT_UNDEFINED;
            for (int i = 0; i < cand.ncolor; i++) {
                NvnTexture *ct = cand.color[i];
                if (!ct) continue;
                for (int k = 0; k < i; k++) if (cand.color[k] == ct) { ok = false; break; }
                if (!ok) break;
                TexBackend *cb_ = (TexBackend *)ct->backend;
                if (!cb_ || !cb_->image || cb_->bc_vf || cb_->scalable) { ok = false; break; }
                if (cand.has_cview[i] && (cand.cview[i].setmask & 4) && cand.cview[i].format != ct->format) {
                    ok = false; break;
                }
                nhc[i] = true;
                nc[i] = cb_->format;
                nrf[i] = ct->format;
                nsamp = cb_->samples ? cb_->samples : 1u;
            }
            if (!ok) return enqueued;
            la_rt = cand;
            la_ncolor = (uint32_t)cand.ncolor;
            memcpy(la_color, nc, sizeof la_color);
            memcpy(la_rt_fmt, nrf, sizeof la_rt_fmt);
            memcpy(la_has_c, nhc, sizeof la_has_c);
            la_depth = VK_FORMAT_UNDEFINED;
            la_stencil = VK_FORMAT_UNDEFINED;
            la_samples = nsamp;
            break;
        }
        case CMD_DRAW_ARRAYS:
        case CMD_DRAW_ELEMENTS: {
            if (!la_prog || !(la_prog->stage_mask & 1) || !(la_prog->stage_mask & 2)) break;
            uint32_t mode = (uint32_t)q->x[0];
            VkPrimitiveTopology topo;
            uint8_t cls;
            bool native = topology(mode, &topo, &cls);
            if (!native && mode != 6 && mode != 7 && mode != 9) break;
            ShaderKey vk_l = {0}, fk_l = {0};
            vk_l.glsl = fk_l.glsl = 1;
            vk_l.perf = fk_l.perf = trsw_perf();
            vk_l.flip_y = fk_l.flip_y = flip_y;
            vk_l.depth_minus_one = depth_minus_one;
            for (int i = 0; i < la_nattrib; i++) vk_l.attr_kind[i] = (uint8_t)attr_kind(la_attrib[i] & 0xFF);
            for (uint32_t i = 0; i < la_ncolor && i < 8; i++)
                if (la_has_c[i]) fk_l.rt_kind[i] = (uint8_t)rt_kind_key(la_rt_fmt[i]);
            if (miss_log)
                fk_l.no_ds_write = !la_rt.depth || !((la_ds[0] && la_ds[1]) || (la_ds[3] && ((la_smask[0] | la_smask[1]) & 0xFF)));

            uint64_t ph = prog_cache_key_hash(la_prog->stages[0].code_addr, la_prog->stages[1].code_addr, &vk_l, &fk_l);
            VkObjectEntry *pe = vk_object_slot(&prog_cache, ph);
            Prog *la_pr = pe->object;
            if (!la_pr) {
                atomic_store(&program_keys, prog_cache.count);
                la_pr = calloc(1, sizeof *la_pr);
                if (!la_pr) break;
                atomic_store_explicit(&la_pr->urgent, 1, memory_order_relaxed);
                pe->object = la_pr;
                la_pr->used_s = g_exec_s;
                la_pr->used_seq = vk_pending_seq();
                for (int i = 0; i < 2; i++) {
                    la_pr->code[i] = la_prog->stages[i].code_addr;
                    la_pr->cmax[i] = la_prog->stages[i].const_offset ? la_prog->stages[i].const_offset : 0x10000;
                    la_pr->const_bytes[i] = la_prog->stages[i].const_offset ? la_prog->stages[i].const_size : 0;
                }
                la_pr->fs_hash = la_pr->code[1] ? hmix(1469598103934665603ull, (const void *)(uintptr_t)(la_pr->code[1] + 0x30), 0x200) : 0;
                la_pr->vkey = vk_l;
                la_pr->fkey = fk_l;
                la_pr->fkey.emulate_linear_inputs = vk_driver_is_mali() && strstr(g_vk.props.deviceName, "Mali-G1-Ultra") &&
                        maxwell_screen_linear_mask((const uint8_t *)(uintptr_t)la_pr->code[1], la_pr->cmax[1]);
                if (prog_meta_allowed(la_pr)) {
                    la_pr->meta_key_ok[0] = prog_compute_vs_meta_key(la_pr, current_trans_flags(STAGE_VERTEX),
                                                                     current_trans_flags(STAGE_FRAGMENT),
                                                                     &la_pr->meta_h1[0], &la_pr->meta_h2[0]);
                    if (la_pr->meta_key_ok[0] && prog_meta_exists(la_pr->meta_h1[0], la_pr->meta_h2[0])) {
                        run_job_ex(prog_fast_or_translate, la_pr, true);
                        enqueued++;
                        break;
                    }
                    atomic_fetch_add_explicit(&stat_meta_misses, 1, memory_order_relaxed);
                }
                run_translate_ex(translate_program, la_pr, true);
                enqueued++;
                break;
            }
            if (atomic_load_explicit(&la_pr->state, memory_order_acquire) != 1) break;
            if (vk_any_format_no_linear()) break;

            bool dt = la_ds[0] && !nodt && la_depth;
            VkBool32 dw = dt && la_ds[1];
            VkCompareOp dop = dt ? compare_fn(la_ds[2]) : VK_COMPARE_OP_ALWAYS;
            bool sten = la_ds[3] && la_stencil;
            PipeFx fx = {0};
            if (!g_vk.eds) {
                uint8_t cull = vk_l.flip_x ? 0 : la_poly[0];
                VkCullModeFlags cm = cull == 1 ? VK_CULL_MODE_FRONT_BIT : cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
                bool ccw = la_poly[1] == 1;
                bool front_ccw = (ccw != vk_l.flip_y) != (flipw != 0);
                VkFrontFace ff = front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
                VkPrimitiveTopology tp = native ? topo : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
                fx.on = 1; fx.cull = (uint8_t)cm; fx.ff = (uint8_t)ff; fx.topo = (uint8_t)tp;
                fx.dt = dt; fx.dw = (uint8_t)dw; fx.dop = (uint8_t)dop; fx.sten = sten;
                if (sten) {
                    uint32_t ops = la_ds[5] | la_ds[6] << 8 | la_ds[7] << 16;
                    for (int f = 0; f < 2; f++) {
                        uint32_t o = f ? ops >> 12 : ops;
                        fx.sop[f][0] = (uint8_t)stencil_op(o & 0xF);
                        fx.sop[f][1] = (uint8_t)stencil_op((o >> 8) & 0xF);
                        fx.sop[f][2] = (uint8_t)stencil_op((o >> 4) & 0xF);
                        fx.sop[f][3] = (uint8_t)compare_fn(f ? la_ds[4] >> 4 : la_ds[4] & 0xF);
                    }
                }
            }
            uint8_t pre_key = !g_vk.eds2 && (la_prim_restart && native && (mode == 3 || mode == 5));
            PipeKey la_k;
            pipe_key_fill(la_pr, la_ncolor, la_color, la_depth, la_stencil, la_samples, la_chmask, la_color_state[0],
                          la_blend, la_ms_a2c != 0, cls, la_poly[2] != 1, la_depth_clamp, pre_key, &fx,
                          la_nattrib, la_attrib, la_nstream, la_stream, la_rt_fmt, &la_k);
            for (uint32_t i = 0; i < la_k.ncolor && i < 8; i++) {
                if (!la_rt.color[i]) {
                    la_k.write_mask[i] = 0;
                    la_k.blend_on &= (uint8_t)~(1u << i);
                    memset(la_k.blend[i], 0, 8);
                }
            }
            uint64_t lph = hash_words(0xcbf29ce484222325ull, &la_k, sizeof la_k);
            if (!lph) lph = 1;
            VkObjectEntry *pipe_ent = vk_object_slot(&pipe_cache, lph);
            if (!pipe_ent->object) {
                atomic_store(&pipeline_keys, pipe_cache.count);
                Pipe *la_pp = calloc(1, sizeof *la_pp);
                if (!la_pp) break;
                la_pp->k = la_k;
                la_pp->from_lookahead = true;
                pipe_ent->object = la_pp;
                run_job_ex(build_pipeline, la_pp, true);
                enqueued++;
            }
            break;
        }
        default:
            break;
        }
        q = q->size ? (const CmdRec *)((const uint8_t *)q + q->size) : NULL;
    }
    return enqueued;
}
#endif

static void draw(CmdRec *r, bool indexed) {
    PROF_T0();
    draw_(r, indexed);
    PROF_ADD(prof_draw);
}
static uint64_t prof_tp_;
// LARECOMP_TRSW=<MW_PERF_* mask> (shader.h: 1 NMINMAX, 2 IPA, 4 VSTRIM - MHGU gu-native's translator switches): the
// programs drawn translated with them (ShaderKey.perf: programs of their own). LARECOMP_AB=<frames>:trsw alternates
// them in one run - side 1 the mask, side 0 none. By default IPA + VSTRIM on Mali (vendor 0x13B5); off elsewhere;
// LARECOMP_TRSW=0 turns it off.
static uint8_t trsw_perf(void) {
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("LARECOMP_TRSW");
        m = e ? (int)(strtol(e, NULL, 0) & 7) : g_vk.props.vendorID == 0x13B5 ? (MW_PERF_IPA | MW_PERF_VSTRIM) : 0;
        if (m) LOG("[vk] shaders: translator switches %d (NMINMAX %d, IPA %d, VSTRIM %d)%s\n", m, m & 1, m >> 1 & 1, m >> 2 & 1,
                   vk_ab("trsw") >= 0 ? ", alternated (LARECOMP_AB)" : "");
    }
    if (!m) return 0;
    return AB("trsw") == 0 ? 0 : (uint8_t)m;
}

static bool tex_in_list(NvnTexture *const *list, int count, const NvnTexture *t) {
    for (int i = 0; i < count; i++) if (list[i] == t) return true;
    return false;
}

static void add_disqualified_tex(NvnTexture *disq[96], int *ndisq, NvnTexture *t) {
    if (!t || tex_in_list(disq, *ndisq, t) || *ndisq >= 96) return;
    disq[(*ndisq)++] = t;
}

static int local_read_max_atts(void) {
    uint32_t m = g_vk.props.limits.maxPerStageDescriptorInputAttachments < g_vk.props.limits.maxDescriptorSetInputAttachments
               ? g_vk.props.limits.maxPerStageDescriptorInputAttachments
               : g_vk.props.limits.maxDescriptorSetInputAttachments;
    return m < 8u ? (int)m : 8;
}

static Prog *local_read_fallback_prog(ShaderKey *vkey, ShaderKey *fkey, bool keep) {
    memset(fkey->local_read_slot, 0, sizeof fkey->local_read_slot);
    memset(fkey->local_read_att, 0, sizeof fkey->local_read_att);
    Prog *fb_pr = get_program(st.program, vkey, fkey, keep && urgent_shaders_on());
    if (fb_pr && keep) wait_built_job(&fb_pr->state, &fb_pr->urgent, fb_pr, fb_pr->code[1]);
    if (fb_pr && !atomic_load(&fb_pr->state)) stat_skipped_building++;
    return (fb_pr && atomic_load(&fb_pr->state) == 1) ? fb_pr : NULL;
}

static bool local_read_pred_layout(uint32_t draw_w, bool elig[8], NvnTexture *pt[8], VkFormat pf[8],
                                   uint32_t pew[8], uint32_t peh[8], uint32_t *minw_out, uint32_t *minh_out) {
    memset(elig, 0, 8 * sizeof elig[0]);
    memset(pt, 0, 8 * sizeof pt[0]);
    memset(pf, 0, 8 * sizeof pf[0]);
    memset(pew, 0, 8 * sizeof pew[0]);
    memset(peh, 0, 8 * sizeof peh[0]);

    bool using_cur_pass = in_pass && !st.rt_dirty && !(draw_w & pass_dup_null);
    if (using_cur_pass) {
        for (int i = 0; i < st.rt.ncolor && i < 8; i++) {
            pt[i] = pass_color_tex[i];
            elig[i] = pass_samples == 1 && pass_color_view[i] != VK_NULL_HANDLE && pass_color_tex[i] != NULL &&
                      vk_tex_can_input_att(pass_color_tex[i]);
            pf[i] = pass_color[i];
            pew[i] = pass_att_w[i];
            peh[i] = pass_att_h[i];
        }
        *minw_out = pass_w;
        *minh_out = pass_h;
        return true;
    }

    const NvnTexture *all[9];
    const TexBackend *all_b[9];
    int nall = 0;
    for (int i = 0; i < st.rt.ncolor && i < 8; i++) {
        if (!st.rt.color[i]) continue;
        const TexBackend *tb = st.rt.color[i]->backend;
        if (!tb || !tb->image) return false;
        all[nall] = st.rt.color[i];
        all_b[nall++] = tb;
    }
    if (st.rt.depth) {
        const TexBackend *db = st.rt.depth->backend;
        if (!db || !db->image) return false;
        all[nall] = st.rt.depth;
        all_b[nall++] = db;
    }
    for (int i = 0; i < nall; i++) {
        if (!all_b[i]->scalable) continue;
        uint8_t sg = all_b[i]->rs_group;
        for (int k = 0; k < nall; k++) {
            if (all[k]->width == all[i]->width && all[k]->height == all[i]->height &&
                !all_b[k]->rs_group && sg && (all[k]->target == 1 || all[k]->target == 4) && all[k]->samples <= 1)
                return false;
        }
        break;
    }

    VkFormat pvf_raw[8] = {0};
    uint32_t plv[8] = {0}, ply[8] = {0};
    uint32_t minw = UINT32_MAX, minh = UINT32_MAX;
    for (int i = 0; i < st.rt.ncolor && i < 8; i++) {
        NvnTexture *t = st.rt.color[i];
        if (!t) continue;
        const TexBackend *b = t->backend;
        if (b->bc_vf && st.rt.has_cview[i]) return false;
        bool view_fmt = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 4);
        if (view_fmt && vk_format(t->format) != b->format &&
            rt_kind(st.rt.cview[i].format) != rt_kind(t->format))
            continue;
        if (b->base_type == VK_IMAGE_VIEW_TYPE_3D) return false;
        uint32_t lv = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 1) ? st.rt.cview[i].base_level : 0;
        VkFormat vf = vk_view_format(t, b, st.rt.has_cview[i] ? &st.rt.cview[i] : NULL);
        VkFormat view_fmt_raw = vk_sampled_format(t, &st.rt.cview[i], st.rt.has_cview[i] != 0);
        uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
        uint32_t rlv = lv > b->skip ? lv - b->skip : 0;
        if (b->levels && rlv >= b->levels) rlv = b->levels - 1;
        uint32_t rly = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 2) ? st.rt.cview[i].min_layer : 0;
        if (b->layers && rly >= b->layers) rly = b->layers - 1;

        pt[i] = t;
        pvf_raw[i] = view_fmt_raw;
        plv[i] = rlv;
        ply[i] = rly;
        elig[i] = lv == 0 && b->can_input_att && b->samples == 1 && !b->bc_vf &&
                  vk_format(t->format) == b->format && view_fmt_raw == vf;
        pf[i] = elig[i] ? vf : VK_FORMAT_UNDEFINED;
        pew[i] = ew;
        peh[i] = eh;
        if (ew < minw) minw = ew;
        if (eh < minh) minh = eh;
    }
    if (st.rt.depth) {
        const TexBackend *db = st.rt.depth->backend;
        if (renderer_format_is_depth(st.rt.depth->format)) {
            uint32_t lv = st.rt.has_dview && (st.rt.dview.setmask & 1) ? st.rt.dview.base_level : 0;
            uint32_t ew = level_extent(db->width, lv), eh = level_extent(db->height, lv);
            if (ew < minw) minw = ew;
            if (eh < minh) minh = eh;
        }
    }
    if (minw == UINT32_MAX || minh == UINT32_MAX) return false;
    for (int i = 1; i < st.rt.ncolor && i < 8; i++)
        for (int j = 0; j < i && pt[i]; j++) {
            if (pt[j] != pt[i] || pvf_raw[j] != pvf_raw[i] || plv[j] != plv[i] || ply[j] != ply[i]) continue;
            bool wi = (st.channel_mask >> (i * 4)) & 0xF, wj = (st.channel_mask >> (j * 4)) & 0xF;
            int drop = wj || !wi ? i : j;
            pt[drop] = NULL;
            elig[drop] = false;
            pf[drop] = VK_FORMAT_UNDEFINED;
        }
    for (int i = 0; i < st.rt.ncolor && i < 8; i++)
        if (pt[i] && (!elig[i] || pew[i] != minw || peh[i] != minh)) return false;
    *minw_out = minw;
    *minh_out = minh;
    return true;
}

static void stage_fill_local_read(const Prog *ref_pr, uint64_t fs_hash, ShaderKey *fk) {
    memset(fk->local_read_slot, 0, sizeof fk->local_read_slot);
    memset(fk->local_read_att, 0, sizeof fk->local_read_att);
    int max_lr = local_read_max_atts();
    if (!g_vk.classic_roaa || max_lr <= 0 || !ref_pr || !ref_pr->vi || !ref_pr->fi) return;
    const ShaderInfo *vi = ref_pr->vi, *fi = ref_pr->fi;
    if (!vi->screen_uv_mask || !fi->ntex || !st.rt.ncolor || !st.tpool || !st.spool) return;

    static int fb_off = -1, fb_always = -1, fb_copy = -1;
    if (fb_off < 0) {
        fb_off = getenv("LARECOMP_NO_FEEDBACK") != NULL;
        fb_always = getenv("LARECOMP_FEEDBACK_ALWAYS") != NULL;
        fb_copy = getenv("LARECOMP_FEEDBACK_COPY") != NULL;
    }
    extern int vk_ab(const char *what);
    if (fb_off || fb_always || fb_copy || AB("copy") == 1) return;

    if (st.viewport[0][0] != 0.0f || st.viewport[0][1] != 0.0f ||
        st.viewport[0][2] <= 0.0f || st.viewport[0][3] <= 0.0f) return;
    extern float widescreen_effect_stretch(uint64_t fs_hash);
    if (widescreen_effect_stretch(fs_hash) > 1.0f) return;
    extern bool widescreen_ui_centred(void);
    if (widescreen_ui_centred() && st.rt.color[0] && st.rt.color[0]->backend &&
        ((const TexBackend *)st.rt.color[0]->backend)->rs_group == RS_OUT) return;
    if (st.rt.color[0] && renderer_texture_presented(st.rt.color[0])) return;

    bool elig[8];
    NvnTexture *pt[8];
    VkFormat pf[8];
    uint32_t pew[8], peh[8], pred_minw = 0, pred_minh = 0;
    const uint32_t draw_w = draw_writes(ref_pr);
    if (!local_read_pred_layout(draw_w, elig, pt, pf, pew, peh, &pred_minw, &pred_minh)) return;

    NvnTexture *disq[96];
    int ndisq = 0;
    if (scene_up.t) add_disqualified_tex(disq, &ndisq, scene_up.t);
    for (int i = 0; i < st.rt.ncolor && i < 8; i++) {
        if (!pt[i]) continue;
        for (int j = i + 1; j < st.rt.ncolor && j < 8; j++)
            if (pt[j] == pt[i]) add_disqualified_tex(disq, &ndisq, pt[i]);
    }
    for (int i = 0; i < vi->ntex && i < 64; i++) {
        NvnTexture *vt = shader_texture_object(0, (ShaderTexture *)&vi->tex[i]);
        if (vt) add_disqualified_tex(disq, &ndisq, vt);
    }

    int8_t cand_att[64];
    NvnTexture *cand_tex[64];
    for (int i = 0; i < 64; i++) { cand_att[i] = -1; cand_tex[i] = NULL; }

    for (int i = 0; i < fi->ntex && i < 64; i++) {
        const ShaderTexture *st_ = &fi->tex[i];
        NvnTexEntry *e = shader_texture_entry(1, (ShaderTexture *)st_);
        if (!e || !e->tex || !is_attachment_entry(e)) continue;
        NvnTexture *t = e->tex;
        if (naliases && alias_read(t) != t) {
            add_disqualified_tex(disq, &ndisq, t);
            add_disqualified_tex(disq, &ndisq, alias_read(t));
            continue;
        }
        if (tex_in_list(disq, ndisq, t)) continue;

        bool ok = st_->local_read_var >= 1u && st_->local_read_var <= 32u &&
                  ((vi->screen_uv_mask >> (st_->local_read_var - 1u)) & 1u) != 0u &&
                  !((fk->soft_linear >> i) & 1ull) &&
                  st_->type == TEXTYPE_2D && st_->sampled && !st_->shadow && !st_->is_image && !st_->bindless;
        int att = -1;
        if (ok) {
            for (int a = 0; a < st.rt.ncolor && a < 8; a++)
                if (pt[a] == t && elig[a]) { att = a; break; }
            if (att < 0 || (!g_vk.roaa_color && ((draw_w >> att) & 1u))) ok = false;
        }
        if (ok) {
            uint32_t lv0 = e->has_view && (e->view.setmask & 1) ? e->view.base_level : 0;
            uint32_t nlv = e->has_view && (e->view.setmask & 1) && e->view.num_levels ? e->view.num_levels
                         : (t->levels > lv0 ? t->levels - lv0 : 1);
            uint32_t ly0 = e->has_view && (e->view.setmask & 2) ? e->view.min_layer : 0;
            uint32_t nly = e->has_view && (e->view.setmask & 2) && e->view.num_layers ? e->view.num_layers : 1;
            if (lv0 != 0 || ly0 != 0 || nly != 1) ok = false;
            if (!view_overlaps_rt(e, &st.rt.cview[att], st.rt.has_cview[att] != 0)) ok = false;
            if (!vk_tex_can_input_att(t)) ok = false;
            VkFormat sf = vk_sampled_format(t, &e->view, e->has_view);
            if (sf == VK_FORMAT_UNDEFINED || sf != pf[att] || vk_format_is_int(pf[att])) ok = false;
            if (!vk_view_is_identity_swizzle(t, &e->view, e->has_view)) ok = false;
            if (!vk_view_is_identity_swizzle(t, &st.rt.cview[att], st.rt.has_cview[att] != 0)) ok = false;
            if (pew[att] != pred_minw || peh[att] != pred_minh) ok = false;
            if (fabsf((float)t->width - st.viewport[0][2]) > 1e-3f ||
                fabsf((float)t->height - st.viewport[0][3]) > 1e-3f) ok = false;
            if (ok) {
                uint64_t h = shader_texture_handle(1, st_);
                uint32_t tsc = (uint32_t)(h >> 20) & 0xFFF;
                if (tsc >= (uint32_t)st.spool->count) ok = false;
                else {
                    const NvnSamplerDesc *sd = &((const NvnSamplerDesc *)st.spool->entries)[tsc];
                    if (sd->compare_mode != 0) ok = false;
                    if (nlv > 1 && (sd->lod_min > 0.0f || sd->lod_bias > 0.0f)) ok = false;
                }
            }
        }
        if (!ok) {
            add_disqualified_tex(disq, &ndisq, t);
            continue;
        }
        cand_att[i] = (int8_t)att;
        cand_tex[i] = t;
    }

    int reserved = 0;
    NvnTexture *acc[8] = {0};
    int nacc = 0;
    for (int i = 0; i < fi->ntex && i < 64; i++) {
        if (cand_att[i] < 0 || tex_in_list(disq, ndisq, cand_tex[i]) || tex_in_list(acc, nacc, cand_tex[i])) continue;
        int need = 0;
        for (int j = i; j < fi->ntex && j < 64; j++)
            if (cand_att[j] >= 0 && cand_tex[j] == cand_tex[i]) need++;
        if (reserved + need > max_lr) {
            add_disqualified_tex(disq, &ndisq, cand_tex[i]);
            continue;
        }
        acc[nacc++] = cand_tex[i];
        reserved += need;
    }

    int n = 0;
    for (int i = 0; i < fi->ntex && i < 64 && n < 8; i++) {
        if (cand_att[i] < 0 || !tex_in_list(acc, nacc, cand_tex[i])) continue;
        fk->local_read_slot[n] = (uint8_t)(i + 1);
        fk->local_read_att[n] = (uint8_t)cand_att[i];
        n++;
    }
}

static void update_draw_snapshots_ex(uint32_t draw_w, bool check_dup) {
    snap_reason = "draw-depthwrite";
    if (st.rt.depth && st.ds[0] && st.ds[1]) {
        bool fb = false;
        for (int k = 0; k < nfeedback; k++) fb |= feedback_tex[k] == st.rt.depth;
        for (int k = 0; k < ninplace; k++) fb |= inplace_tex[k] == st.rt.depth;
        if (fb) snapshots_mark_fb_dirty(st.rt.depth);
        else snapshots_invalidate(st.rt.depth);
    }
    if (check_dup && in_pass && (draw_w & pass_dup_null)) st.rt_dirty = true, prof_dirty[2]++;
    snap_reason = "draw-colorwrite";
    for (int i = 0; i < st.rt.ncolor; i++) {
        if ((draw_w >> i) & 1) {
            bool fb = false;
            for (int k = 0; k < nfeedback; k++) fb |= feedback_tex[k] == st.rt.color[i];
            for (int k = 0; k < ninplace; k++) fb |= inplace_tex[k] == st.rt.color[i];
            if (fb) snapshots_mark_fb_dirty(st.rt.color[i]);
            else snapshots_invalidate(st.rt.color[i]);
        }
    }
}

static void draw_(CmdRec *r, bool indexed) {
    if (prof) prof_tp_ = SDL_GetTicksNS();
    scene_up.t = NULL;
    if (!st.program) { stat_skipped++; return; }
    ShaderKey vkey = {0}, fkey = {0};
    vkey.glsl = fkey.glsl = 1;
    vkey.perf = fkey.perf = trsw_perf();
    vkey.flip_y = fkey.flip_y = nvn_window_origin() == 0;
    vkey.depth_minus_one = nvn_depth_mode() == 0;
    for (int i = 0; i < st.nattrib; i++) vkey.attr_kind[i] = (uint8_t)attr_kind(st.attrib[i] & 0xFF);
    for (int i = 0; i < st.rt.ncolor; i++) if (st.rt.color[i]) fkey.rt_kind[i] = (uint8_t)rt_kind_key(rt_format(i));
#ifdef __ANDROID__
    if (gmem_miss_log_on())  // (copy mode: early depth tests for the shaders that log misses - ShaderKey)
        fkey.no_ds_write = !st.rt.depth || !((st.ds[0] && st.ds[1]) || (st.ds[3] && ((st.stencil_mask[0] | st.stencil_mask[1]) & 0xFF)));
#endif
    bool keep = false;  // (a target built once and kept: wait for the shader and pipeline - wait_built_job)
    uint8_t keep_reason = 0;
    static int wait_scene_arr = -1;
    if (wait_scene_arr < 0) {
        const char *e = getenv("LARECOMP_WAIT_SCENE_ARRAY");
        wait_scene_arr = e && atoi(e) != 0;
    }
    {   // (the same targets as the previous draw, same frame: their answer again - reading 6 texture objects a draw
        // showed up)
        static NvnTexture *kc[8], *kd;
        static int kn = -1;
        static bool kkeep;
        static uint8_t kreason;
        static uint64_t kframe = ~0ull;
        uint64_t frame = renderer_present_count();
        if (kn != st.rt.ncolor || memcmp(kc, st.rt.color, sizeof kc) || kd != st.rt.depth || kframe != frame) {
            kn = st.rt.ncolor;
            memcpy(kc, st.rt.color, sizeof kc);
            kd = st.rt.depth;
            kframe = frame;
            kkeep = !st.rt.depth && st.rt.ncolor && wait_no_depth();
            kreason = kkeep ? 1u : 0u;
            for (int i = 0; i < st.rt.ncolor; i++) {  // (every target: rt_one_off records each one's frame)
                NvnTexture *ct = st.rt.color[i];
                bool once = rt_one_off(ct, frame);
                bool scene_arr = !wait_scene_arr && st.rt.depth != NULL && ct && ct->target == 4 && ct->levels <= 1 &&
                                 !once && vk_texture_scale_group(ct) == RS_SCENE;
                bool pers = !scene_arr && rt_is_persistent(ct);
                if (pers) kreason |= 2u;
                if (once && !st.rt.depth) kreason |= 4u;
                kkeep |= pers | (once && !st.rt.depth);
            }
            if (!st.rt.ncolor && rt_depth_once(st.rt.depth, frame)) kkeep = true, kreason |= 4u;
        }
        keep = kkeep;
        keep_reason = kreason;
    }
    g_cur_keep_reason = keep ? keep_reason : 0;
    ShaderKey vbase = vkey, fbase = fkey;
    bool want_sl = vk_any_format_no_linear();
    bool masks_done = false, lr_done = false;
    if (want_sl || g_vk.classic_roaa) {
        bool last_prog_ok = last_prog && atomic_load(&last_prog->state) == 1 &&
                            last_prog->code[0] == st.program->stages[0].code_addr &&
                            last_prog->code[1] == st.program->stages[1].code_addr &&
                            last_prog->vkey.flip_y == vkey.flip_y && last_prog->vkey.flip_x == vkey.flip_x;
        if (last_prog_ok && want_sl) {
            stage_fill_soft_linear(0, last_prog->vi, &vkey);
            stage_fill_soft_linear(1, last_prog->fi, &fkey);
            masks_done = true;
        }
        if (last_prog_ok && g_vk.classic_roaa && last_prog->vi->screen_uv_mask) {
            stage_fill_local_read(last_prog, last_prog->fs_hash, &fkey);
            lr_done = true;
        }
    }
    Prog *pr = get_program(st.program, &vkey, &fkey, keep && urgent_shaders_on());
    if (pr && keep) wait_built_job(&pr->state, &pr->urgent, pr, pr->code[1]);
    if (lr_done && fkey.local_read_slot[0] && (!pr || atomic_load(&pr->state) != 1)) {
        memset(fkey.local_read_slot, 0, sizeof fkey.local_read_slot);
        memset(fkey.local_read_att, 0, sizeof fkey.local_read_att);
        pr = get_program(st.program, &vkey, &fkey, keep && urgent_shaders_on());
        if (pr && keep) wait_built_job(&pr->state, &pr->urgent, pr, pr->code[1]);
    }
    if (masks_done && (vkey.soft_linear || fkey.soft_linear) && (!pr || atomic_load(&pr->state) == 2)) {
        vkey = vbase;
        fkey = fbase;
        pr = get_program(st.program, &vkey, &fkey, keep && urgent_shaders_on());
        if (pr && keep) wait_built_job(&pr->state, &pr->urgent, pr, pr->code[1]);
    }
    if (pr && !atomic_load(&pr->state)) stat_skipped_building++;
    if (!pr || atomic_load(&pr->state) != 1) {
        stat_skipped++;
        skip_note("shader");
        if (pr && !atomic_load(&pr->state)) prog_bump(pr);
        return;
    }
    static int draw_any_dbg = -1;
    if (draw_any_dbg < 0)
        draw_any_dbg = getenv("LARECOMP_SKIP_FSHASH") || getenv("LARECOMP_SKIPVS") || getenv("LARECOMP_LOG_FS_VB") ||
                       getenv("LARECOMP_LOG_FSHASH") || getenv("LARECOMP_COUNT_FS") || getenv("LARECOMP_LOG_MENUCLIP") ||
                       getenv("LARECOMP_LOG_FSHASH_FROM") || getenv("LARECOMP_WATCH_DRAWS") || getenv("LARECOMP_LOG_RT") ||
                       getenv("LARECOMP_LOG_RT3D") || getenv("LARECOMP_LOG_UI") || getenv("LARECOMP_FIND_PROJ") ||
                       getenv("LARECOMP_VK_NO_CULL") || getenv("LARECOMP_LOG_DRAW_BUFS") || getenv("LARECOMP_COPY_TRACE");
    if (!masks_done && want_sl) {
        ShaderKey vk2 = vkey, fk2 = fkey;
        stage_fill_soft_linear(0, pr->vi, &vk2);
        stage_fill_soft_linear(1, pr->fi, &fk2);
        if (vk2.soft_linear || fk2.soft_linear) {
            Prog *sl = get_program(st.program, &vk2, &fk2, keep && urgent_shaders_on());
            if (sl && keep) wait_built_job(&sl->state, &sl->urgent, sl, sl->code[1]);
            int sl_state = sl ? atomic_load(&sl->state) : 2;
            if (sl_state == 0) { stat_skipped_building++; stat_skipped++; skip_note("shader"); return; }
            if (sl_state == 1) { vkey = vk2; fkey = fk2; pr = sl; }
        }
    }
    if (!lr_done && g_vk.classic_roaa && pr->vi->screen_uv_mask) {
        ShaderKey fk2 = fkey;
        stage_fill_local_read(pr, pr->fs_hash, &fk2);
        if (fk2.local_read_slot[0]) {
            Prog *lr = get_program(st.program, &vkey, &fk2, keep && urgent_shaders_on());
            if (lr && keep) wait_built_job(&lr->state, &lr->urgent, lr, lr->code[1]);
            if (lr && atomic_load(&lr->state) == 1) { fkey = fk2; pr = lr; }
        }
    }
    if (pr && atomic_load(&pr->state) == 1 && (pr->vi->ntex || pr->fi->ntex)) {  // (integer textures: their own variant)
        tex_int_kinds(0, pr->vi, &vkey.tex_uint, &vkey.tex_sint);
        tex_int_kinds(1, pr->fi, &fkey.tex_uint, &fkey.tex_sint);
        uint32_t m[4] = {vkey.tex_uint, vkey.tex_sint, fkey.tex_uint, fkey.tex_sint};
        if (m[0] | m[1] | m[2] | m[3]) {  // (the variant memoized on the program: get_program's one-entry memo stays
            Prog *base = pr;              // on the plain keys)
            if (base->ivar && !memcmp(base->ivar_mask, m, sizeof m)) {
                pr = prog_used(base->ivar);
                if (pr && keep) wait_built_job(&pr->state, &pr->urgent, pr, pr->code[1]);
            } else {
                pr = get_program(st.program, &vkey, &fkey, keep && urgent_shaders_on());
                if (pr && keep) wait_built_job(&pr->state, &pr->urgent, pr, pr->code[1]);
                if (pr && atomic_load(&pr->state) == 1) base->ivar = pr, memcpy(base->ivar_mask, m, sizeof m);
            }
            if (pr && !atomic_load(&pr->state)) stat_skipped_building++;
            if (!pr || atomic_load(&pr->state) != 1) { mali_end_none_pass_on_skip(); stat_skipped++; skip_note("shader"); return; }
        }
    }
    {   // fragment-shader hash precomputed once per Prog (interior backdrop, shadows, skip lists, item twinkle)
        uint64_t fs = st.program->stages[1].code_addr, last_hash = pr->fs_hash;
        if (__builtin_expect(draw_any_dbg, 0)) {
            static uint64_t skip[128];  // (bisecting a frame's shaders: many at once)
            static int nskip = -1;
            if (nskip < 0) {
                nskip = 0;
                for (const char *p = getenv("LARECOMP_SKIP_FSHASH"); p && *p && nskip < 128;) {
                    skip[nskip++] = strtoull(p, (char **)&p, 16);
                    while (*p == ',' || *p == '+') p++;
                }
            }
            for (int i = 0; i < nskip; i++) if (last_hash == skip[i]) { stat_skipped++; return; }
        }
        {   // Video > Shadows off (g_settings.shadows; LARECOMP_SHADOWS=0 / 1 over it): the draws of a depth-only pass into a
            // target outside the 3D scene's skipped - the shadow maps (the sun's: 896x896, 3 layers, every frame). Not the
            // small single-layer one, the map of what stands above the ground (rt_depth_once: 192x192, one frame now and
            // then): without it the game finds no roof anywhere, and it rained inside stables and houses.
            static int env = -2;
            if (env == -2) env = getenv("LARECOMP_SHADOWS") ? atoi(getenv("LARECOMP_SHADOWS")) != 0 : -1;
            NvnTexture *dt = st.rt.ncolor == 0 ? st.rt.depth : NULL;
            if (!(env >= 0 ? env : g_settings.shadows) && AB("shadow") != 1 && dt && vk_texture_scale_group(dt) != RS_SCENE &&
                (dt->target == 4 || dt->width > 256 || dt->height > 256)) {
                stat_skipped++;
                return;
            }
        }
        if (__builtin_expect(draw_any_dbg, 0)) {
            {   // LARECOMP_SKIPVS=1 (diagnosis): build/skipvs.txt lists vertex shader code addresses or fragment shader hashes
                static uint64_t vskip[32], vskip_frame = ~0ull;
                static int nvskip, vskip_on = -1;
                if (vskip_on < 0) vskip_on = getenv("LARECOMP_SKIPVS") != NULL;
                if (vskip_on) {
                    uint64_t now = renderer_present_count();
                    if (now / 15 != vskip_frame) {
                        vskip_frame = now / 15;
                        char buf[512] = "";
                        FILE *f = fopen("build/skipvs.txt", "rb");
                        if (f) { buf[fread(buf, 1, sizeof buf - 1, f)] = 0; fclose(f); }
                        int n = 0;
                        for (const char *p = buf; *p && n < 32;) {
                            while (*p && !isxdigit((unsigned char)*p)) p++;
                            if (!*p) break;
                            vskip[n++] = strtoull(p, (char **)&p, 16);
                        }
                        if (n != nvskip) LOG("[vk] skipvs: %d vertex shaders skipped\n", n);
                        nvskip = n;
                    }
                    for (int i = 0; i < nvskip; i++)
                        if (st.program->stages[0].code_addr == vskip[i] || last_hash == vskip[i]) { stat_skipped++; return; }
                }
            }
            {   // LARECOMP_LOG_FS_VB=<fs hash>:<stream> (diagnosis)
                static uint64_t want = ~0ull, last_frame = ~0ull;
                static int ws;
                if (want == ~0ull) {
                    const char *e = getenv("LARECOMP_LOG_FS_VB");
                    unsigned long long h;
                    want = e && sscanf(e, "%llx:%d", &h, &ws) == 2 ? h : 0;
                }
                if (want && last_hash == want && renderer_present_count() != last_frame && ws >= 0 && ws < 16 &&
                    st.vbuf[ws].addr && st.vbuf[ws].size >= 16) {
                    last_frame = renderer_present_count();
                    const float *v = (const float *)(uintptr_t)st.vbuf[ws].addr;
                    LOG("[fsvb] frame %llu stream %d %llx: %g %g %g %g\n", (unsigned long long)last_frame, ws,
                        (unsigned long long)st.vbuf[ws].addr, v[0], v[1], v[2], v[3]);
                }
            }
            if (g_debug_frame && getenv("LARECOMP_LOG_FSHASH")) LOG("[fshash] fs=%llx hash %016llx\n", (unsigned long long)fs, (unsigned long long)last_hash);
            {   // LARECOMP_COUNT_FS=<fs hash> (diagnosis)
                static uint64_t want = ~0ull, frame = ~0ull;
                static unsigned n, last_n = ~0u;
                if (want == ~0ull) want = getenv("LARECOMP_COUNT_FS") ? strtoull(getenv("LARECOMP_COUNT_FS"), NULL, 16) : 0;
                if (want) {
                    uint64_t f = renderer_present_count();
                    if (f != frame) {
                        if (n != last_n) LOG("[fscount] frame %llu: %u draws\n", (unsigned long long)frame, n);
                        last_n = n, n = 0, frame = f;
                    }
                    if (last_hash == want) n++;
                }
            }
        }
        g_cur_fs_hash = last_hash;
        {   // Video > Effects (settings.h; effects.h: the programs, SavageWindRecomp's): an effect turned off has its draws
            // skipped - Bloom: its targets cleared instead, so the glow added over the scene is black; Ambient occlusion:
            // its last pass's target cleared to 1 (unoccluded), so the composite reads none. Less GPU work for a flatter
            // picture: for phones at their GPU's limit (Mali). LARECOMP_AB=<frames>:bloom / dof / ao / lights / shafts,
            // / grass, or :fx for all six (measuring): the effect drawn on side B even while it is off. Each effect's first draw
            // found is logged once ("[fx] ..."): its programs are in this game version.
            const uint64_t h = last_hash;
#define FX_DRAWN(name) (AB(name) == 1 || AB("fx") == 1)
            static unsigned fx_seen;
#define FX_SEEN(bit, name) \
    do { if (!(fx_seen & (bit))) fx_seen |= (bit), LOG("[fx] %s: its draws found (fs %016llx)\n", name, (unsigned long long)h); } while (0)
            if (!g_settings.bloom && !FX_DRAWN("bloom")) {
                bool bloom = false;
                for (int i = 0; i < st.rt.ncolor; i++) {
                    NvnTexture *t = st.rt.color[i];
                    if (t && fx_bloom_target(h, t->target, t->format, t->width, t->height, t->samples)) {
                        static const float zero[4];
                        clear(i, 0, zero, 0xF, false, 0, false, 0, 0);
                        bloom = true;
                    }
                }
                if (bloom) { FX_SEEN(1, "bloom"); stat_skipped++; return; }
            }
            if (!g_settings.depth_of_field && h == FX_DOF_BLUR && !FX_DRAWN("dof")) {
                FX_SEEN(2, "depth of field");
                stat_skipped++;
                return;
            }
            if (!g_settings.ambient_occlusion && (h == FX_AO_DRAW || h == FX_AO_BLUR || h == FX_AO_LAST) && !FX_DRAWN("ao")) {
                FX_SEEN(4, "ambient occlusion");
                if (h == FX_AO_LAST && st.rt.ncolor > 0 && st.rt.color[0]) {
                    static const float one[4] = {1.0f, 1.0f, 1.0f, 1.0f};
                    clear(0, 0, one, 0xF, false, 0, false, 0, 0);
                }
                stat_skipped++;
                return;
            }
            if (!g_settings.local_lights && h == FX_LOCAL_LIGHTS && !FX_DRAWN("lights")) {
                FX_SEEN(8, "lamp and torch light");
                stat_skipped++;
                return;
            }
            if (!g_settings.light_shafts && h == FX_LIGHT_SHAFTS && !FX_DRAWN("shafts")) {
                FX_SEEN(16, "light shafts");
                stat_skipped++;
                return;
            }
            if (!g_settings.grass && fx_grass(h) && !FX_DRAWN("grass")) {
                FX_SEEN(32, "grass");
                stat_skipped++;
                return;
            }
#undef FX_SEEN
#undef FX_DRAWN
        }
        {   // Widescreen: a menu's layout pane that shows a picture of the world (the blurred world behind the pause
            // menu: a copy of the scene, a target widened to the window's shape) widens with it - drawn in the middle
            // 16:9 part, its sides were black
            extern bool widescreen_ui_centred(void);
            g_wide_backdrop = false;
            NvnTexture *rt = st.rt.ncolor ? st.rt.color[0] : NULL, *t;
            float sx, sy;
            if (widescreen_ui_centred() && rt && vk_texture_scale_group(rt) == RS_OUT && pr->fi && pr->fi->ntex &&
                (t = shader_texture_object(1, &pr->fi->tex[0])) && t->target == 1) {
                renderer_texture_scale(t, &sx, &sy);
                g_wide_backdrop = sx > sy * 1.01f || sx < sy * 0.99f;
            }
            // A menu layout's pane or text, clipped to the 16:9 screen's part (scissor_rect): the pages slide in and out
            // past its sides when the menu turns to another (Inventory, System), and on the wide screen those sides
            // showed them (2026-10-28) - not the panes as wide as the layout (the bars across the top and bottom, the
            // dimming) nor the pictures of the widened world (the blurred world, the 3D Link) where they sit centred -
            // the page layer slides off the middle with the page (its next page showed past the screen's side)
            g_off_layout = false;
            const Range *u = &st.ubuf[0][0];
            if (widescreen_ui_centred() && rt && vk_texture_scale_group(rt) == RS_OUT && u->addr && u->size >= 64) {
                // (text: one matrix, its constants shorter than a pane's - the labels, not clipped, slid past the sides)
                const float *f = (const float *)(uintptr_t)u->addr;
                bool layout = f[12] == 0 && f[13] == 0 && f[14] == -1.0f;
                bool picture = g_wide_backdrop && u->size >= 0x230 && fabsf(f[19]) < 1.0f;
                g_off_layout = layout && (f[15] > 1.0f || (f[15] == 0 && u->size >= 0x230 && !picture && !full_width_window(f)));
            }
            {   // LARECOMP_LOG_MENUCLIP=1 (diagnosis): the layout draws of the frames where a pane sits past the 16:9 sides
                static int on = -1;
                if (on < 0) on = getenv("LARECOMP_LOG_MENUCLIP") != NULL;
                const float *f = u->addr && u->size >= 0x230 ? (const float *)(uintptr_t)u->addr : NULL;
                extern bool framepace_in_menu(void);
                if (on && rt && f && f[12] == 0 && f[13] == 0 && f[14] == -1.0f && (fabsf(f[19]) > 500.0f || f[15] > 1.0f)) {
                    static uint64_t fr;
                    static int n;
                    if (fr != renderer_present_count()) fr = renderer_present_count(), n = 0;
                    if (n++ < 40)
                        LOG("[mclip] frame %llu fs %016llx rt %ux%u group %d x %.1f w15 %.2f off %d menu %d wide %d\n",
                            (unsigned long long)fr, (unsigned long long)last_hash, rt->width, rt->height,
                            (int)vk_texture_scale_group(rt), f[19], f[15], g_off_layout, framepace_in_menu(), g_wide_backdrop);
                }
            }
        }
        {   // LARECOMP_LOG_FSHASH_FROM=<frame>: each fragment shader drawn from that frame on, once (with its target)
            static long from = -2;
            if (from == -2) from = getenv("LARECOMP_LOG_FSHASH_FROM") ? atol(getenv("LARECOMP_LOG_FSHASH_FROM")) : -1;
            if (from >= 0 && (long)renderer_present_count() >= from) {
                static uint64_t seen[512];
                static int nseen;
                bool f = false;
                for (int i = 0; i < nseen; i++) f |= seen[i] == last_hash;
                if (!f && nseen < 512) {
                    seen[nseen++] = last_hash;
                    NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
                    LOG("[fsnew] frame %llu fs %016llx code %llx vs %llx rt %d %ux%u depth %d poly %02x%02x\n",
                        (unsigned long long)renderer_present_count(), (unsigned long long)last_hash, (unsigned long long)fs,
                        (unsigned long long)st.program->stages[0].code_addr, st.rt.ncolor, t0 ? t0->width : 0, t0 ? t0->height : 0,
                        st.rt.depth != NULL, st.poly[0], st.poly[1]);
                }
            }
        }
        {   // (LARECOMP_WATCH_TEXADDR + LARECOMP_WATCH_DRAWS=1) each draw into that memory: its vertex constants (bank 3),
            // vertices, view and scissor - where its quad lands
            extern uint64_t nvn_watch_texaddr(void);
            static int wd = -1;
            if (wd < 0) wd = getenv("LARECOMP_WATCH_DRAWS") != NULL;
            NvnTexture *w0 = st.rt.ncolor ? st.rt.color[0] : NULL;
            uint64_t wa = wd ? nvn_watch_texaddr() : 0;
            if (wa && w0 && w0->addr <= wa && wa < w0->addr + tegra_total_size(&w0->layout)) {
                static int nw;
                bool lv0 = !(st.rt.has_cview[0] && st.rt.cview[0].base_level);
                if ((lv0 || getenv("LARECOMP_WATCH_DRAWS_ALL")) && nw++ < 3000) {
                    const float *u = st.ubuf[0][0].addr ? (const float *)(uintptr_t)st.ubuf[0][0].addr : NULL;
                    const float *v = st.vbuf[0].addr ? (const float *)(uintptr_t)st.vbuf[0].addr : NULL;
                    LOG("[wdraw] frame %llu layer %u level %u fs %016llx vp %.0f %.0f %.0f %.0f sc %d %d %d %d | cb3:",
                        (unsigned long long)renderer_present_count(), st.rt.has_cview[0] ? st.rt.cview[0].min_layer : 0,
                        st.rt.has_cview[0] ? st.rt.cview[0].base_level : 0, (unsigned long long)last_hash, st.viewport[0][0],
                        st.viewport[0][1], st.viewport[0][2], st.viewport[0][3], st.scissor[0][0], st.scissor[0][1], st.scissor[0][2],
                        st.scissor[0][3]);
                    LOG(" | ds %02x%02x%02x blend %#x chmask %08x poly %02x%02x depth %s", st.ds[0], st.ds[1], st.ds[2], st.color_state[0],
                        st.channel_mask, st.poly[0], st.poly[1], st.rt.depth ? "yes" : "no");
                    for (int k = 0; u && k < 20; k++) LOG(" %.5g", u[k]);
                    LOG(" | vb:");
                    for (int k = 0; v && k < 16; k++) LOG(" %.4g", v[k]);
                    for (int k = 0; k < pr->fi->ntex && k < 4; k++) {
                        NvnTexture *tt = shader_texture_object(1, &pr->fi->tex[k]);
                        if (tt) LOG(" | ftex%d %ux%ux%u f%#x lv %u @%llx%s", k, tt->width, tt->height, tt->layout.layers, tt->format, tt->levels,
                                    (unsigned long long)tt->addr, tt == w0 ? " (the target)" : "");
                        uint64_t sh = shader_texture_handle(1, &pr->fi->tex[k]);
                        uint32_t tsc = (uint32_t)(sh >> 20) & 0xFFF;
                        if (st.spool && tsc < (uint32_t)st.spool->count) {
                            const NvnSamplerDesc *sd = &((const NvnSamplerDesc *)st.spool->entries)[tsc];
                            LOG(" smp %u wrap %u %u min %u lod %.1f..%.1f", tsc, sd->wrap[0], sd->wrap[1], sd->min_filter, sd->lod_min, sd->lod_max);
                        }
                    }
                    LOG("\n");
                }
            }
        }
        extern void widescreen_backdrop_seen(uint64_t hash);
        if (last_hash) widescreen_backdrop_seen(last_hash);
        extern void widescreen_scene_ubo(const float *u, uint64_t size);  // (the camera's view-projection)
        if (st.ubuf[0][5].addr) widescreen_scene_ubo((const float *)(uintptr_t)st.ubuf[0][5].addr, st.ubuf[0][5].size);
    }
    // S2NFG, S2NSR: the scene's camera, from the first G-buffer draw of the frame that has it (s2nfg.c)
    if (st.rt.depth && st.rt.ncolor >= 3 && st.rt.color[0] && s2_scene_wanted() && !s2_scene_done() &&
        vk_texture_scale_group(st.rt.color[0]) == RS_SCENE)
        for (int b = 0; b < 6 && !s2_scene_done(); b++)
            s2_scene_draw((const void *)(uintptr_t)st.ubuf[0][b].addr, st.ubuf[0][b].size, b, st.rt.depth, st.viewport[0][2], st.viewport[0][3]);
    if (g_debug_frame) debug_draw(pr, r, indexed);
    if (__builtin_expect(draw_any_dbg, 0)) {
        {   // LARECOMP_LOG_RT=<w>x<h>
            static int nsz = -1, lw[4], lh[4], lf[4], left;
            static long from;
            if (nsz < 0) {
                nsz = 0;
                const char *e = getenv("LARECOMP_LOG_RT");
                while (e && nsz < 4 && sscanf(e, "%dx%d", &lw[nsz], &lh[nsz]) == 2) {
                    const char *colon = strchr(e, ':'), *end = strpbrk(e, "+,");
                    lf[nsz] = colon && (!end || colon < end) ? (int)strtol(colon + 1, NULL, 16) : -1;
                    nsz++;
                    const char *plus = strchr(e, '+'), *comma = strchr(e, ',');
                    if (!plus || (comma && comma < plus)) break;
                    e = plus + 1;
                }
                const char *comma = e ? strchr(e, ',') : NULL;
                if (comma) sscanf(comma + 1, "%d,%ld", &left, &from);
                if (left <= 0) left = 40;
            }
            bool match = false;
            if (nsz) {
                for (int k = 0; k < nsz && st.rt.ncolor == 1 && st.rt.color[0]; k++)
                    match |= (int)st.rt.color[0]->width == lw[k] && (int)st.rt.color[0]->height == lh[k] &&
                             (lf[k] < 0 || (int)st.rt.color[0]->format == lf[k]);
                if (match) match = (long)renderer_present_count() >= from;
            }
            static int rt3d = -1;
            if (rt3d < 0) rt3d = getenv("LARECOMP_LOG_RT3D") != NULL;
            if (rt3d && st.rt.ncolor >= 1 && st.rt.color[0] && st.rt.color[0]->target == 2) match = true;
            if (match && left > 0 && !g_debug_frame) {
                left--;
                LOG("[logrt] frame %llu fs hash %016llx:\n", (unsigned long long)renderer_present_count(), (unsigned long long)g_cur_fs_hash);
                debug_draw(pr, r, indexed);
            }
        }
        {   // LARECOMP_LOG_UI=<frame>
            static long at = -2;
            if (at == -2) at = getenv("LARECOMP_LOG_UI") ? atol(getenv("LARECOMP_LOG_UI")) : -1;
            const Range *u = &st.ubuf[0][0];
            if (at >= 0 && (long)renderer_present_count() == at && u->addr && u->size >= 80) {
                const float *f = (const float *)(uintptr_t)u->addr;
                static int ui_all = -1;
                if (ui_all < 0) ui_all = getenv("LARECOMP_LOG_UI_ALL") != NULL;
                if (ui_all && st.rt.ncolor && st.rt.color[0] && st.rt.color[0]->width == 1920)
                    LOG("[ui-all] fs %016llx vs %llx cb3 size %#llx: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f\n",
                        (unsigned long long)g_cur_fs_hash, (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)u->size,
                        f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15], f[16], f[17],
                        f[18], f[19]);
                if (u->size >= 0x230 && f[12] == 0 && f[13] == 0 && f[14] == -1.0f && f[15] == 0)
                    LOG("[ui] fs %016llx rt %ux%u pane x %.1f y %.1f z %.1f scale %.3f %.3f quad %.1f %.1f %.1f %.1f proj %.4f %.4f\n",
                        (unsigned long long)g_cur_fs_hash, st.rt.ncolor && st.rt.color[0] ? st.rt.color[0]->width : 0,
                        st.rt.ncolor && st.rt.color[0] ? st.rt.color[0]->height : 0, f[19], f[23], f[27], f[16], f[21],
                        f[33 * 4], f[33 * 4 + 1], f[33 * 4 + 2], f[33 * 4 + 3], f[0], f[5]);
            }
        }
        {   // LARECOMP_FIND_PROJ=<frame>
            static long at = -2;
            if (at == -2) at = getenv("LARECOMP_FIND_PROJ") ? atol(getenv("LARECOMP_FIND_PROJ")) : -1;
            if (at >= 0 && (long)renderer_present_count() == at) {
                static int nlog;
                static uint64_t seen[64];
                static int nseen;
                for (int sg = 0; sg < 2 && nlog < 80; sg++)
                    for (int b = 0; b < 18 && nlog < 80; b++) {
                        const Range *u = &st.ubuf[sg][b];
                        if (!u->addr || u->size < 64) continue;
                        const float *f = (const float *)(uintptr_t)u->addr;
                        uint64_t nf = (u->size > 0x1000 ? 0x1000 : u->size) / 4;
                        for (uint64_t k = 0; k + 15 < nf; k++) {
                            float p0 = f[k], p1 = f[k + 5];
                            if (!(p0 > 0.3f && p0 < 6.0f && p1 > p0)) continue;
                            float r = p1 / p0;
                            if (r < 1.76f || r > 1.80f) continue;
                            uint64_t key = (u->addr + k * 4) ^ ((uint64_t)sg << 62);
                            bool dup = false;
                            for (int i = 0; i < nseen; i++) dup |= seen[i] == key;
                            if (dup) continue;
                            if (nseen < 64) seen[nseen++] = key;
                            LOG("[proj] stage %d cbuf %d (+%#llx of %#llx at %llx) fs %016llx: %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f\n",
                                sg, b, (unsigned long long)(k * 4), (unsigned long long)u->size, (unsigned long long)u->addr,
                                (unsigned long long)g_cur_fs_hash, f[k], f[k + 1], f[k + 2], f[k + 3], f[k + 4], f[k + 5], f[k + 6],
                                f[k + 7], f[k + 8], f[k + 9], f[k + 10], f[k + 11], f[k + 12], f[k + 13], f[k + 14], f[k + 15]);
                            const uint32_t *w = (const uint32_t *)f;
                            LOG("[proj]   bits %08x %08x %08x %08x and the buffer from +0: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                                w[k], w[k + 5], w[k + 10], w[k + 11], w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
                            nlog++;
                        }
                    }
            }
        }
        if (ct_on()) ct_draw(pr, "draw");
    }
    alias_draw_check();
#ifdef __ANDROID__
    if (g_vk.mali_rp_store_opt && pr->code[1] != g_mali_last_fs_code) {
        mali_fs_meta_put(pr->code[1], pr->fs_out_mask);
        g_mali_last_fs_code = pr->code[1];
    }
    if (g_vk.mali_narrow_barriers && pr->code[0] != g_mali_last_vs_code && pr->vi) {
        mali_vs_meta_put(pr->code[0], pr->vi->ntex > 0 || pr->vi->uses_gmem || pr->vi->uses_gmem_store);
        g_mali_last_vs_code = pr->code[0];
    }
    if (g_mali_dclears.count > 0) {
        ShaderInfo *infos[2] = {pr->vi, pr->fi};
        bool flush_all = false;
        for (int sg = 0; sg < 2 && !flush_all; sg++) {
            for (int i = 0; infos[sg] && i < infos[sg]->ntex && i < 64; i++) {
                NvnTexture *t = shader_texture_object(sg, &infos[sg]->tex[i]);
                if (infos[sg]->tex[i].bindless && !t) {
                    flush_all = true;
                    break;
                }
                if (t) {
                    NvnTexture *rt = naliases ? alias_read(t) : t;
                    TexBackend *b = rt ? (TexBackend *)rt->backend : NULL;
                    if (b && b->image && mali_dclear_has_image(&g_mali_dclears, b->image))
                        vk_mali_rp_flush_clears_for(b->image);
                }
            }
        }
        if (flush_all) vk_mali_rp_flush_all_clears();
    }
#endif
    // (the attachments this draw writes: once a draw - the targets and masks don't change before it is recorded; three
    // computations of it were ~8% of the render thread on the POCO F7 Ultra)
    uint32_t draw_w = draw_writes(pr);
    fb_draw_count = (uint32_t)r->x[2];
#ifdef __ANDROID__
    if (g_vk.mali_rp_store_opt && in_pass && !st.rt_dirty && (mali_draw_store_write_mask(draw_w) & g_mali_pass_store_none_mask))
        st.rt_dirty = true;
#endif
    VkFormat pre_pf[8] = {0};
    bool have_pre_lr = false;
    if (g_vk.classic_roaa && pr->fkey.local_read_slot[0]) {
        bool pre_elig[8];
        NvnTexture *pre_pt[8];
        uint32_t pre_ew[8], pre_eh[8], pre_mw = 0, pre_mh = 0;
        bool lr_pre_ok = local_read_pred_layout(draw_w, pre_elig, pre_pt, pre_pf, pre_ew, pre_eh, &pre_mw, &pre_mh);
        have_pre_lr = lr_pre_ok;
        for (int k = 0; lr_pre_ok && k < 8 && pr->fkey.local_read_slot[k]; k++) {
            int ts = (int)pr->fkey.local_read_slot[k] - 1;
            int att = (int)pr->fkey.local_read_att[k];
            NvnTexEntry *lr_e = (ts >= 0 && ts < pr->fi->ntex) ? shader_texture_entry(1, &pr->fi->tex[ts]) : NULL;
            if (!lr_e || !lr_e->tex || att >= st.rt.ncolor || !pre_elig[att] ||
                pre_pt[att] != st.rt.color[att] || lr_e->tex != pre_pt[att] ||
                pre_pf[att] == VK_FORMAT_UNDEFINED ||
                vk_sampled_format(lr_e->tex, &lr_e->view, lr_e->has_view) != pre_pf[att] ||
                pre_ew[att] != pre_mw || pre_eh[att] != pre_mh ||
                (!g_vk.roaa_color && ((draw_w >> att) & 1u)))
                lr_pre_ok = false;
        }
        if (!lr_pre_ok) {
            Prog *fb_pr = local_read_fallback_prog(&vkey, &fkey, keep);
            if (!fb_pr) { stat_skipped++; skip_note("shader"); return; }
            pr = fb_pr;
            pipeline_dirty = true;
            draw_w = draw_writes(pr);
            have_pre_lr = false;
        }
    }
    resolve_feedback(&pr, draw_w);  // (pr: possibly the input attachment variant)
    if (nfg_composite) vk_end_pass(), nfg_composite = 0;  // (S2NFG copies the final image between the composite and what is drawn after it)
    scene_upscale(pr, r);
    snap_reason = "draw-depthwrite";
    if (st.rt.depth && st.ds[0] && st.ds[1]) {
        bool fb = false;
        for (int k = 0; k < nfeedback; k++) fb |= feedback_tex[k] == st.rt.depth;
        for (int k = 0; k < ninplace; k++) fb |= inplace_tex[k] == st.rt.depth;
        if (fb) snapshots_mark_fb_dirty(st.rt.depth);
        else snapshots_invalidate(st.rt.depth);
    }
    if (in_pass && (draw_w & pass_dup_null)) st.rt_dirty = true, prof_dirty[2]++;  // (writes a slot begin_pass left unbound)
    if (g_vk.classic_roaa && pr->fkey.local_read_slot[0] && scene_up.t) {
        bool clash = false;
        for (int k = 0; k < 8 && pr->fkey.local_read_slot[k]; k++) {
            int att = (int)pr->fkey.local_read_att[k];
            if (att < st.rt.ncolor && st.rt.color[att] == scene_up.t) { clash = true; break; }
        }
        if (clash) {
            Prog *fb_pr = local_read_fallback_prog(&vkey, &fkey, keep);
            if (!fb_pr) { stat_skipped++; skip_note("shader"); return; }
            pr = fb_pr;
            pipeline_dirty = true;
            draw_w = draw_writes(pr);
            resolve_feedback(&pr, draw_w);
            have_pre_lr = false;
            if (in_pass && (draw_w & pass_dup_null)) st.rt_dirty = true, prof_dirty[2]++;
        }
    }
#ifdef __ANDROID__
    if (g_vk.classic_roaa && pr->fkey.local_read_slot[0] && in_pass && !st.rt_dirty) {
        mali_roaa_hint_put(mali_roaa_rt_sig(pass_ncolor, pass_color,
                                            pass_depth != VK_FORMAT_UNDEFINED ? pass_depth : pass_stencil,
                                            pass_samples),
                           pr->code[0], pr->code[1]);
        if (pass_roaa_mode == VK_RP_ROAA_NONE) st.rt_dirty = true;
    }
#endif
    if (!g_vk.classic_roaa || !pr->fkey.local_read_slot[0]) {
        snap_reason = "draw-colorwrite";
        for (int i = 0; i < st.rt.ncolor; i++) {
            if ((draw_w >> i) & 1) {
                bool fb = false;
                for (int k = 0; k < nfeedback; k++) fb |= feedback_tex[k] == st.rt.color[i];
                for (int k = 0; k < ninplace; k++) fb |= inplace_tex[k] == st.rt.color[i];
                if (fb) snapshots_mark_fb_dirty(st.rt.color[i]);
                else snapshots_invalidate(st.rt.color[i]);
            }
        }
    }
#ifdef __ANDROID__
    if (atomic_load_explicit(&gcopy_mode, memory_order_relaxed) && (pr->vi->uses_gmem_map || pr->fi->uses_gmem_map)) {  // (#831: before the pass opens)
        gres_learn_misses();
        if (pr->vi->uses_gmem_store || pr->fi->uses_gmem_store)
            gres_premerge((pr->vi->uses_gmem_map ? 1u : 0u) | (pr->fi->uses_gmem_map ? 2u : 0u));
    }
#endif
    begin_pass_ex(g_vk.classic_roaa && pr->fkey.local_read_slot[0] != 0);
    if (nfg_composite == 1) nfg_composite = in_pass ? 2 : 0, nfg_final = in_pass ? vk_tex(st.rt.color[0], false) : NULL;
    if (in_pass && g_vk.classic_roaa && pr->fkey.local_read_slot[0]) {
        bool lr_ok = pass_roaa_mode != VK_RP_ROAA_NONE;
        for (int k = 0; lr_ok && k < 8 && pr->fkey.local_read_slot[k]; k++) {
            int ts = (int)pr->fkey.local_read_slot[k] - 1;
            int att = (int)pr->fkey.local_read_att[k];
            NvnTexEntry *lr_e = (ts >= 0 && ts < pr->fi->ntex) ? shader_texture_entry(1, &pr->fi->tex[ts]) : NULL;
            if (!lr_e || !lr_e->tex || att >= (int)pass_ncolor || !pass_color_view[att] ||
                pass_color_tex[att] != st.rt.color[att] || lr_e->tex != pass_color_tex[att] ||
                pass_color_tex[att] == scene_up.t ||
                !vk_tex_can_input_att(pass_color_tex[att]) ||
                pass_color[att] == VK_FORMAT_UNDEFINED ||
                (have_pre_lr && pass_color[att] != pre_pf[att]) ||
                vk_sampled_format(lr_e->tex, &lr_e->view, lr_e->has_view) != pass_color[att] ||
                pass_att_w[att] != pass_w || pass_att_h[att] != pass_h ||
                (!g_vk.roaa_color && ((draw_w >> att) & 1u))) {
                lr_ok = false;
                break;
            }
        }
        if (!lr_ok) {
            Prog *fb_pr = local_read_fallback_prog(&vkey, &fkey, keep);
            if (!fb_pr) { vk_end_pass(); st.rt_dirty = true; stat_skipped++; skip_note("shader"); return; }
            pr = fb_pr;
            pipeline_dirty = true;
            draw_w = draw_writes(pr);
            resolve_feedback(&pr, draw_w);
            update_draw_snapshots_ex(draw_w, true);
            st.rt_dirty = true;
            begin_pass_ex(false);
        } else {
#ifdef __ANDROID__
            mali_roaa_hint_put(mali_roaa_rt_sig(pass_ncolor, pass_color,
                                                pass_depth != VK_FORMAT_UNDEFINED ? pass_depth : pass_stencil,
                                                pass_samples),
                               pr->code[0], pr->code[1]);
#endif
            update_draw_snapshots_ex(draw_w, false);
        }
    }
    if (fetch_base) {  // (input attachment variant: verify pass holds its target views)
        bool views = in_pass;
        for (int k = 0; k < pr->fetch_n; k++) views = views && pass_cview_vk[pr->fetch_att[k] & 7];
        if (!views) pr = fetch_base, inplace_att_due = false;
        fetch_base = NULL;
    }
    if (inplace_att_due) {  // (LARECOMP_FEEDBACK_INPUT_ATT: BY_REGION barrier for input attachment reads)
        inplace_att_due = false;
        if (in_pass && pr->fetch_n) {
            VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                   .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                   .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                   .dstAccessMask = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT};
            VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
                                   .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
            vkCmdPipelineBarrier2(vk_cmd(), &di);
            for (int k = 0; k < pr->fetch_n; k++) pass_att_used |= 1u << (pr->fetch_att[k] & 7);
            stat_inplace_atts++;
        }
    }
    if (inplace_bar_due) {  // (LARECOMP_AB=<frames>:fbbar)
        inplace_bar_due = false;
        if (in_pass) {
            VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                   .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                   .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                   .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT};
            VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
                                   .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
            vkCmdPipelineBarrier2(vk_cmd(), &di);
            stat_inplace_bars++;
        }
    }
#ifdef __ANDROID__
    const bool draw_inplace_feedback = ninplace > 0;
#endif
    ninplace = 0;
    if (!in_pass) { stat_skipped++; return; }
    VkCommandBuffer cb = vk_cmd();
    if (g_vk.classic_roaa && pr->fkey.local_read_slot[0]) {
        if (pass_roaa_mode == VK_RP_ROAA_SPLIT2 && pass_subpass == 0) {
            vk_next_subpass(cb);
            pass_subpass = 1;
            pipeline_dirty = true;
            ss.known &= ~SS_PIPE;
            stat_roaa_subpass_switches++;
        }
        stat_roaa_draws++;
    }

    uint32_t mode = (uint32_t)r->x[0];
    VkPrimitiveTopology topo;
    uint8_t cls;
    bool native = topology(mode, &topo, &cls);
    {   // LARECOMP_LOG_LINES=1 (#609, the Hero's Path missing at 50% / 25% map zoom): each line / point draw - mode, vertex count,
        // target size, whether a menu is up; a few hundred lines at most per run
        static int lg = -1, n;
        if (lg < 0) lg = getenv("LARECOMP_LOG_LINES") != NULL;
        if (lg && mode <= 3 && mode != 2 && n++ < 400)
            LOG("[lines] draw mode %u count %u target %ux%u\n", mode, (uint32_t)r->x[2], st.rt.ncolor && st.rt.color[0] ? st.rt.color[0]->width : 0,
                st.rt.ncolor && st.rt.color[0] ? st.rt.color[0]->height : 0);
    }
    if (!native && mode != 6 && mode != 7 && mode != 9) { stat_skipped++; return; }
    VkBool32 pre = st.prim_restart && native && (mode == 3 || mode == 5);
    uint8_t pre_key = !g_vk.eds2 && pre;  // (no extended dynamic state 2: in the pipeline, PipeKey.prim_restart)

    uint64_t prof_tk_ = prof ? SDL_GetTicksNS() : 0;
    if (prof) prof_pre += prof_tk_ - prof_tp_;
    // ---- depth / stencil and rasterizer state: set dynamically below, or (no extended dynamic state) baked into the
    // pipeline (PipeKey.fx)
    static int nodt = -1;
    if (nodt < 0) nodt = getenv("LARECOMP_NO_DEPTH_TEST") != NULL;
    bool dt = st.ds[0] && !nodt && pass_depth;
    VkBool32 dw = dt && st.ds[1];
    VkCompareOp dop = dt ? compare_fn(st.ds[2]) : VK_COMPARE_OP_ALWAYS;
    // EQUAL against a depth pre-pass written by a different vertex shader (foliage, trees) needs both shaders to land
    // on identical depths. They do since the translator stopped using unpackHalf2x16 (NVIDIA ran the half math after
    // it in fp16, differently per shader: black slashes in foliage). LARECOMP_VK_EQUAL_TOL=1 brings back the old
    // workaround: LESS_OR_EQUAL with a few ulps of bias towards the camera, which also let walls paint over the
    // plants stuck flat on them (beach) - so it is off.
    static int tol = -1;
    if (tol < 0) tol = getenv("LARECOMP_VK_EQUAL_TOL") != NULL;
    bool equal_tol = dop == VK_COMPARE_OP_EQUAL && tol;
    if (equal_tol) dop = VK_COMPARE_OP_LESS_OR_EQUAL;
    bool sten = st.ds[3] && pass_stencil;
    uint32_t sface[2][7] = {{0}};  // per face: fail, pass, depth fail, compare, compare mask, write mask, reference
    if (sten) {
        uint32_t ops = st.ds[5] | st.ds[6] << 8 | st.ds[7] << 16;
        for (int f = 0; f < 2; f++) {
            uint32_t o = f ? ops >> 12 : ops;
            uint32_t v[7] = {stencil_op(o & 0xF), stencil_op((o >> 8) & 0xF), stencil_op((o >> 4) & 0xF),
                             compare_fn(f ? st.ds[4] >> 4 : st.ds[4] & 0xF), st.stencil_vmask[f] & 0xFF, st.stencil_mask[f] & 0xFF,
                             st.stencil_ref[f]};
            memcpy(sface[f], v, sizeof v);
        }
    }
    uint8_t cull = st.poly[0];
    if (vkey.flip_x) cull = 0;  // (mirror mode's composite: one full-screen quad, either winding)
    {   // LARECOMP_VK_NO_CULL=1: no face culling at all; =<fs hash>+<fs hash>...: not for those (diagnosis: missing faces)
        static int nn = -1, except;  // (=-<list>: every draw except those)
        static uint64_t hs[256];
        if (nn < 0) {
            nn = 0;
            const char *e = getenv("LARECOMP_VK_NO_CULL");
            if (e && *e == '-') except = 1, e++;
            if (e && !strcmp(e, "1")) nn = 1000;
            else for (const char *p = e; p && *p && nn < 256;) {
                hs[nn++] = strtoull(p, (char **)&p, 16);
                while (*p == '+') p++;
            }
        }
        if (nn == 1000) cull = 0;
        else if (nn) {
            bool in = false;
            for (int i = 0; i < nn; i++) in |= g_cur_fs_hash == hs[i];
            if (in != (except != 0)) cull = 0;
        }
    }
    VkCullModeFlags cm = cull == 1 ? VK_CULL_MODE_FRONT_BIT : cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    bool ccw = st.poly[1] == 1;
    static int flipw = -1;  // LARECOMP_VK_FLIP_WINDING: invert the front-face mapping (A/B against Metal)
    if (flipw < 0) flipw = getenv("LARECOMP_VK_FLIP_WINDING") != NULL;
    bool front_ccw = (ccw != vkey.flip_y) != (flipw != 0);
    VkFrontFace ff = front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    VkPrimitiveTopology tp = native ? topo : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    PipeFx fx;
    memset(&fx, 0, sizeof fx);
    if (!g_vk.eds) {
        fx.on = 1, fx.cull = (uint8_t)cm, fx.ff = (uint8_t)ff, fx.topo = (uint8_t)tp;
        fx.dt = dt, fx.dw = (uint8_t)dw, fx.dop = (uint8_t)dop, fx.sten = sten;
        if (sten)
            for (int f = 0; f < 2; f++)
                for (int i = 0; i < 4; i++) fx.sop[f][i] = (uint8_t)sface[f][i];
    }
    // ---- pipeline
    // (last_pipeline: file scope - pipe_evict leaves it alone)
    static int reuse = -1, verify;
    if (reuse < 0) {
        const char *e = getenv("LARECOMP_VK_PIPE_REUSE");
        reuse = !e || atoi(e) != 0;
        verify = getenv("LARECOMP_VK_PIPE_VERIFY") != NULL;
    }
    static VkDynVi cur_vi;
    if (g_vk.dyn_vi && (cur_vi.gen != vi_gen || cur_vi.attr_mask != pr->vi->attr_mask))
        vk_build_dyn_vi(pr->vi->attr_mask, st.nattrib, st.attrib, st.nstream, st.stream, &g_vk.divisor_caps,
                        dyn_vi_fmt, &cur_vi, vi_gen);
    bool hit = reuse && !pipeline_dirty && last_pipeline &&
               last_pipeline->k.prog == pr && last_pipeline->k.topo_class == cls && last_pipeline->k.prim_restart == pre_key &&
               last_pipeline->k.rp_roaa_mode == pass_roaa_mode && last_pipeline->k.rp_subpass == pass_subpass &&
               (g_vk.eds || !memcmp(&last_pipeline->k.fx, &fx, sizeof fx));
    Pipe *pp = hit ? last_pipeline : NULL;
    if (!hit || verify) {
        PipeKey k;
        uint32_t drt_fmt[8] = {0};
        for (uint32_t i = 0; i < pass_ncolor && i < 8; i++)
            if (st.rt.color[i] && pass_color[i] != VK_FORMAT_UNDEFINED) drt_fmt[i] = rt_format((int)i);
        pipe_key_fill(pr, pass_ncolor, pass_color, pass_depth, pass_stencil, pass_samples, st.channel_mask,
                      st.color_state[0], st.blend, st.ms[0xC] != 0, cls, st.poly[2] != 1, st.depth_clamp, pre_key,
                      &fx, st.nattrib, st.attrib, st.nstream, st.stream, drt_fmt, &k);
        k.rp_roaa_mode = pass_roaa_mode;
        k.rp_subpass = pass_subpass;
        // Backwards compat check: clear write_mask/blend_on if st.rt.color[i] was NULL when pass_color[i] had format
        for (uint32_t i = 0; i < k.ncolor && i < 8; i++) {
            if (!st.rt.color[i]) { k.write_mask[i] = 0; k.blend_on &= (uint8_t)~(1u << i); memset(k.blend[i], 0, 8); }
        }
#ifdef __ANDROID__
        // (consecutive draws mostly share their pipeline: a compare instead of the serial hash of the ~700-byte key)
        static PipeKey last_k;
        static uint64_t last_ph;
        uint64_t ph;
        if (last_ph && !memcmp(&k, &last_k, sizeof k)) ph = last_ph;
        else {
            ph = hash_words(0xcbf29ce484222325ull, &k, sizeof k);
            if (!ph) ph = 1;
            last_k = k, last_ph = ph;
        }
#else
        uint64_t ph = hash_words(0xcbf29ce484222325ull, &k, sizeof k);
        if (!ph) ph = 1;
#endif
        VkObjectEntry *entry = vk_object_slot(&pipe_cache, ph);
        pp = entry->object;
#ifdef __ANDROID__
        if (pp && pp->prewarmed && memcmp(&k, &pp->k, sizeof k) != 0 &&
            !prewarm_resolve_collision(pp, &k)) {
            stat_skipped_building++;
            stat_skipped++;
            skip_note("pipeline");
            return;
        }
#endif
        if (!pp) {
            atomic_store(&pipeline_keys, pipe_cache.count);
            pp = calloc(1, sizeof *pp);
            pp->k = k;
            entry->object = pp;
#ifdef __ANDROID__
            if (prewarm_enabled() && !pr->fetch_n) prewarm_record(&k);
#endif
            schedule_pipeline_build(pp, keep);
        } else if (pp->evicted) {  // (destroyed by pipe_evict: built again)
            pp->evicted = false;
            schedule_pipeline_build(pp, keep);
            if (!pp->evicted) bench_add(BP_REBUILDS, 1);  // (not one held back again)
        } else if (pp->retry_s && g_exec_s >= pp->retry_s && atomic_load(&pp->state) == 2) {  // (out of memory before)
            static int nlog;
            if (nlog++ < 20) LOG("[vk] graphics pipeline vs %llx fs %llx: built again (out of memory before)\n",
                                 (unsigned long long)pp->k.prog->code[0], (unsigned long long)pp->k.prog->code[1]);
            pp->retry_s = 0;
            atomic_store(&pp->state, 0);
            schedule_pipeline_build(pp, keep);
        }
        // Verification rebuilds the original key to detect missing invalidations during later device tests.
        if (hit && memcmp(&k, &last_pipeline->k, sizeof k)) {
            LOG("[vk] pipeline reuse: stale key detected\n");
            abort();
        }
        last_pipeline = pp;
        pipeline_dirty = pp->evicted;  // (held back by schedule_pipeline_build: looked up again)
    }
#ifdef __ANDROID__
    if (pp->prewarmed) prewarm_first_draw(pp);
    if (keep && pp->from_lookahead && keep_build_log_on()) {
        uint64_t t_la0 = plat_now_ns();
        wait_built_job(&pp->state, NULL, pp, pp->k.prog ? pp->k.prog->code[1] : 0);
        uint64_t la_dt = plat_now_ns() - t_la0;
        LOG("[keep-la-wait] frame %llu vs=%llx fs=%llx wait=%.2f ms\n", (unsigned long long)renderer_present_count(),
            (unsigned long long)(pp->k.prog ? pp->k.prog->code[0] : 0),
            (unsigned long long)(pp->k.prog ? pp->k.prog->code[1] : 0), la_dt / 1e6);
    } else if (keep) {
        wait_built_job(&pp->state, NULL, pp, pp->k.prog ? pp->k.prog->code[1] : 0);
    }
#else
    if (keep) wait_built_job(&pp->state, NULL, pp, pp->k.prog ? pp->k.prog->code[1] : 0);
#endif
    if (atomic_load(&pp->state) != 1) {
        if (g_debug_frame) LOG("[draw]   skipped: pipeline %s\n", atomic_load(&pp->state) ? "failed" : "still building");
        if (!atomic_load(&pp->state)) { stat_skipped_building++; build_bump(pp); }
        stat_skipped++;
        skip_note("pipeline");
        return;
    }
#ifdef __ANDROID__
    if (__atomic_load_n(&st.program->hit_known, __ATOMIC_ACQUIRE) && st.rt.depth && st.rt.ncolor) {
        uint64_t hf = st.program->hit[1].code_addr;
        if (pp->hit_fs[0] != hf && pp->hit_fs[1] != hf && !pr->fetch_n && !memcmp(&vkey, &vbase, sizeof vkey) &&
            !memcmp(&fkey, &fbase, sizeof fkey))
            hit_warm_note(st.program, pp, &vkey, &fkey);
    }
#endif
    if (st.program->is_hit && log_skips())  // (a damage variant drawn: when a hit shows, and with which parts)
        LOG("[hit] frame %llu vs %llx fs %llx drawn\n", (unsigned long long)renderer_present_count(),
            (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)st.program->stages[1].code_addr);
    ss_enabled();
    if (ss_need(SS_PIPE, ss.pipe == pp->pipe)) {
        ss.pipe = pp->pipe; stat_pipe_binds++; vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pp->pipe);
        // (2026-12-12, from TOTKDroid; cod4-recomp 2e0edfeb) Arm's drivers can lose dynamic depth and stencil state set
        // before a pipeline bind (erratum 3809538, r38p0-r44p0 - a Mali-G615 on r44p1 has #607's black screen with red
        // lights): set again after each one, on Mali. LARECOMP_MALI_STATE_REBIND=0 / 1: off / on any GPU.
        static int rebind = -1;
        if (rebind < 0) {
            const char *e = getenv("LARECOMP_MALI_STATE_REBIND");
            rebind = e ? atoi(e) != 0 : g_vk.props.vendorID == 0x13B5;
        }
        if (rebind) ss.known &= ~(uint32_t)(SS_DT | SS_DW | SS_DOP | SS_STEN | SS_SFACE0 | SS_SFACE1 | SS_DBE | SS_DB);
    }
#ifdef __ANDROID__
    if (g_vk.dyn_vi && ss_need(SS_VI, ss.vi_gen == vi_gen && ss.vi_mask == pr->vi->attr_mask)) {
        ss.vi_gen = vi_gen;
        ss.vi_mask = pr->vi->attr_mask;
        vkCmdSetVertexInputEXT(cb, cur_vi.nb, cur_vi.nb ? cur_vi.vb : NULL, cur_vi.na, cur_vi.na ? cur_vi.va : NULL);
    }
#endif
    pp->used_s = g_exec_s, pp->seq = vk_pending_seq();  // (pipe_evict)
    uint64_t prof_td_ = prof ? SDL_GetTicksNS() : 0;
    if (prof) prof_key += prof_td_ - prof_tk_;

    // ---- depth / stencil (dynamic; without extended dynamic state the calls but the masks' do nothing - device.c - and
    // the pipeline has them, PipeKey.fx)
    if (ss_need(SS_DT, ss.dt == (VkBool32)dt)) { ss.dt = dt; vkCmdSetDepthTestEnable(cb, dt); }
    if (ss_need(SS_DW, ss.dw == dw)) { ss.dw = dw; vkCmdSetDepthWriteEnable(cb, dw); }
    if (ss_need(SS_DOP, ss.dop == dop)) { ss.dop = dop; vkCmdSetDepthCompareOp(cb, dop); }  // (EQUAL's tolerance: above)
    if (ss_need(SS_STEN, ss.sten == (VkBool32)sten)) { ss.sten = sten; vkCmdSetStencilTestEnable(cb, sten); }
    if (sten) {
        for (int f = 0; f < 2; f++) {
            VkStencilFaceFlags face = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
            const uint32_t *v = sface[f];
            if (!ss_need(f ? SS_SFACE1 : SS_SFACE0, !memcmp(v, ss.sface[f], sizeof sface[f]))) continue;
            memcpy(ss.sface[f], v, sizeof sface[f]);
            vkCmdSetStencilOp(cb, face, (VkStencilOp)v[0], (VkStencilOp)v[1], (VkStencilOp)v[2], (VkCompareOp)v[3]);
            vkCmdSetStencilCompareMask(cb, face, v[4]);
            vkCmdSetStencilWriteMask(cb, face, v[5]);
            vkCmdSetStencilReference(cb, face, v[6]);
        }
    }
    if (ss_need(SS_BC, !memcmp(ss.bc, st.blend_color, sizeof ss.bc))) { memcpy(ss.bc, st.blend_color, sizeof ss.bc); vkCmdSetBlendConstants(cb, st.blend_color); }

    // ---- rasterizer (as above: computed before the pipeline)
    if (ss_need(SS_CULL, ss.cull == cm)) { ss.cull = cm; vkCmdSetCullMode(cb, cm); }
    if (ss_need(SS_FF, ss.ff == ff)) { ss.ff = ff; vkCmdSetFrontFace(cb, ff); }
    if (ss_need(SS_TOPO, ss.topo == tp)) { ss.topo = tp; vkCmdSetPrimitiveTopology(cb, tp); }
    if (g_vk.eds2 && ss_need(SS_PRE, ss.pre == pre)) { ss.pre = pre; vkCmdSetPrimitiveRestartEnable(cb, pre); }
    {
        float f[3] = {0, 0, 0};
        static int off = -1;
        if (off < 0) off = getenv("LARECOMP_NO_DEPTH_BIAS") != NULL;
        bool on = (st.poly[3] & 4) && !off;
        if (on) memcpy(f, st.poly_offset, sizeof f);
        {   // (diagnosis) LARECOMP_D16_BIAS_SCALE=<k>: the constant bias times k on D16 targets (the shadow maps) - a
            // driver taking D16's unit as 24-bit depth's would leave them 256 times less bias (acne along the terrain)
            static float k16 = -1;
            if (k16 < 0) k16 = getenv("LARECOMP_D16_BIAS_SCALE") ? (float)atof(getenv("LARECOMP_D16_BIAS_SCALE")) : 0;
            if (k16 > 0 && on && st.rt.depth && st.rt.depth->backend &&
                ((TexBackend *)st.rt.depth->backend)->format == VK_FORMAT_D16_UNORM) f[1] *= k16;
            // The game's D16 kept as D32 or D24 (textures.c depth16; Maleoon's Automatic): its constant bias is in D16
            // units (1/65535), the wider format's unit 256 times smaller (D24 exactly; D32 for depths of 0.5 and up).
            // Unscaled, the shadow maps' surfaces shadowed themselves: terrain and characters dark under a bright sky
            // (#516). LARECOMP_DEPTH16_BIAS=<k>: k instead of 256 (1: as before)
            static float kw = -1;
            if (kw < 0) kw = getenv("LARECOMP_DEPTH16_BIAS") ? (float)atof(getenv("LARECOMP_DEPTH16_BIAS")) : 256.0f;
            if (on && st.rt.depth && st.rt.depth->backend &&
                vk_depth16_wide(st.rt.depth->format, ((TexBackend *)st.rt.depth->backend)->format)) f[1] *= kw;
        }
        if (equal_tol) { f[1] -= 8; on = true; }  // (see the EQUAL comment above: a few depth ulps nearer)
        if (g_vk.eds2 && ss_need(SS_DBE, ss.dbe == (VkBool32)on)) { ss.dbe = on; vkCmdSetDepthBiasEnable(cb, on); }
        if (ss_need(SS_DB, !memcmp(ss.db, f, sizeof f))) { memcpy(ss.db, f, sizeof f); vkCmdSetDepthBias(cb, f[1], f[2], f[0]); }
    }

    // ---- textures first (their scales feed the widescreen decision and the rscale table), then the viewport
    float *vp = st.viewport[0];
    float zn = st.depth_range[0][0], zf = st.depth_range[0][1];
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    float tint[8] = {0};  // per-draw tint (ShaderInfo.uses_tint; strength 0: untouched): no game feature sets one yet
    // fragment textures are bound before deciding the viewport (tex_sc / tex_wh), rscale depends on the decision:
    // build the vertex set now and the fragment set after the decision (stage_set fills tex_sc for stage 1).
    if (prof) prof_dyn += SDL_GetTicksNS() - prof_td_;
    PROF_T0();
#ifdef __ANDROID__
    if (atomic_load_explicit(&gcopy_mode, memory_order_relaxed) && (pr->vi->uses_gmem_map || pr->fi->uses_gmem_map)) {  // (the table both stages' sets use)
        gres_in_draw = true;
        gcopy_prepare((pr->vi->uses_gmem_map ? 1u : 0u) | (pr->fi->uses_gmem_map ? 2u : 0u),
                      pr->vi->uses_gmem_store || pr->fi->uses_gmem_store);
        gres_in_draw = false;
    } else if (gwin_mode && (pr->vi->uses_gmem_map || pr->fi->uses_gmem_map)) {
        static int snap = -1;  // (LARECOMP_NO_GSNAP=1: through the window as before)
        if (snap < 0) snap = getenv("LARECOMP_NO_GSNAP") == NULL;
        if (!(snap && pr->vi->uses_gmem_map && !pr->fi->uses_gmem_map && !pr->vi->uses_gmem_store && gsnap_prepare()))
            gwin_prepare((pr->vi->uses_gmem_map ? 1u : 0u) | (pr->fi->uses_gmem_map ? 2u : 0u));
    }
#endif
    uint32_t dyn[64], ndv = 0, ndf = 0;  // (the sets' dynamic uniform buffer offsets: vertex, then fragment)
    memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);  // (cbwin_bind fills them while the sets are written)
    memset(cbw_patch[1].m, 0, sizeof cbw_patch[1].m);
    VkDescriptorSet vset = stage_set(pr, pr->set_layout[0], 0, 0, pr->vi, NULL, NULL, 0, 0, 0, NULL, dyn, &ndv);
    PROF_ADD(prof_sets);
    VkDescriptorImageInfo fii[64];
    uint64_t prof_tx_ = prof ? SDL_GetTicksNS() : 0;
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {
        int lr_att = (g_vk.classic_roaa && pr->fkey.local_read_slot[0])
                   ? vk_local_read_slot_att(pr->fkey.local_read_slot, pr->fkey.local_read_att, i) : -1;
        if (lr_att >= 0) {
            fii[i] = (VkDescriptorImageInfo){VK_NULL_HANDLE, pass_color_view[lr_att], VK_IMAGE_LAYOUT_GENERAL};
            tex_sc[1][i][0] = pass_sx; tex_sc[1][i][1] = pass_sy;
            tex_wh[1][i][0] = lr_att < 8 && pass_color_tex[lr_att] ? pass_color_tex[lr_att]->width : 0;
            tex_wh[1][i][1] = lr_att < 8 && pass_color_tex[lr_att] ? pass_color_tex[lr_att]->height : 0;
            continue;
        }
        float sc[2]; uint32_t wh[2];
        texture_info(1, pr->fi, i, &fii[i], sc, wh);
        tex_sc[1][i][0] = sc[0]; tex_sc[1][i][1] = sc[1]; tex_wh[1][i][0] = wh[0]; tex_wh[1][i][1] = wh[1];
    }
    up_fix.sx = 0;
    {   // a scaled scene's half-size buffers brought back by nearest depth: the texel grid and step scaled (up_fix)
        static int off = -1;
        if (off < 0) off = getenv("LARECOMP_NO_UPSAMPLE_FIX") != NULL;
        bool scaled = !off && st.rt.ncolor && st.rt.color[0] && (pass_sx > 1.001f || pass_sy > 1.001f);
        int gs = scaled ? pr->fs_gather - 2 : -1;
        NvnTexture *gt = gs >= 0 && fabsf(tex_sc[1][gs][0] - pass_sx) < 0.01f * pass_sx &&
                         fabsf(tex_sc[1][gs][1] - pass_sy) < 0.01f * pass_sy ? shader_texture_object(1, &pr->fi->tex[gs]) : NULL;
        TexBackend *gb = gt ? gt->backend : NULL;
        if (gb && gt->width && gt->height) {
            up_fix.gw = st.rt.color[0]->width, up_fix.gh = st.rt.color[0]->height;
            up_fix.sx = (float)gb->width / (float)gt->width, up_fix.sy = (float)gb->height / (float)gt->height;
            up_fix.tw = gt->width, up_fix.th = gt->height, up_fix.aw = gb->width, up_fix.ah = gb->height;
            ndv = 0;  // (the vertex set again, with its constants patched)
            memset(cbw_patch[0].m, 0, sizeof cbw_patch[0].m);
            memset(cbw_patch[1].m, 0, sizeof cbw_patch[1].m);
            vset = stage_set(pr, pr->set_layout[0], 0, 0, pr->vi, NULL, NULL, 0, 0, 0, NULL, dyn, &ndv);
        }
    }
    if (prof) prof_tex += SDL_GetTicksNS() - prof_tx_;
    if (fabsf(pass_sx - pass_sy) > 0.01f * pass_sy && st.rt.ncolor && renderer_texture_presented(st.rt.color[0])) {
        // Draws into the swapchain image (see renderer.m): composites fill the window, UI goes in a centred 16:9 box.
        bool reads_scene = false;
        for (int i = 0; i < pr->fi->ntex && i < 64; i++)
            if ((tex_sc[1][i][0] != 1 || tex_sc[1][i][1] != 1) && tex_wh[1][i][0] == st.rt.color[0]->width &&
                tex_wh[1][i][1] == st.rt.color[0]->height)
                reads_scene = true;
        bool fullscreen_quad = r->x[2] <= 6 && st.viewport[0][0] == 0 && st.viewport[0][1] == 0 &&
                               st.viewport[0][2] >= st.rt.color[0]->width && st.viewport[0][3] >= st.rt.color[0]->height;
        bool fullscreen_fill = pr->fi->ntex == 0 && fullscreen_quad;
        if (fullscreen_quad && !reads_scene && pr->fi->ntex == 1 && (tex_sc[1][0][0] != 1 || tex_sc[1][0][1] != 1)) reads_scene = true;
        static uint64_t wide_frame = ~0ull;
        if (reads_scene) wide_frame = renderer_present_count();
        bool fade_fill = false;
        if (fullscreen_fill && st.ubuf[1][0].addr && st.ubuf[1][0].size >= 12) {
            const float *c = (const float *)(uintptr_t)st.ubuf[1][0].addr;
            bool black = c[0] < 0.01f && c[1] < 0.01f && c[2] < 0.01f, white = c[0] > 0.99f && c[1] > 0.99f && c[2] > 0.99f;
            fade_fill = black || white;
        }
        bool composite = reads_scene || fade_fill || (fullscreen_fill && wide_frame == renderer_present_count());
        if (!composite) wide_frame = ~0ull;
        extern bool widescreen_ui_centred(void);
        extern float widescreen_factor(void);
        float wf = widescreen_ui_centred() ? widescreen_factor() : 1.0f;
        bool tall_ui = wf > 0.0f && wf < 0.999f &&
                       st.ubuf[0][0].addr && st.ubuf[0][0].size >= 64 &&
                       ((const float *)(uintptr_t)st.ubuf[0][0].addr)[12] == 0 &&
                       ((const float *)(uintptr_t)st.ubuf[0][0].addr)[13] == 0 &&
                       ((const float *)(uintptr_t)st.ubuf[0][0].addr)[14] == -1.0f;
        if (!composite && !tall_ui) {
            int pw, ph;
            pass_size(&pw, &ph);
            float u = fminf(pass_sx, pass_sy);
            vp_sx = vp_sy = u;
            vp_ox = (pw - st.rt.color[0]->width * u) * 0.5f;
            vp_oy = (ph - st.rt.color[0]->height * u) * 0.5f;
        }
    }
    {   // camera-attached effects sized for 16:9 are widened with the view (runtime/hle/widescreen.c)
        extern float widescreen_effect_stretch(uint64_t fs_hash);
        float k = widescreen_effect_stretch(g_cur_fs_hash);
        float vx = vp[0] * vp_sx + vp_ox, vw = vp[2] * vp_sx;
        if (k > 1.0f) { vx -= vw * (k - 1) / 2; vw *= k; }
        set_viewport(vx, vp[1] * vp_sy + vp_oy, vw, vp[3] * vp_sy, zn, zf);
        if (g_debug_frame) {
            VkRect2D sr = scissor_rect();
            LOG("[draw]   vp %.2f %.2f %.2f %.2f (stretch %.3f, fs hash %016llx) scissor %d %d %u %u | guest sc %d %d %d %d | pass %ux%u s %.4f %.4f\n",
                vx, vp[1] * vp_sy + vp_oy, vw, vp[3] * vp_sy, k, (unsigned long long)g_cur_fs_hash, sr.offset.x, sr.offset.y,
                sr.extent.width, sr.extent.height, st.scissor[0][0], st.scissor[0][1], st.scissor[0][2], st.scissor[0][3], pass_w, pass_h,
                vp_sx, vp_sy);
        }
    }
    apply_scissor();
    float rs0[4] = {vp_sx, vp_sy, vp_ox, vp_oy};
    uint64_t prof_t1_ = prof ? SDL_GetTicksNS() : 0;
    VkDescriptorSet fset = stage_set(pr, pr->set_layout[1], 1, 1, pr->fi, rs0, tint, 0, 0, 0, fii, dyn + ndv, &ndf);
    up_fix.sx = 0;
    if (prof) prof_sets += SDL_GetTicksNS() - prof_t1_;
    VkDescriptorSet sets[2] = {vset, fset};
    // (the same sets and offsets as the previous draw - the set cache, stage_set: not bound again)
    uint32_t nd = ndv + ndf;
    if (ss_need(SS_SETS, ss.layout == pr->layout && ss.sets[0] == vset && ss.sets[1] == fset && ss.ndyn == nd &&
                       !memcmp(ss.dyn, dyn, nd * sizeof dyn[0]))) {
        ss.layout = pr->layout, ss.sets[0] = vset, ss.sets[1] = fset;
        ss.ndyn = nd;
        memcpy(ss.dyn, dyn, nd * sizeof dyn[0]);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pr->layout, 0, 2, sets, nd, dyn);
        stat_set_binds++;
    }
    if (pr->vi->uses_gmem_store) vc_mark_sbufs(0), note_gmem_store(0);
    if (pr->fi->uses_gmem_store) vc_mark_sbufs(1), note_gmem_store(1);
    if (pr->vi->uses_gmem_store || pr->fi->uses_gmem_store || (st.program && (st.program->stage_mask & ~3u)))
        pass_had_nonfrag_store = true;

    uint64_t prof_t2_ = prof ? SDL_GetTicksNS() : 0;
    // ---- indices (copied; the largest index bounds the vertex data copied below)
    uint32_t first = 0, count = (uint32_t)r->x[2], inst, base_inst, max_index = 0;
    int32_t base_vertex = 0;
    VkSpan ib = {0};
    VkIndexType itype_vk = VK_INDEX_TYPE_UINT32;
    uint32_t icount = 0;
    bool use_index = indexed || !native;
    const void *scan_src = NULL;  // deferred index scan (direct index buffer)
    uint32_t scan_isz = 0, scan_restart = 0;
    if (!indexed) {
        first = (uint32_t)r->x[1]; base_inst = (uint32_t)r->x[3]; inst = (uint32_t)r->x[4] ? (uint32_t)r->x[4] : 1;
        max_index = first + count;
        if (!native) {
            uint32_t *e = expand_indices(mode, count, NULL, 0, first, &icount);
            ib = vk_transient_copy(e, (uint64_t)icount * 4 + 4, 4);
            free(e);
        }
    } else {
        uint32_t itype = (uint32_t)r->x[1];
        uint64_t iaddr = r->x[3];
        base_vertex = (int32_t)r->x[4];
        base_inst = (uint32_t)r->x[5];
        inst = (uint32_t)r->x[6] ? (uint32_t)r->x[6] : 1;
        const void *src = (const void *)(uintptr_t)iaddr;
        uint32_t restart = st.prim_restart ? st.restart_index : 0xFFFFFFFFu;
        if (native && itype != 0) {
            uint32_t isz = itype == 1 ? 2 : 4;
            itype_vk = itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            icount = count;
            if (iaddr % isz == 0 && guest_direct(iaddr, (uint64_t)count * isz, &ib.buf, &ib.off)) {
                scan_src = src; scan_isz = isz; scan_restart = restart;  // max_index only if a stream gets copied
            } else {
                ib = vk_transient_copy(src, (uint64_t)count * isz + 4, 4);
#ifdef __ANDROID__
                // (no primitive restart - most draws: a plain maximum, which the compiler vectorizes; the scalar
                // loop with the restart test was ~9% of the render thread in the copy mode, every indexed draw)
                if (!st.prim_restart) {
                    uint32_t m = 0;
                    if (isz == 2) { const uint16_t *s = src; for (uint32_t i = 0; i < count; i++) m = s[i] > m ? s[i] : m; }
                    else { const uint32_t *s = src; for (uint32_t i = 0; i < count; i++) m = s[i] > m ? s[i] : m; }
                    if (m > max_index) max_index = m;
                } else
#endif
                if (isz == 2) { const uint16_t *s = src; for (uint32_t i = 0; i < count; i++) if (s[i] > max_index && s[i] != (uint16_t)restart) max_index = s[i]; }
                else { const uint32_t *s = src; for (uint32_t i = 0; i < count; i++) if (s[i] > max_index && s[i] != restart) max_index = s[i]; }
            }
        } else if (native) {  // 8-bit indices: widen to 16
            ib = vk_transient((uint64_t)count * 2 + 4, 4);
            uint16_t *w = ib.ptr;
            const uint8_t *s = src;
            for (uint32_t i = 0; i < count; i++) { w[i] = s[i] == 0xFF && st.prim_restart ? 0xFFFF : s[i]; if (s[i] > max_index && w[i] != 0xFFFF) max_index = s[i]; }
            itype_vk = VK_INDEX_TYPE_UINT16;
            icount = count;
        } else {
            uint32_t *e = expand_indices(mode, count, src, (int)itype, 0, &icount);
            for (uint32_t i = 0; i < icount; i++) if (e[i] > max_index) max_index = e[i];
            ib = vk_transient_copy(e, (uint64_t)icount * 4 + 4, 4);
            free(e);
        }
        if (!scan_src) {
            max_index += 1;
            if (base_vertex > 0) max_index += (uint32_t)base_vertex;
        }
    }
    if (use_index && ss_need(SS_IB, ss.ib == ib.buf && ss.io == ib.off && ss.it == itype_vk)) {
        ss.ib = ib.buf; ss.io = ib.off; ss.it = itype_vk;
        vkCmdBindIndexBuffer(cb, ib.buf, ib.off, itype_vk);
    }

    {   // LARECOMP_LOG_DRAW_BUFS=<fs hash>:<frame> (diagnosis, 2026-11-28 slow rain with the heap placed): where that
        // fragment shader's draws in that frame read - each vertex stream and constant buffer, beside LARECOMP_LOG_STORES
        // (the same frame's storing draws and dispatches: does a GPU store land in what this draw reads?)
        static uint64_t want = ~0ull;
        static long wframe;
        if (want == ~0ull) {
            const char *e = getenv("LARECOMP_LOG_DRAW_BUFS");
            unsigned long long h = 0;
            want = e && sscanf(e, "%llx:%ld", &h, &wframe) == 2 ? h : 0;
        }
        if (want && g_cur_fs_hash == want && (long)renderer_present_count() == wframe) {
            char line[900];
            int o = snprintf(line, sizeof line, "[drawbufs] frame %ld seq %llu fs %016llx inst %u:", wframe,
                             (unsigned long long)vk_pending_seq(), (unsigned long long)want, (unsigned)inst);
            for (int s = 0; s < 16 && o < (int)sizeof line - 40; s++)
                if (st.vbuf[s].addr) o += snprintf(line + o, sizeof line - o, " vb%d %llx+%llx", s, (unsigned long long)st.vbuf[s].addr,
                                                   (unsigned long long)st.vbuf[s].size);
            for (int g = 0; g < 2; g++)
                for (int k = 0; k < 18 && o < (int)sizeof line - 40; k++)
                    if (st.ubuf[g][k].addr) o += snprintf(line + o, sizeof line - o, " %ccb%d %llx+%llx", g ? 'f' : 'v', k + 3,
                                                          (unsigned long long)st.ubuf[g][k].addr, (unsigned long long)st.ubuf[g][k].size);
            LOG("%s\n", line);
        }
    }
    // ---- vertex streams: the range this draw can read, copied once per submission
    uint32_t used_streams = g_vk.dyn_vi ? cur_vi.used_streams : pp->k.used_streams;
    const uint32_t *vi_strides = g_vk.dyn_vi ? cur_vi.stride : pp->k.stride;
    const uint32_t *vi_divisors = g_vk.dyn_vi ? cur_vi.divisor : pp->k.divisor;
    for (int s = 0; s < 17; s++) {
        if (!(used_streams & (1u << s))) continue;
        uint32_t slot = vb_slot(used_streams, (uint32_t)s);
        VkSpan sp;
        if (s == ZERO_BINDING) {
            static const float zero[4] = {0, 0, 0, 1};
            sp = vk_transient_copy(zero, 16, 16);
        } else {
            Range v = st.vbuf[s];
            VkBuffer dbuf;
            VkDeviceSize doff;
            // A draw that reads past the stream's bound size (BOTW's lens streaks: a 4-vertex strip over 16-byte
            // streams, one vertex's worth, the corners from the vertex index) reads zeros there on the Switch; bound
            // directly, the heap past the stream (the next buffers' data) bent the quad into a hard-edged band.
            uint64_t reach = 0;
            if (vi_strides[s] && !use_index)
                reach = vi_divisors[s] ? ((uint64_t)base_inst + inst + vi_divisors[s] - 1) / vi_divisors[s] * vi_strides[s]
                                     : ((uint64_t)first + count) * vi_strides[s];
            if (v.addr && v.size && reach > v.size && reach <= (1u << 20)) {
                sp = vk_transient(reach, 16);
                memcpy(sp.ptr, (const void *)(uintptr_t)v.addr, v.size);
                memset((uint8_t *)sp.ptr + v.size, 0, reach - v.size);
                VkDeviceSize zoff = sp.off;
                if (!(ss_on && (ss.vb_known >> slot & 1) && ss.vb[slot] == sp.buf && ss.vo[slot] == zoff)) {
                    ss.vb[slot] = sp.buf; ss.vo[slot] = zoff; ss.vb_known |= 1u << slot;
                    vkCmdBindVertexBuffers(cb, slot, 1, &sp.buf, &zoff);
                }
                continue;
            }
            if (v.addr && v.size && guest_direct(v.addr, v.size, &dbuf, &doff)) {
                if (ss_on && (ss.vb_known >> slot & 1) && ss.vb[slot] == dbuf && ss.vo[slot] == doff) continue;
                ss.vb[slot] = dbuf; ss.vo[slot] = doff; ss.vb_known |= 1u << slot;
                vkCmdBindVertexBuffers(cb, slot, 1, &dbuf, &doff);
                continue;
            }
            if (scan_src) {  // copying after all: the index scan bounds the copy
                if (scan_isz == 2) { const uint16_t *q = scan_src; for (uint32_t i = 0; i < icount; i++) if (q[i] > max_index && q[i] != (uint16_t)scan_restart) max_index = q[i]; }
                else { const uint32_t *q = scan_src; for (uint32_t i = 0; i < icount; i++) if (q[i] > max_index && q[i] != scan_restart) max_index = q[i]; }
                max_index += 1;
                if (base_vertex > 0) max_index += (uint32_t)base_vertex;
                scan_src = NULL;
            }
            uint64_t stride = vi_strides[s], need;
            if (!stride) need = 256;
            else if (vi_divisors[s]) need = ((uint64_t)base_inst + inst + vi_divisors[s] - 1) / vi_divisors[s] * stride + 256;
            else need = (uint64_t)max_index * stride + 256;
            if (v.size && need > v.size) need = v.size;
            if (!v.addr) { static const uint8_t zero[256]; sp = vk_transient_copy(zero, 256, 16); }
            else sp = guest_copy(v.addr, need ? need : 16);
        }
        VkDeviceSize off = sp.off;
        if (ss_on && (ss.vb_known >> slot & 1) && ss.vb[slot] == sp.buf && ss.vo[slot] == off) continue;
        ss.vb[slot] = sp.buf; ss.vo[slot] = off; ss.vb_known |= 1u << slot;
        vkCmdBindVertexBuffers(cb, slot, 1, &sp.buf, &off);
    }

    if (prof) prof_vtx += SDL_GetTicksNS() - prof_t2_;
    if (g_gpuprof_frame && gp_n) {
#ifdef __ANDROID__
        static int per_draw = -1;
        if (per_draw < 0) per_draw = getenv("LARECOMP_GPUPROF_DRAWS") != NULL;
        // Each row spans its mark to the next one. Mark before the draw so its time, count and shader stay together.
        if (per_draw)
            gp_mark(cb, "draw vs %llx fs %llx n %u inst %u%s", (unsigned long long)pr->code[0], (unsigned long long)pr->code[1],
                    use_index ? icount : count, inst, use_index ? " idx" : "");
#endif
        if (!gp_draws[gp_n - 1]) {  // first draw of the row: its fragment shader hash
            size_t l = strlen(gp_label[gp_n - 1]);
            snprintf(gp_label[gp_n - 1] + l, sizeof gp_label[0] - l, ", first fs %016llx", (unsigned long long)g_cur_fs_hash);
        }
        gp_draws[gp_n - 1]++;
    }
    // ---- draw
    if (!use_index) vkCmdDraw(cb, count, inst, first, base_inst);
    else vkCmdDrawIndexed(cb, icount, inst, 0, base_vertex, base_inst);
#ifdef __ANDROID__
    if (mali_tile_split && draw_inplace_feedback) mali_pass_feedback = true;
#endif
    if (g_debug_frame) pick_after_draw();
    pass_written |= draw_w;
#ifdef __ANDROID__
    if (g_vk.mali_rp_merge_opt) g_mali_pass_draws++;
    if (g_vk.mali_rp_store_opt && g_mali_pass_store_none_mask) {
        uint32_t actual_w = draw_w & 0xFFu;
        if (pass_depth && dt && dw) actual_w |= 1u << 8;
        if (pass_stencil && sten) {
            uint32_t ops = st.ds[5] | st.ds[6] << 8 | st.ds[7] << 16;
            if (vk_mali_stencil_state_writes(true, ops, st.stencil_mask[0], st.stencil_mask[1])) actual_w |= 1u << 9;
        }
        mali_check_store_none_write(actual_w, "draw");
    }
#endif
    stat_draws++;
    cum_draws++;
}

static void debug_draw(Prog *pr, CmdRec *r, bool indexed) {
    LOG("[draw] %s inst %llu mode %llu count %llu prog vs=%llx fs=%llx | vs cb %#x fs cb %#x | rt %d", indexed ? "e" : "a",
        (unsigned long long)(indexed ? r->x[6] : r->x[4]), (unsigned long long)r->x[0], (unsigned long long)r->x[2],
        (unsigned long long)st.program->stages[0].code_addr, (unsigned long long)st.program->stages[1].code_addr,
        pr->vi->cbuf_mask, pr->fi->cbuf_mask, st.rt.ncolor);
    for (int i = 0; i < st.rt.ncolor; i++)
        if (st.rt.color[i]) LOG(" %ux%u/f%#x@%llx(%p)", st.rt.color[i]->width, st.rt.color[i]->height, st.rt.color[i]->format,
                                (unsigned long long)st.rt.color[i]->addr, (void *)st.rt.color[i]);
    if (st.rt.depth) LOG(" d%#x %p", st.rt.depth->format, (void *)st.rt.depth);
    LOG(" | vp %.0f %.0f %.0f %.0f | attrs %#x blend %#x ds %02x%02x%02x poly %02x%02x chmask %08x\n", st.viewport[0][0], st.viewport[0][1],
        st.viewport[0][2], st.viewport[0][3], pr->vi->attr_mask, st.color_state[0], st.ds[0], st.ds[1], st.ds[2], st.poly[0], st.poly[1],
        st.channel_mask);
    if (st.color_state[0] & 1)  // (target 0's blend: srcC dstC srcA dstA eqC eqA, as BlendState stores them)
        LOG("[draw]   blend0 %u %u %u %u eq %u %u color %.3f %.3f %.3f %.3f\n", st.blend[0][1], st.blend[0][2],
            st.blend[0][3], st.blend[0][4], st.blend[0][5], st.blend[0][6], st.blend_color[0], st.blend_color[1],
            st.blend_color[2], st.blend_color[3]);
    if (getenv("LARECOMP_DEBUG_TEXSTATE"))  // vertex attributes: guest format, stream, offset, stride
        for (int i = 0; i < 16; i++)
            if (pr->vi->attr_mask & (1u << i)) {
                uint32_t a = i < st.nattrib ? st.attrib[i] : 0;
                uint32_t sn = (a >> 8) & 0x1F;
                LOG("[draw]   attr%d: fmt %#x stream %u off %u stride %u divisor %u buffer %llx size %llu\n", i, a & 0xFF, sn, a >> 13,
                    sn < (uint32_t)st.nstream ? st.stream[sn][0] : 0, sn < (uint32_t)st.nstream ? st.stream[sn][1] : 0,
                    sn < 16 ? (unsigned long long)st.vbuf[sn].addr : 0ull, sn < 16 ? (unsigned long long)st.vbuf[sn].size : 0ull);
            }
    if (getenv("LARECOMP_DEBUG_DATA")) {  // vertex streams 0-1 and fragment cbufs: the first floats (=2: vertex cbufs whole)
        int full = atoi(getenv("LARECOMP_DEBUG_DATA")) >= 2;
        LOG("[draw]   depth range %.9g %.9g offset enables %#x factor %.9g units %.9g clamp %.9g\n",
            st.depth_range[0][0], st.depth_range[0][1], st.poly[3], st.poly_offset[0], st.poly_offset[1], st.poly_offset[2]);
        for (int c = 0; c < 18; c++) {
            if (!((pr->vi->cbuf_mask >> c) & 1)) continue;
            Range r = c >= 3 ? st.ubuf[0][c - 3] : (Range){0, 0};
            if (c == 1) r = (Range){st.program->stages[0].code_addr + st.program->stages[0].const_offset,
                                  st.program->stages[0].const_size};
            if (!r.addr) continue;
            const float *u = (const float *)(uintptr_t)r.addr;
            LOG("[draw]   vcb%d %llx size %u:", c, (unsigned long long)r.addr, (unsigned)r.size);
            for (int k = 0; k < (full ? 16384 : 160) && k * 4 < (int)r.size; k++) LOG(" %.9g", u[k]);
            LOG("\n");
        }
        for (int i = 0; full && i < 16 && i < st.nattrib; i++) {  // integer attributes (bone indices): their range
            uint32_t a = st.attrib[i], f = a & 0xFF, sn = (a >> 8) & 0x1F, n = f == 0x27 ? 4 : f == 0x0F ? 2 : f == 0x03 ? 1 : 0;
            if (!(pr->vi->attr_mask & (1u << i)) || sn >= 16 || sn >= (uint32_t)st.nstream || !st.vbuf[sn].addr) continue;
            uint64_t stride = st.stream[sn][0], nv = stride ? st.vbuf[sn].size / stride : 0;
            const uint8_t *p = (const uint8_t *)(uintptr_t)st.vbuf[sn].addr + (a >> 13);
            if (f == 0x25 || f == 0x0D) {  // (weights: vertices whose weights add up to nothing)
                uint32_t w = f == 0x25 ? 4 : 2;
                uint64_t z = 0, off3 = 0, off4 = 0;
                for (uint64_t v = 0; v < nv; v++) {
                    unsigned s = 0, s3 = 0;
                    for (uint32_t k = 0; k < w; k++) s += p[v * stride + k], s3 += k < 3 ? p[v * stride + k] : 0;
                    z += s == 0;
                    off4 += s < 252 || s > 258;
                    if (w != 4 || (s3 >= 252 && s3 <= 258)) continue;
                    if (off3++ < 4) {  // (the vertex's whole record: its indices beside)
                        LOG("[draw]   attr%d vertex %llu:", i, (unsigned long long)v);
                        for (uint64_t k = 0; k < stride && k < 16; k++) LOG(" %u", ((const uint8_t *)(uintptr_t)st.vbuf[sn].addr)[v * stride + k]);
                        LOG("\n");
                    }
                }
                LOG("[draw]   attr%d unorm: %llu vertices, %llu with all-zero weights, %llu whose first 3 don't add to 1, %llu all 4\n",
                    i, (unsigned long long)nv, (unsigned long long)z, (unsigned long long)off3, (unsigned long long)off4);
                continue;
            }
            if (!n) continue;
            unsigned mx = 0, hist[256] = {0};
            for (uint64_t v = 0; v < nv; v++)
                for (uint32_t k = 0; k < n; k++) { unsigned b = p[v * stride + k]; hist[b]++; if (b > mx) mx = b; }
            LOG("[draw]   attr%d ints: %llu vertices, max %u, values used:", i, (unsigned long long)nv, mx);
            for (unsigned b = 0; b < 256; b++) if (hist[b]) LOG(" %u", b);
            LOG("\n");
        }
        for (int s = 0; s < 8; s++) {  // (2 to 7: per-instance streams - a particle's own values)
            if (!st.vbuf[s].addr) continue;
            const float *v = (const float *)(uintptr_t)st.vbuf[s].addr;
            LOG("[draw]   vbuf%d %llx size %llu:", s, (unsigned long long)st.vbuf[s].addr, (unsigned long long)st.vbuf[s].size);
            for (int k = 0; k < 16 && (s < 2 || (uint64_t)k * 4 < st.vbuf[s].size); k++) LOG(" %.4g", v[k]);
            LOG("\n");
        }
        for (int k = 0; k < 4; k++)  // the vertex stage's storage buffers (LDG / STG through driver cb0 0x110..)
            if (st.sbuf[0][k].addr) {
                const uint32_t *u = (const uint32_t *)(uintptr_t)st.sbuf[0][k].addr;
                LOG("[draw]   vsbuf%d %llx size %llu:", k, (unsigned long long)st.sbuf[0][k].addr, (unsigned long long)st.sbuf[0][k].size);
                for (int j = 0; j < 32 && j * 4 < (int)st.sbuf[0][k].size; j++) LOG(" %08x", u[j]);
                LOG("\n");
            }
        for (int c = 0; c < 18; c++) {
            if (!((pr->fi->cbuf_mask >> c) & 1)) continue;
            Range r = c >= 3 ? st.ubuf[1][c - 3] : (Range){0, 0};  // (hardware bank c: ubuf[c - 3]; 1: the shader's own)
            if (c == 1) r = (Range){st.program->stages[1].code_addr + st.program->stages[1].const_offset,
                                  st.program->stages[1].const_size};
            if (!r.addr) continue;
            const float *u = (const float *)(uintptr_t)r.addr;
            LOG("[draw]   fcb%d %llx size %u:", c, (unsigned long long)r.addr, (unsigned)r.size);
            for (int k = 0; k < 96 && k * 4 < (int)r.size; k++) LOG(" %.6g", u[k]);
            LOG("\n");
        }
    }
    for (int i = 0; i < pr->vi->ntex && i < 64 && getenv("LARECOMP_DEBUG_TEXSTATE"); i++) {  // vertex textures
        NvnTexture *t = shader_texture_object(0, &pr->vi->tex[i]);
        const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
        if (!t) { LOG("[draw]   vtex%d: none\n", i); continue; }
        uint64_t n = t->layout.fmt && t->addr ? tegra_total_size(&t->layout) : 0, nz = 0;
        for (uint64_t k = 0; k < n; k += 64) nz += ((const uint8_t *)(uintptr_t)t->addr)[k] != 0;
        LOG("[draw]   vtex%d: %p %ux%ux%u f%#x target %u flags %#x addr %llx: image %d gpu_owned %d uploaded %d dynamic %d, guest nonzero %llu/%llu\n",
            i, (void *)t, t->width, t->height, t->depth, t->format, t->target, t->flags, (unsigned long long)t->addr, b != NULL,
            b ? b->gpu_owned : 0, b ? b->uploaded : 0, b ? b->dynamic : 0, (unsigned long long)nz, (unsigned long long)(n + 63) / 64);
    }
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {  // fragment textures: guest size / format, allocation, scale
        NvnTexture *t = shader_texture_object(1, &pr->fi->tex[i]);
        const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
        if (!t) {
            const ShaderTexture *stx = &pr->fi->tex[i];
            int slot = ((int)stx->handle_offset - 0x20) / 8;
            uint64_t h = shader_texture_handle(1, stx);
            LOG("[draw]   tex%d: none (handle offset %#x slot %d bindless %d c%u[%#x] (ubuf %llx size %llu) handle %llx, pool %d entries, type %d)\n",
                i, stx->handle_offset, slot, stx->bindless, stx->bindless_cbuf, stx->bindless_offset,
                stx->bindless_cbuf >= 3 && stx->bindless_cbuf < 21 ? (unsigned long long)st.ubuf[1][stx->bindless_cbuf - 3].addr : 0ull,
                stx->bindless_cbuf >= 3 && stx->bindless_cbuf < 21 ? (unsigned long long)st.ubuf[1][stx->bindless_cbuf - 3].size : 0ull, (unsigned long long)h,
                st.tpool ? st.tpool->count : -1, stx->type);
            continue;
        }
        LOG("[draw]   tex%d: %p %ux%u f%#x @%llx lv %u -> %ux%u scale %.4f %.4f%s%s\n", i, (void *)t, t->width, t->height, t->format,
            (unsigned long long)t->addr, b ? b->levels : 0, b ? b->width : 0, b ? b->height : 0, b ? b->sx : 0, b ? b->sy : 0,
            b && b->scalable ? " scalable" : "", b && b->presented ? " presented" : "");
        {   // LARECOMP_DUMP_SAMPLED=<w>x<h>:<hex nvn format>: that sampled texture's every layer, level 0, raw (once a
            // debug frame, after the current pass: build/sampled_<w>x<h>_L<layer>.raw)
            // (<w>x<h>:<format>@<hex address>: only the one at that address)
            static int dw = -1, dh, df;
            static unsigned long long da;
            if (dw < 0) { dw = 0; const char *e = getenv("LARECOMP_DUMP_SAMPLED"); if (e) sscanf(e, "%dx%d:%x@%llx", &dw, &dh, &df, &da); }
            extern TexBackend *g_dump_sampled;
            static uint64_t dumped_frame = ~0ull;
            if (dw && b && (int)t->width == dw && (int)t->height == dh && (int)t->format == df && (!da || t->addr == da) &&
                dumped_frame != renderer_present_count()) {
                dumped_frame = renderer_present_count();
                g_dump_sampled = b;
            }
        }
        if (getenv("LARECOMP_DEBUG_TEXSTATE") && !b) {
            uint64_t n = t->layout.fmt && t->addr ? tegra_total_size(&t->layout) : 0, nz = 0;
            for (uint64_t k = 0; k < n; k += 64) nz += ((const uint8_t *)(uintptr_t)t->addr)[k] != 0;
            LOG("[draw]     no image yet: stride %llu flags %#x addr %llx levels %u layout bh %u, guest bytes nonzero %llu/%llu\n",
                (unsigned long long)t->stride, t->flags, (unsigned long long)t->addr, t->levels, t->layout.block_height_log2, (unsigned long long)nz, (unsigned long long)(n + 63) / 64);
        }
        if (getenv("LARECOMP_DEBUG_TEXSTATE") && b && t->addr) {  // where its texels come from: the CPU's memory or GPU work
            uint64_t n = t->layout.fmt ? tegra_total_size(&t->layout) : 0, nz = 0;
            for (uint64_t k = 0; k < n; k += 64) nz += ((const uint8_t *)(uintptr_t)t->addr)[k] != 0;
            LOG("[draw]     flags %#x addr %llx size %llu: gpu_owned %d uploaded %d dynamic %d, guest bytes nonzero %llu/%llu\n",
                t->flags, (unsigned long long)t->addr, (unsigned long long)n, b->gpu_owned, b->uploaded, b->dynamic,
                (unsigned long long)nz, (unsigned long long)(n + 63) / 64);
            const NvnTexEntry *te = shader_texture_entry(1, &pr->fi->tex[i]);
            LOG("[draw]     target %u depth %u layers %u swizzle %u %u %u %u | view %d setmask %#x swizzle %u %u %u %u levels %u+%u "
                "layers %u+%u format %#x target %u ds %u | shader type %d\n",
                t->target, t->depth, b->layers, t->swizzle[0], t->swizzle[1], t->swizzle[2], t->swizzle[3], te ? te->has_view : -1,
                te && te->has_view ? te->view.setmask : 0, te ? te->view.swizzle[0] : 0, te ? te->view.swizzle[1] : 0,
                te ? te->view.swizzle[2] : 0, te ? te->view.swizzle[3] : 0, te ? te->view.base_level : 0, te ? te->view.num_levels : 0,
                te ? te->view.min_layer : 0, te ? te->view.num_layers : 0, te ? te->view.format : 0, te ? te->view.target : 0,
                te ? te->view.ds_mode : 0, pr->fi->tex[i].type);
            uint64_t sh = shader_texture_handle(1, &pr->fi->tex[i]);
            uint32_t tsc = (uint32_t)(sh >> 20) & 0xFFF;
            if (st.spool && tsc < (uint32_t)st.spool->count) {
                const NvnSamplerDesc *sd = &((const NvnSamplerDesc *)st.spool->entries)[tsc];
                LOG("[draw]     sampler %u (handle %llx): min %u mag %u wrap %u %u lod %.3f..%.3f bias %.3f aniso %.1f compare %u/%u border %g %g %g %g\n", tsc,
                    (unsigned long long)sh, sd->min_filter,
                    sd->mag_filter, sd->wrap[0], sd->wrap[1], sd->lod_min, sd->lod_max, sd->lod_bias, sd->max_aniso, sd->compare_mode, sd->compare_func,
                    sd->border[0], sd->border[1], sd->border[2], sd->border[3]);
            }
        }
    }
}

// ================================================================== texture copies
static void copy_region_dims(NvnTexture *t, const TexRefRec *ref, uint64_t row_stride, uint64_t img_stride,
                             const FormatInfo **fi, int32_t rg[6], int *level, uint64_t *row, uint64_t *img) {
    *fi = nvn_format_info(t->format);
    memcpy(rg, ref->region, sizeof ref->region);
    if (!rg[3]) rg[3] = (int32_t)t->width;
    if (!rg[4]) rg[4] = (int32_t)t->height;
    if (!rg[5]) rg[5] = 1;
    *level = ref->has_view && (ref->view.setmask & 1) ? ref->view.base_level : 0;
    uint32_t wb = ((uint32_t)rg[3] + (*fi)->bw - 1) / (*fi)->bw, hb = ((uint32_t)rg[4] + (*fi)->bh - 1) / (*fi)->bh;
    *row = row_stride ? row_stride : (uint64_t)wb * (*fi)->bpb;
    *img = img_stride ? img_stride : *row * hb;
}

static void copy_buffer_to_texture(uint64_t src, const TexRefRec *dst, uint64_t row_stride, uint64_t img_stride) {
    snap_reason = "buf2tex"; snapshots_invalidate(NULL);
    NvnTexture *t = (NvnTexture *)(uintptr_t)dst->tex;
    {   extern uint64_t nvn_watch_texaddr(void);
        uint64_t wa = nvn_watch_texaddr();
        if (wa && t && t->addr <= wa && wa < t->addr + tegra_total_size(&t->layout))
            LOG("[watch] frame %llu: buffer %llx -> texture %ux%ux%u f%#x region %d %d %d %d %d %d\n", (unsigned long long)renderer_present_count(),
                (unsigned long long)src, t->width, t->height, t->depth, t->format, dst->region[0], dst->region[1], dst->region[2],
                dst->region[3], dst->region[4], dst->region[5]);
    }
    if (!t || !src) return;
    alias_before_write(t, 0, "upload");
    vk_end_pass();
    const FormatInfo *fi;
    int32_t rg[6];
    int level;
    uint64_t row, img;
    copy_region_dims(t, dst, row_stride, img_stride, &fi, rg, &level, &row, &img);
    if (!fi || !fi->bpb) return;
    TexBackend *b = vk_tex(t, false);  // prior CPU contents uploaded first
    if (b->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) return;
    if (b->astc_bw) {  // (blocks would need the CPU decode: not seen in the game yet)
        static int nlog;
        if (nlog++ < 5) LOG("[vk] buffer -> ASTC texture copy skipped (%ux%u)\n", t->width, t->height);
        return;
    }
#ifdef __ANDROID__
    if (b->bc_astc_mode != VK_BC_ASTC_NONE) {
        static int nlog;
        if (nlog++ < 5) LOG("[vk] buffer -> BC-transcoded ASTC texture copy skipped (%ux%u nvn %#x)\n",
                            t->width, t->height, t->format);
        return;
    }
#endif
    renderer_mark_gpu_owned(t);
#ifdef __ANDROID__
    vk_mali_rp_flush_clears_for(b->image);
#endif
    bool array = b->layers > 1 && b->depth == 1;
    uint32_t hb = ((uint32_t)rg[4] + fi->bh - 1) / fi->bh, wb = ((uint32_t)rg[3] + fi->bw - 1) / fi->bw;
    bool depth16_expand = vk_depth16_wide(t->format, b->format);
    uint32_t out_bpb = fi->bpb == 3 || depth16_expand ? 4 : fi->bpb;
    uint32_t nz = (uint32_t)rg[5];
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    uint64_t out_row = (uint64_t)wb * out_bpb;
    VkSpan s = vk_transient(out_row * hb * nz, 16);
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < hb; y++) {
            const uint8_t *sr = (const uint8_t *)(uintptr_t)(src + (uint64_t)z * img + (uint64_t)y * row);
            uint8_t *dr = (uint8_t *)s.ptr + ((uint64_t)z * hb + y) * out_row;
            if (out_bpb == fi->bpb) memcpy(dr, sr, out_row);
            else if (depth16_expand) {
                for (uint32_t x = 0; x < wb; x++) {
                    uint16_t value;
                    memcpy(&value, sr + x * 2, sizeof value);
                    uint32_t wide = vk_depth16_out(value, b->format);
                    memcpy(dr + x * 4, &wide, sizeof wide);
                }
            } else for (uint32_t x = 0; x < wb; x++) { memcpy(dr + x * 4, sr + x * 3, 3); dr[x * 4 + 3] = 255; }
        }
    VkBufferImageCopy c = {.bufferOffset = s.off, .bufferRowLength = wb * fi->bw, .bufferImageHeight = hb * fi->bh,
                           .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect,
                                                (uint32_t)level, array ? (uint32_t)rg[2] : 0, array ? nz : 1},
                           .imageOffset = {rg[0], rg[1], array ? 0 : rg[2]},
                           .imageExtent = {(uint32_t)rg[3], (uint32_t)rg[4], array ? 1 : nz}};
    vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    vk_mali_bar_on_nonfrag_prod(&g_mali_bar);
}

static void copy_texture_to_buffer(const TexRefRec *src, uint64_t dst, uint64_t row_stride, uint64_t img_stride) {
    NvnTexture *t = (NvnTexture *)(uintptr_t)src->tex;
    {   static int nlog;  // LARECOMP_LOG_READBACK=1: the game's texture readbacks (the save thumbnail is one)
        if (getenv("LARECOMP_LOG_READBACK") && nlog++ < 20) LOG("[vk] texture -> buffer %p %ux%u f%#x flags %#x -> %llx\n", (void *)t, t ? t->width : 0, t ? t->height : 0,
                             t ? t->format : 0, t ? t->flags : 0, (unsigned long long)dst);
    }
    if (!t || !dst || dst < HEAP_BASE) return;
    t = alias_read(t);
    vk_end_pass();
#ifdef __ANDROID__
    vk_bc_shadows_resolve(NULL, NULL, NULL, 0);
#endif
    const FormatInfo *fi;
    int32_t rg[6];
    int level;
    uint64_t row, img;
    copy_region_dims(t, src, row_stride, img_stride, &fi, rg, &level, &row, &img);
    if (!fi || !fi->bpb || fi->bpb == 3 || row % fi->bpb) return;
    TexBackend *b = vk_tex(t, false);
#ifdef __ANDROID__
    if (b->bc_vf || b->astc_bw) {  // decoded on the CPU: texels, not the guest's blocks (no encoder back)
        static int nlog;           // (the first 5, then every 256th: the guest's buffer keeps what it had)
        if (nlog++ < 5 || nlog % 256 == 0)
            LOG("[vk] (%d so far) texture -> buffer copy from a CPU-decoded compressed texture skipped (%ux%u f%#x)\n",
                nlog, t->width, t->height, t->format);
        return;
    }
    vk_mali_rp_flush_clears_for(b->image);
#endif
    bool depth16_pack = vk_depth16_wide(t->format, b->format);
    float tsx, tsy;
    renderer_texture_scale(t, &tsx, &tsy);
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkImage srcimg = b->image;
    VmaAllocation small_mem = NULL;
    if ((tsx != 1 || tsy != 1) && level == 0 && !renderer_format_is_depth(t->format)) {
        // the CPU expects guest-sized texels: filter the scaled allocation down first
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = b->format,
                                .extent = {t->width, t->height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &srcimg, &small_mem, NULL));
        vk_image_init_layout(cb, srcimg, VK_IMAGE_ASPECT_COLOR_BIT);
        VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)b->width, (int32_t)b->height, 1}},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)t->width, (int32_t)t->height, 1}}};
        vkCmdBlitImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, srcimg, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
        vk_full_barrier(cb);
    }
    bool array = b->layers > 1 && b->depth == 1;
    uint32_t nz = (uint32_t)rg[5];
    uint32_t wb = ((uint32_t)rg[3] + fi->bw - 1) / fi->bw, hb = ((uint32_t)rg[4] + fi->bh - 1) / fi->bh;
    ReadbackLayout rl = readback_layout((uint64_t)wb * (depth16_pack ? 4u : fi->bpb), hb, nz, row, img);
    uint64_t readback_size = rl.size, total = readback_size;
    VkSpan out = vk_readback(readback_size);
    VkBufferImageCopy c = {.bufferOffset = out.off, .bufferRowLength = wb * fi->bw,
                           .bufferImageHeight = hb * fi->bh,
                           .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect,
                                                (uint32_t)level, array ? (uint32_t)rg[2] : 0, array ? nz : 1},
                           .imageOffset = {rg[0], rg[1], array ? 0 : rg[2]},
                           .imageExtent = {(uint32_t)rg[3], (uint32_t)rg[4], array ? 1 : nz}};
    vkCmdCopyImageToBuffer(cb, srcimg, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    vk_mali_bar_on_nonfrag_prod(&g_mali_bar);
    wait_why = "texture -> buffer readback";
    renderer_flush();  // the CPU may read the result right after the fence
    vk_readback_ready(readback_size);
    if (depth16_pack) {
        // The guest buffer is D16 even though the host image is D32 or D24. Preserve guest row/image strides.
        for (uint32_t z = 0; z < nz; z++)
            for (uint32_t y = 0; y < (uint32_t)rg[4]; y++)
                for (uint32_t x = 0; x < (uint32_t)rg[3]; x++) {
                    uint32_t wide;
                    memcpy(&wide, (const uint8_t *)out.ptr + (uint64_t)z * rl.slice + (uint64_t)y * rl.row + x * 4, sizeof wide);
                    uint16_t value = vk_depth16_in(wide, b->format);
                    memcpy((uint8_t *)(uintptr_t)dst + (uint64_t)z * img + (uint64_t)y * row + x * 2, &value, sizeof value);
                }
    } else readback_to_guest((uint8_t *)(uintptr_t)dst, out.ptr, rl, (uint64_t)wb * fi->bpb, hb, nz, row, img);
    {   static int nlog;
        if (getenv("LARECOMP_LOG_READBACK") && nlog++ < 20) {
            uint64_t nz = 0;
            for (uint64_t k = 0; k < total; k += 4) nz += ((const uint32_t *)out.ptr)[k / 4] != 0;
            LOG("[vk]   read back %llu bytes (%llu words nonzero), gpu_owned %d, aliased %d, level %d region %d %d %d %d %d %d\n",
                (unsigned long long)total, (unsigned long long)nz, b->gpu_owned, t != (NvnTexture *)(uintptr_t)src->tex, level,
                rg[0], rg[1], rg[2], rg[3], rg[4], rg[5]);
        }
    }
    if (small_mem) vmaDestroyImage(g_vk.vma, srcimg, small_mem);
}

static void copy_texture(const TexRefRec *src, const TexRefRec *dst, uint64_t flags) {
    {   extern uint64_t nvn_watch_texaddr(void);
        NvnTexture *ws = (NvnTexture *)(uintptr_t)src->tex, *wd = (NvnTexture *)(uintptr_t)dst->tex;
        uint64_t wa = nvn_watch_texaddr();
        bool in_s = ws && ws->addr <= wa && wa < ws->addr + tegra_total_size(&ws->layout);
        bool in_d = wd && wd->addr <= wa && wa < wd->addr + tegra_total_size(&wd->layout);
        if (wa && (in_s || in_d))
            LOG("[watch] frame %llu: copy %ux%u f%#x @%llx -> %ux%u f%#x @%llx\n", (unsigned long long)renderer_present_count(),
                ws ? ws->width : 0, ws ? ws->height : 0, ws ? ws->format : 0, ws ? (unsigned long long)ws->addr : 0ull,
                wd ? wd->width : 0, wd ? wd->height : 0, wd ? wd->format : 0, wd ? (unsigned long long)wd->addr : 0ull);
    }
    snap_reason = "tex2tex"; snapshots_invalidate(NULL);
    NvnTexture *st_ = (NvnTexture *)(uintptr_t)src->tex, *dt = (NvnTexture *)(uintptr_t)dst->tex;
    if (!st_ || !dt) return;
    vk_end_pass();
#ifdef __ANDROID__
    vk_bc_shadows_resolve(NULL, NULL, NULL, 0);
#endif
    if (dl_on == 2) renderer_flush();  // (LARECOMP_VK_DEVLOST_TRACE=2: each copy its own submission, waited on)
    gp_mark(vk_cmd(), "copy texture %ux%u -> %ux%u", st_->width, st_->height, dt->width, dt->height);
    dl_note("copy texture %ux%u f%#x -> %ux%u f%#x (%p -> %p)", st_->width, st_->height, st_->format, dt->width, dt->height,
            dt->format, (void *)st_, (void *)dt);
    TexBackend *s = vk_tex(st_, false);
    (void)renderer_is_gpu_owned(dt);
    TexBackend *d = dt->backend;
    const int32_t *sr = src->region, *dr = dst->region;
    float ssx, ssy, dsx, dsy;
    renderer_texture_scale(st_, &ssx, &ssy);
    renderer_texture_scale(dt, &dsx, &dsy);
    int sx0 = (int)lroundf(sr[0] * ssx), sy0 = (int)lroundf(sr[1] * ssy);
    int dx0 = (int)lroundf(dr[0] * dsx), dy0 = (int)lroundf(dr[1] * dsy);
    int sw = sr[3] ? (int)lroundf(sr[3] * ssx) : (int)s->width, sh = sr[4] ? (int)lroundf(sr[4] * ssy) : (int)s->height;
    int dw = dr[3] ? (int)lroundf(dr[3] * dsx) : (int)d->width, dh = dr[4] ? (int)lroundf(dr[4] * dsy) : (int)d->height;
    uint32_t slv = src->has_view && (src->view.setmask & 1) ? src->view.base_level : 0;
    uint32_t dlv = dst->has_view && (dst->view.setmask & 1) ? dst->view.base_level : 0;
    uint32_t sly = src->has_view && (src->view.setmask & 2) ? src->view.min_layer : 0;
    uint32_t dly = dst->has_view && (dst->view.setmask & 2) ? dst->view.min_layer : 0;
    if (slv >= s->levels || dlv >= d->levels || sly >= s->layers || dly >= d->layers) return;
    // the region's z / depth: slices of a 3D image, layers of an array (copy_slice)
    bool s3 = s->base_type == VK_IMAGE_VIEW_TYPE_3D, d3 = d->base_type == VK_IMAGE_VIEW_TYPE_3D;
    int32_t snz = sr[5] ? sr[5] : dr[5], dnz = dr[5] ? dr[5] : sr[5];
    uint32_t ns = copy_slice_count(sr[2], snz, s3 ? level_extent(s->depth, slv) : s->layers - sly);
    uint32_t nd = copy_slice_count(dr[2], dnz, d3 ? level_extent(d->depth, dlv) : d->layers - dly);
    uint32_t nz = ns < nd ? ns : nd;
    if (!nz) return;
    {   // whole-image regions are the level's extent, and every region stays inside its level: scaled allocations
        // (internal resolution below 1x) round guest regions past the edge, and out-of-bounds copies / blits are
        // undefined in Vulkan (garbage that changed every frame on NVIDIA: flicker in the depth pyramid's users)
        int slw = (int)level_extent(s->width, slv), slh = (int)level_extent(s->height, slv);
        int dlw = (int)level_extent(d->width, dlv), dlh = (int)level_extent(d->height, dlv);
        if (!sr[3]) sw = slw - sx0;
        if (!sr[4]) sh = slh - sy0;
        if (!dr[3]) dw = dlw - dx0;
        if (!dr[4]) dh = dlh - dy0;
        if (sx0 + sw > slw) sw = slw - sx0;
        if (sy0 + sh > slh) sh = slh - sy0;
        if (dx0 + dw > dlw) dw = dlw - dx0;
        if (dy0 + dh > dlh) dh = dlh - dy0;
        if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    }
#ifdef __ANDROID__
    // ASTC images lack BLIT_DST_BIT (and may lack BLIT_SRC_BIT; BC5 LA remaps G->A): only exact same-format copies allowed.
    bool same_copy = s->samples == d->samples && sw == dw && sh == dh && s->format == d->format &&
                     s->bc_astc_mode == d->bc_astc_mode;
    if (!same_copy &&
        (s->bc_astc_mode != VK_BC_ASTC_NONE || d->bc_astc_mode != VK_BC_ASTC_NONE ||
         vk_format_is_astc_ldr(d->format))) {
        static int nlog;
        if (nlog++ < 5) LOG("[vk] ASTC/BC-transcoded copy skipped (%d/%u -> %d/%u %dx%d -> %dx%d)\n",
                            s->format, s->bc_astc_mode, d->format, d->bc_astc_mode, sw, sh, dw, dh);
        return;
    }
#endif
    d = vk_tex(dt, true);
#ifdef __ANDROID__
    if (g_mali_dclears.count > 0) {
        vk_mali_rp_flush_clears_for(s->image);
        vk_mali_rp_flush_clears_for(d->image);
        if (naliases) {
            NvnTexture *sa_t = alias_read(st_);
            if (sa_t && sa_t->backend) vk_mali_rp_flush_clears_for(((TexBackend *)sa_t->backend)->image);
        }
    }
#endif
    renderer_mark_gpu_owned(dt);
    if (renderer_texture_presented(dt) && st_->width == dt->width && st_->height == dt->height) renderer_texture_mark_presented(st_);
    renderer_texture_first_write(dt);
    renderer_texture_level_fresh(dt);
    if (g_debug_frame || ct_on())
        LOG("[copytex] %p %ux%u f%#x lv%u (%d,%d %dx%d) [%ux%u] -> %p %ux%u f%#x lv%u (%d,%d %dx%d) [%ux%u] phys (%d,%d %dx%d) -> (%d,%d %dx%d) flags %llx\n",
            (void *)st_, st_->width, st_->height, st_->format, slv, sr[0], sr[1], sr[3], sr[4], s->width, s->height, (void *)dt, dt->width,
            dt->height, dt->format, dlv, dr[0], dr[1], dr[3], dr[4], d->width, d->height, sx0, sy0, sw, sh, dx0, dy0, dw, dh,
            (unsigned long long)flags);
    if (copy_opt() && sx0 == 0 && sy0 == 0 && dx0 == 0 && dy0 == 0 && sw == (int)s->width && sh == (int)s->height && dw == (int)d->width &&
        dh == (int)d->height && slv == 0 && dlv == 0 && sly == 0 && dly == 0 && alias_make(st_, dt, s, d)) {
        if (ct_on()) LOG("[ct] alias made %p -> %p\n", (void *)st_, (void *)dt);
        return;
    }
    alias_before_write(dt, 0, "copy dst");
    if (naliases) s = alias_read(st_)->backend;
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkImageAspectFlags sa = s->aspect, da = d->aspect;
    if (s->samples > 1 && d->samples == 1 && sw == dw && sh == dh && s->format == d->format && !(sa & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        VkImageResolve rv = {.srcSubresource = {sa, slv, sly, 1}, .srcOffset = {sx0, sy0, 0}, .dstSubresource = {da, dlv, dly, 1},
                             .dstOffset = {dx0, dy0, 0}, .extent = {(uint32_t)sw, (uint32_t)sh, 1}};
        vkCmdResolveImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rv);
        return;
    }
    if (s->samples != d->samples) return;
    if (sw == dw && sh == dh && s->format == d->format
#ifdef __ANDROID__
        && s->bc_astc_mode == d->bc_astc_mode
#endif
    ) {
        for (uint32_t i = 0; i < nz; i++) {
            CopySlice a = copy_slice(s3, sly, sr[2], i), b = copy_slice(d3, dly, dr[2], i);
            VkImageCopy c = {.srcSubresource = {sa, slv, a.layer, 1}, .srcOffset = {sx0, sy0, a.z}, .dstSubresource = {da, dlv, b.layer, 1},
                             .dstOffset = {dx0, dy0, b.z}, .extent = {(uint32_t)sw, (uint32_t)sh, 1}};
            vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        }
        vk_mali_bar_on_nonfrag_prod(&g_mali_bar);
        return;
    }
    // scaled / converting copy: the game builds its depth pyramid this way (nearest), colour copies filter if asked
    bool depth = (sa | da) & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    if (depth && s->format != d->format) return;
    bool linear = (flags & 1) && !depth && !rt_kind(st_->format) && vk_format_filters_linear(s->format);
    dl_note("  blit %p lv%u/%u %ux%u (%d,%d %dx%d) -> %p lv%u/%u %ux%u (%d,%d %dx%d) %s", (void *)s->image, slv, s->levels, s->width,
            s->height, sx0, sy0, sw, sh, (void *)d->image, dlv, d->levels, d->width, d->height, dx0, dy0, dw, dh, linear ? "linear" : "nearest");
    for (uint32_t i = 0; i < nz; i++) {
        CopySlice a = copy_slice(s3, sly, sr[2], i), b = copy_slice(d3, dly, dr[2], i);
        VkImageBlit bl = {.srcSubresource = {depth ? (sa & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : sa) : sa, slv, a.layer, 1},
                          .srcOffsets = {{sx0, sy0, a.z}, {sx0 + sw, sy0 + sh, a.z + 1}},
                          .dstSubresource = {depth ? (da & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : da) : da, dlv, b.layer, 1},
                          .dstOffsets = {{dx0, dy0, b.z}, {dx0 + dw, dy0 + dh, b.z + 1}}};
        vkCmdBlitImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    }
    vk_mali_bar_on_nonfrag_prod(&g_mali_bar);
}

// ================================================================== present helpers (device.c)
static VkPipelineLayout present_layout;
static VkDescriptorSetLayout present_set_layout;

// fs: present.frag, present_a.frag (the texture's own alpha: debug pass dumps) or present_bicubic.frag (Scaling filter)
static VkPipeline present_pipeline_fs(VkFormat fmt, const char *fs) {
    static struct { VkFormat f; const char *fs; VkPipeline p; } cache[8];
    for (int i = 0; i < 8; i++) if (cache[i].p && cache[i].f == fmt && !strcmp(cache[i].fs, fs)) return cache[i].p;
    if (!present_layout) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &present_set_layout));
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT, 0, 32};
        VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &present_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &r};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &present_layout));
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vk_builtin_shader("present.vert"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = vk_builtin_shader(fs), .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = &cba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = present_layout};
    if (!g_vk.dyn_render) {  // (no dynamic rendering: against a compatible render pass, rpcompat.c)
        VkRenderPass crp = vk_rp_compat(1, &fmt, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, ms.rasterizationSamples);
        if (!crp) return VK_NULL_HANDLE;
        pi.pNext = ri.pNext, pi.renderPass = crp;
    }
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p) != VK_SUCCESS || !p) {
        LOG("[vk] present pipeline failed\n");
        return VK_NULL_HANDLE;
    }
    for (int i = 0; i < 8; i++) if (!cache[i].p) { cache[i].f = fmt; cache[i].fs = fs; cache[i].p = p; break; }
    return p;
}

// Scanout shows the bytes the game wrote: sRGB images are read through a UNORM view (no decode), like metal.m.
uint32_t vk_dump_depth_layer = ~0u;
static VkImageView raw_view(TexBackend *b) {
    if (vk_dump_depth_layer != ~0u && (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        static const VkComponentMapping id0 = {0};
        return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, b->format, 0, 1, vk_dump_depth_layer, 1, id0, VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    VkFormat f = b->format == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM
               : b->format == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : b->format;
    static const VkComponentMapping id = {0};
    return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, f, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

// ---- post passes (Video tab "Anti-aliasing" / "Upscaler"): SMAA 1x at the game image's size, then AMD FSR 1 (EASU
// upscale to the image's size in the window, RCAS sharpen) when it is smaller than its place in the window, as
// metal.m does with MetalFX. Each pass: a fullscreen triangle into an RGBA8 image (gamma-encoded, like the input);
// up to three inputs (bindings 0-2), sampled linear / clamp.
static VkPipelineLayout post_layout;
static VkDescriptorSetLayout post_set_layout;

static VkPipeline post_pipeline(const char *fs, VkFormat fmt) {
    static struct { const char *fs; VkFormat f; VkPipeline p; } cache[16];
    for (int i = 0; i < 16; i++) if (cache[i].p && cache[i].fs == fs && cache[i].f == fmt) return cache[i].p;
    if (!post_layout) {
        VkDescriptorSetLayoutBinding b[3];
        for (uint32_t i = 0; i < 3; i++)
            b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = b};
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &post_set_layout));
        VkPushConstantRange r = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &post_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &r};
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &post_layout));
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vk_builtin_shader("post.vert"), .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = vk_builtin_shader(fs), .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1,
                                              .pAttachments = &cba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = post_layout};
    if (!g_vk.dyn_render) {  // (no dynamic rendering: against a compatible render pass, rpcompat.c)
        VkRenderPass crp = vk_rp_compat(1, &fmt, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, ms.rasterizationSamples);
        if (!crp) return VK_NULL_HANDLE;
        pi.pNext = ri.pNext, pi.renderPass = crp;
    }
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &p) != VK_SUCCESS || !p) {
        LOG("[vk] post pipeline failed\n");
        return VK_NULL_HANDLE;
    }
    for (int i = 0; i < 16; i++) if (!cache[i].p) { cache[i].fs = fs; cache[i].f = fmt; cache[i].p = p; break; }
    return p;
}

// Post image `i` at w x h in format f (kept until the size or format changes). 0, 1: SMAA edges / weights, 2: SMAA
// output, 3, 4: FSR EASU / RCAS (or SGSR) of the presented image; 5, 6: the same of the 3D scene (scene_upscale).
enum { POST_IMAGES = 8 };  // (7: the Color pass)
static TexBackend *post_image(int i, uint32_t w, uint32_t h, VkFormat f) {
    static TexBackend img[POST_IMAGES];
    TexBackend *d = &img[i];
    if (d->image && (d->width != w || d->height != h || d->format != f)) {
        vk_views_forget(d);
        vk_defer_image(d->image, d->mem);
        d->image = VK_NULL_HANDLE;
        d->mem = VK_NULL_HANDLE;
    }
    if (!d->image) {
        // (the scene's EASU output, A2B10G10R10: compressed (UBWC) on Turnip, RCAS's texelFetch of it read 16x4 blocks
        // of zeros - black dashes in the grass, about one a frame on the Adreno 830; uncompressed with a mutable
        // format, as SGSR's single pass and an RGBA8 intermediate showed none either)
        bool plain = i == 5 && f == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                .flags = plain ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
                                .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

static VkImageView post_view(TexBackend *d) {
    static const VkComponentMapping id = {0};
    return vk_image_view(d, VK_IMAGE_VIEW_TYPE_2D, d->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

// SMAA's lookup textures (runtime/nvn/smaa_data.c): 0 = area (160 x 560 R8G8), 1 = search (64 x 16 R8), uploaded once.
static VkImageView smaa_lut(int i) {
    static TexBackend t[2];
    TexBackend *d = &t[i];
    if (!d->image) {
        extern const unsigned char *smaa_area_tex(void);
        extern const unsigned char *smaa_search_tex(void);
        uint32_t w = i ? 64 : 160, h = i ? 16 : 560, bpp = i ? 1 : 2;
        VkFormat f = i ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8_UNORM;
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                                .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        VkCommandBuffer cb = vk_cmd();
        vk_image_init_layout(cb, d->image, d->aspect);
        VkSpan s = vk_transient_copy(i ? smaa_search_tex() : smaa_area_tex(), (uint64_t)w * h * bpp, 16);
        VkBufferImageCopy c = {.bufferOffset = s.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyBufferToImage(cb, s.buf, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    return post_view(d);
}

// The draw of a post pass, inside a rendering: srcs (bindings 0..n-1) into w x h at (x, y).
static void post_draw(VkCommandBuffer cb, VkPipeline pipe, const VkImageView *srcs, int n, int32_t x, int32_t y, uint32_t w,
                      uint32_t h, const float pc[8]) {
    VkDescriptorSet ds = vk_alloc_set(post_set_layout);
    VkDescriptorImageInfo ii[3];
    VkWriteDescriptorSet wr[3];
    for (int i = 0; i < n; i++) {
        ii[i] = (VkDescriptorImageInfo){vk_default_sampler(true), srcs[i], VK_IMAGE_LAYOUT_GENERAL};
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = (uint32_t)i,
                                       .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = &ii[i]};
    }
    vkUpdateDescriptorSets(g_vk.dev, (uint32_t)n, wr, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {(float)x, (float)y, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{x, y}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdPushConstants(cb, post_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    ss_forget();  // (static-VI pipeline and another layout: draws re-bind state)
    vkCmdDraw(cb, 3, 1, 0, 0);
}

// One post pass (outside the window image's rendering): srcs (bindings 0..n-1) -> dst, fragment shader `fs`.
// clear: start from zero (SMAA's edge pass only writes edge pixels; its weights / output read them).
static void post_pass(VkCommandBuffer cb, const char *fs, const VkImageView *srcs, int n, TexBackend *dst, const float pc[8],
                      bool clear) {
    VkPipeline pipe = post_pipeline(fs, dst->format);  // (before the rendering begins: created inside it, the NVIDIA driver crashed)
    if (!pipe) return;
    vk_full_barrier(cb);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = post_view(dst),
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {dst->width, dst->height}},
                          .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    if (!vk_begin_rendering(cb, &ri, &dst->format, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT)) return;
    post_draw(cb, pipe, srcs, n, 0, 0, dst->width, dst->height, pc);
    vk_end_rendering(cb);
}

// The Scaling filter this frame: the setting's (Settings > Video), or bilinear in turns with LARECOMP_AB=<frames>:sfilter
// (an A/B of the filter's cost in one run: post_process and vk_present_draw ask in the same frame).
static int scale_filter_now(void) { return AB("sfilter") == 1 ? SCALE_FILTER_BILINEAR : g_settings.scale_filter; }

// The view the present samples: the game image, or its anti-aliased / upscaled / color-graded version. ow x oh: the
// whole image's size in the window (its crop is drawn into the viewport). *iw x *ih: the returned view's image size.
static VkImageView post_process(VkCommandBuffer cb, TexBackend *b, double ow_d, double oh_d, uint32_t *iw_out, uint32_t *ih_out) {
    VkImageView v = raw_view(b);
    *iw_out = b->width, *ih_out = b->height;
    bool smaa = g_settings.antialias == AA_SMAA, fxaa = g_settings.antialias == AA_FXAA;
    uint32_t ow = (uint32_t)lround(ow_d), oh = (uint32_t)lround(oh_d);
    if (ow > 16384) ow = 16384;
    if (oh > 16384) oh = 16384;
    bool upscale = ow > b->width + 1 || oh > b->height + 1;  // (an upscale only)
    // The final image (scene already upscaled, and the HUD) below the window - Output resolution 1080p / Auto on a
    // 1440-line screen: the present's own sampling (Video > Scaling filter, vk_present_draw), whichever upscaler is
    // chosen. FSR 1's two passes ran here again over the whole window (~3 ms of the Adreno 830's frame at 3200x1440),
    // and SGSR 1's one took 1.9 ms against bilinear's 0.14, with no difference to see in the HUD or the scene at a
    // scale of 1.33 (POCO F7 Ultra, 2026-10-26): the scene had its own upscale already. Scaling filter "AMD FSR 1" runs
    // FSR 1 here, by choice. LARECOMP_PRESENT_UPSCALE (over the setting, A/B): =sgsr: SGSR 1, =setting: the Upscaler's
    // - both only with the Upscaler on FSR 1 / SGSR 1 -, anything else: none.
    static int pmode = -1;
    if (pmode < 0) {
        const char *e = getenv("LARECOMP_PRESENT_UPSCALE");
        pmode = !e ? 98 : !strcmp(e, "sgsr") ? UPSCALE_SGSR1 : !strcmp(e, "setting") ? 99 : UPSCALE_BILINEAR;
    }
    int up = pmode == 98 ? (scale_filter_now() == SCALE_FILTER_FSR1 ? UPSCALE_FSR1 : UPSCALE_BILINEAR)
           : pmode == 99 ? g_settings.upscaler : pmode;
    bool fsr = upscale && (up == UPSCALE_FSR1 || up == UPSCALE_SGSR1) &&
               (pmode == 98 || g_settings.upscaler == UPSCALE_FSR1 || g_settings.upscaler == UPSCALE_SGSR1);
    if (fsr) *iw_out = ow, *ih_out = oh;  // (Video > Color after it keeps that size)
    bool color = g_settings.color_saturation != 1.0f || g_settings.color_contrast != 1.0f || g_settings.color_brightness != 1.0f;
    if (!smaa && !fxaa && !fsr && !color) return v;
    gp_mark(cb, "present: %s%s%s %ux%u -> %ux%u", smaa ? "smaa " : fxaa ? "fxaa " : "", !fsr ? "" : up == UPSCALE_SGSR1 ? "sgsr1" : "easu+rcas", color ? " color" : "",
            b->width, b->height, ow, oh);
    if (smaa) {  // SMAA 1x: luma edges -> blending weights -> neighbourhood blending
        float w = (float)b->width, h = (float)b->height;
        float m[8] = {1.0f / w, 1.0f / h, w, h};
        TexBackend *edges = post_image(0, b->width, b->height, VK_FORMAT_R8G8B8A8_UNORM), *weights = post_image(1, b->width, b->height, VK_FORMAT_R8G8B8A8_UNORM);
        TexBackend *out = post_image(2, b->width, b->height, VK_FORMAT_R8G8B8A8_UNORM);
        VkImageView in[3] = {v};
        post_pass(cb, "smaa_edge.frag", in, 1, edges, m, true);
        VkImageView wi[3] = {post_view(edges), smaa_lut(0), smaa_lut(1)};
        post_pass(cb, "smaa_weight.frag", wi, 3, weights, m, true);
        VkImageView bi[3] = {v, post_view(weights)};
        post_pass(cb, "smaa_blend.frag", bi, 2, out, m, false);
        v = post_view(out);
    } else if (fxaa) {  // FXAA (shaders.c fxaa.frag): one pass
        float w = (float)b->width, h = (float)b->height;
        float m[8] = {1.0f / w, 1.0f / h, w, h, 1, 1, 0, 0};
        TexBackend *out = post_image(2, b->width, b->height, VK_FORMAT_R8G8B8A8_UNORM);
        VkImageView in[3] = {v};
        post_pass(cb, "fxaa.frag", in, 1, out, m, false);
        v = post_view(out);
    }
    if (fsr) gp_mark(cb, "present: upscale");  // ([gpuprof]: the AA pass's own row above, the upscale's here)
    if (fsr && up == UPSCALE_SGSR1) {
        float iw = (float)b->width, ih = (float)b->height;
        TexBackend *o = post_image(3, ow, oh, VK_FORMAT_R8G8B8A8_UNORM);
        float ps[8] = {1.0f / iw, 1.0f / ih, iw, ih, (float)ow, (float)oh};
        VkImageView si[3] = {v};
        post_pass(cb, "sgsr1.frag", si, 1, o, ps, false);
        v = post_view(o);
    } else if (fsr) {
        float iw = (float)b->width, ih = (float)b->height;
        TexBackend *e = post_image(3, ow, oh, VK_FORMAT_R8G8B8A8_UNORM), *r = post_image(4, ow, oh, VK_FORMAT_R8G8B8A8_UNORM);
        float pe[8] = {iw / ow, ih / oh, 0.5f * iw / ow - 0.5f, 0.5f * ih / oh - 0.5f, iw, ih};
        VkImageView ei[3] = {v};
        post_pass(cb, "easu.frag", ei, 1, e, pe, false);
        float pr[8] = {exp2f(-0.2f), 0, 0, 0, (float)ow, (float)oh};  // (sharpness 0.2 stops: AMD's default)
        VkImageView ri_[3] = {post_view(e)};
        post_pass(cb, "rcas.frag", ri_, 1, r, pr, false);
        v = post_view(r);
    }
    if (color) {  // Video > Color: the last pass, at the size of the image it gets (b's, or the upscaled ow x oh)
        uint32_t cw = fsr ? ow : b->width, ch = fsr ? oh : b->height;
        TexBackend *o = post_image(7, cw, ch, VK_FORMAT_R8G8B8A8_UNORM);
        float pc[8] = {g_settings.color_saturation, g_settings.color_contrast, 1.0f / g_settings.color_brightness};
        VkImageView ci_[3] = {v};
        gp_mark(cb, "present: color");
        post_pass(cb, "color.frag", ci_, 1, o, pc, false);
        v = post_view(o);
    }
    vk_full_barrier(cb);
    gp_mark(cb, "present: the final image drawn to the window");  // ([gpuprof]: apart from the AA / upscale passes)
    {
        static uint32_t piw, pih, pow_, poh;
        static int psm = -1, pfs = -1;
        if (b->width != piw || b->height != pih || ow != pow_ || oh != poh || g_settings.antialias != psm || fsr != pfs)
            LOG("[post] %ux%u%s%s -> %ux%u\n", b->width, b->height, smaa ? " smaa" : fxaa ? " fxaa" : "",
                !fsr ? "" : up == UPSCALE_SGSR1 ? " sgsr1" : " fsr1", ow, oh);
        piw = b->width; pih = b->height; pow_ = ow; poh = oh; psm = g_settings.antialias; pfs = fsr;
    }
    return v;
}

// ---- the upscaler at the scene -> final image composite (Video > Upscaler: AMD FSR 1, Snapdragon GSR 1; SavageWind-
// Recomp's). The 3D scene's targets are at the internal resolution (textures.c RS_SCENE), the final image at the
// screen's (RS_OUT), and the game's composite draw would scale the scene up bilinearly. Before that draw, EASU + RCAS
// (or SGSR 1) bring the scene to its size in the final image, in the scene's own format (10-bit: no banding); the draw
// then samples that at 1:1 (texture_info). LARECOMP_SCENE_UPSCALE=0: the game's own bilinear composite (A/B).
static void scene_upscale(Prog *pr, CmdRec *r) {
    scene_up.t = NULL;
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_SCENE_UPSCALE") ? atoi(getenv("LARECOMP_SCENE_UPSCALE")) : 1;
    int mode = g_settings.upscaler;
    extern int vk_ab(const char *what);
    if (AB("sgsr") == 1) mode = UPSCALE_SGSR1;
    const bool cubic = mode == UPSCALE_BICUBIC || mode == UPSCALE_BICUBIC_SHARP;
    bool capture = vk_nfg_on();  // (S2NFG takes the scene's depth here: the scene is drawn, the HUD not yet)
    bool up = on && (mode == UPSCALE_FSR1 || mode == UPSCALE_SGSR1 || mode == UPSCALE_S2NSR || cubic);
    if (!up && !capture) return;
    NvnTexture *rt = st.rt.ncolor ? st.rt.color[0] : NULL;
    if (!rt || r->x[2] > 6 || !pr->fi->ntex || vk_texture_scale_group(rt) != RS_OUT) return;
    const float *vp = st.viewport[0];
    if (vp[2] < rt->width * 0.5f || vp[3] < rt->height * 0.5f) return;  // (a composite fills most of the image)
    float osx, osy;
    renderer_texture_scale(rt, &osx, &osy);
    uint32_t ow = (uint32_t)lroundf(vp[2] * osx), oh = (uint32_t)lroundf(vp[3] * osy);
    if (ow > 16384) ow = 16384;
    if (oh > 16384) oh = 16384;
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {
        NvnTexture *t = shader_texture_object(1, &pr->fi->tex[i]);
        // the scene: a full-size scene target (not one of its reduced steps: bloom, blur)
        if (!t || t->target != 1 || vk_texture_scale_group(t) != RS_SCENE || t->width * 2 < vp[2] || t->height * 2 < vp[3]) continue;
        TexBackend *b = vk_tex(t, false);
        if (!b->image || b->layers != 1 || b->samples != 1 || b->depth != 1 || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) continue;
        if (capture && vk_nfg_capture()) nfg_composite = 1;
        if (!up) return;
        if (ow <= b->width + 1 && oh <= b->height + 1) return;  // (at its size in the final image already)
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, b->format, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) continue;
        vk_end_pass();
        VkCommandBuffer cb = vk_cmd();
        float iw = (float)b->width, ih = (float)b->height;
        static const VkComponentMapping id = {0};
        VkImageView in[3] = {vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, b->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT)};
        TexBackend *o = NULL;
        if (mode == UPSCALE_S2NSR && !(o = vk_nsr_upscale(b, ow, oh))) mode = UPSCALE_SGSR1;  // (being built, or no NPU: SGSR 1)
        const char *name = mode == UPSCALE_S2NSR ? "s2nsr" : mode == UPSCALE_SGSR1 ? "sgsr1" : mode == UPSCALE_BICUBIC ? "bicubic" : cubic ? "bicubic + rcas" : "fsr1";
        if (o) goto done;
        o = post_image(6, ow, oh, b->format);
        gp_mark(cb, "scene upscale %ux%u -> %ux%u: %s", b->width, b->height, ow, oh, name);
        if (mode == UPSCALE_SGSR1) {
            float ps[8] = {1.0f / iw, 1.0f / ih, iw, ih, (float)ow, (float)oh};
            post_pass(cb, "sgsr1.frag", in, 1, o, ps, false);
        } else if (mode == UPSCALE_BICUBIC) {
            float ps[8] = {1.0f / ow, 1.0f / oh};
            post_pass(cb, "scene_bicubic.frag", in, 1, o, ps, false);
        } else {
            TexBackend *e = post_image(5, ow, oh, b->format);
            float pe[8] = {iw / ow, ih / oh, 0.5f * iw / ow - 0.5f, 0.5f * ih / oh - 0.5f, iw, ih};
            float pc[8] = {1.0f / ow, 1.0f / oh};
            post_pass(cb, cubic ? "scene_bicubic.frag" : "easu.frag", in, 1, e, cubic ? pc : pe, false);
            gp_mark(cb, "scene upscale: rcas");
            float pr_[8] = {exp2f(-0.2f), 0, 0, 0, (float)ow, (float)oh};  // (sharpness 0.2 stops: AMD's default)
            VkImageView ri[3] = {post_view(e)};
            post_pass(cb, "rcas.frag", ri, 1, o, pr_, false);
        }
        vk_full_barrier(cb);
    done:
        scene_up.t = t;
        scene_up.img = o;
        scene_up.view = post_view(o);
        scene_up.sx = (float)ow / (float)t->width;
        scene_up.sy = (float)oh / (float)t->height;
        static uint32_t lw, lh, low, loh;
        static int lmode = -1;
        if (b->width != lw || b->height != lh || ow != low || oh != loh || mode != lmode)
            LOG("[post] scene %ux%u -> %s %ux%u (format %d)\n", b->width, b->height, name,
                ow, oh, b->format);
        lw = b->width; lh = b->height; low = ow; loh = oh; lmode = mode;
        return;
    }
}

// Settings > Video > "Scaling filter" (g_settings.scale_filter) acts here, the one place the final image (3D scene and
// HUD) is resized to the window, and only when the image is smaller than its place: Output resolution below the
// screen's lines. Bilinear: the linear sampler, as the present always was; Nearest neighbor: the nearest sampler;
// Bicubic: present_bicubic.frag (shaders.c); AMD FSR 1: post_process's EASU + RCAS to the image's size in the window,
// then drawn 1:1. Drawn 1:1 (Output resolution Screen, FSR 1 done): bilinear, whatever is chosen. Not the 3D scene's
// upscale into the final image (Upscaler: scene_upscale) nor the anti-aliasing / color (post_process), which come before.
static int g_present_scaled = -1;  // (-1: no game image presented yet - the start screen's Settings)
// menu.mm: the last present scaled the final image up, or nothing presented yet (the row stays usable before playing)
bool vk_present_scaled(void) { return g_present_scaled != 0; }

// FXAA straight into the window image: its pass (post_process) and the draw of its result in one, when that draw would
// only copy it - every texel of the game image to a pixel of its own at (vx, vy), and no other pass after it.
static bool fxaa_to_window(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8], bool covered) {
    extern void vk_frame_open(bool covered);
    const bool color = g_settings.color_saturation != 1.0f || g_settings.color_contrast != 1.0f || g_settings.color_brightness != 1.0f;
    const float w = (float)b->width, h = (float)b->height;
    if (g_settings.antialias != AA_FXAA || color || vw != w || vh != h || vx < 0 || vy < 0 || vx != floorf(vx) || vy != floorf(vy) ||
        pv[1] || pv[4] || pv[5] || pv[6] != 1 || pv[7] != 1) return false;
    VkPipeline p = post_pipeline("fxaa.frag", g_vk.sc_format);
    if (!p) return false;
    gp_mark(cb, "present: fxaa %ux%u, into the window", b->width, b->height);
    static uint32_t lw, lh;
    if (b->width != lw || b->height != lh) LOG("[post] %ux%u fxaa, into the window\n", b->width, b->height);
    lw = b->width, lh = b->height;
    vk_full_barrier(cb);
    vk_frame_open(covered);
    if (!vk_rendering_active()) return true;
    const bool flip = pv[0] > 0.5f;  // (window pixel -> texel: present.vert's lower-left origin)
    const float m[8] = {1.0f / w, 1.0f / h, w, h, 1, flip ? -1.0f : 1.0f, -vx, flip ? h + vy : -vy};
    VkImageView in[1] = {raw_view(b)};
    post_draw(cb, p, in, 1, (int32_t)vx, (int32_t)vy, b->width, b->height, m);
    VkViewport full = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    vkCmdSetViewport(cb, 0, 1, &full);
    vkCmdSetScissor(cb, 0, 1, &sc);
    return true;
}

// The game image into (vx, vy, vw, vh) of the window image acquired, its post passes first. The rendering into the window
// image is begun here (device.c vk_frame_open) and left open, for the menus.
void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8]) {
    extern void vk_frame_open(bool covered);
    if (!b || !b->image || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) { vk_frame_open(false); return; }
    const bool covered = vx <= 0 && vy <= 0 && vx + vw >= (float)g_vk.sc_extent.width && vy + vh >= (float)g_vk.sc_extent.height;
    if (fxaa_to_window(cb, b, vx, vy, vw, vh, pv, covered)) { g_present_scaled = false; return; }
    double ow = pv[6] > 0 ? vw / pv[6] : vw, oh = pv[7] > 0 ? vh / pv[7] : vh;  // (the whole image's size in the window)
    uint32_t iw, ih;
    VkImageView src = post_process(cb, b, ow, oh, &iw, &ih);
    g_present_scaled = ow > b->width + 1 || oh > b->height + 1;
    int filter = ow > iw + 1 || oh > ih + 1 ? scale_filter_now() : SCALE_FILTER_BILINEAR;
    if (filter == SCALE_FILTER_FSR1) filter = SCALE_FILTER_BILINEAR;  // (LARECOMP_PRESENT_UPSCALE=none: not run)
    VkPipeline p = filter == SCALE_FILTER_BICUBIC ? present_pipeline_fs(g_vk.sc_format, "present_bicubic.frag") : VK_NULL_HANDLE;
    if (!p) {  // (the bicubic pipeline failed: bilinear)
        if (filter == SCALE_FILTER_BICUBIC) filter = SCALE_FILTER_BILINEAR;
        p = present_pipeline_fs(g_vk.sc_format, "present.frag");
    }
    {
        static int last = -1;
        int now = filter * 2 + (iw != b->width);
        if (now != last)
            LOG("[present] %ux%u -> %.0fx%.0f: %s\n", iw, ih, ow, oh, filter == SCALE_FILTER_NEAREST ? "nearest"
                : filter == SCALE_FILTER_BICUBIC ? "bicubic" : iw != b->width ? "fsr1 done, bilinear 1:1" : "bilinear");
        last = now;
    }
    vk_frame_open(p && covered);
    if (!p || !vk_rendering_active()) return;
    VkDescriptorSet ds = vk_alloc_set(present_set_layout);
    VkDescriptorImageInfo ii = {vk_default_sampler(filter != SCALE_FILTER_NEAREST), src, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {vx, vy, vw, vh, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdPushConstants(cb, present_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pv);
    ss_forget();  // (static-VI pipeline and another layout: draws re-bind state)
    vkCmdDraw(cb, 3, 1, 0, 0);
    VkViewport full = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &full);
}

// Pre-rotation (device.c vk_frame_end): the landscape window image src into the portrait window image whose rendering
// is begun, turned a quarter (mode 1 / 2, present.vert), texel for texel.
void vk_present_rotate(VkCommandBuffer cb, VkImageView src, int mode) {
    VkPipeline p = present_pipeline_fs(g_vk.sc_format, "present.frag");
    if (!p) return;
    VkDescriptorSet ds = vk_alloc_set(present_set_layout);
    VkDescriptorImageInfo ii = {vk_default_sampler(false), src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &ds, 0, NULL);
    float pv[8] = {0, (float)mode, 0, 0, 0, 0, 1, 1};
    vkCmdPushConstants(cb, present_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pv);
    ss_forget();
    vkCmdDraw(cb, 3, 1, 0, 0);
}

// Screenshot of a game texture (presented crop applied to build/frame_* shots), via the present shader into RGBA8.
// (debug frame, LARECOMP_DEBUG_RAW_PASSES=1) a color target's texels as they are, level 0 / layer 0: <path>.raw, its
// Vulkan format and size in the log - the PNGs clip HDR values at 1
static void save_texture_raw(TexBackend *b, const char *path) {
    uint32_t bpp = 0;
    switch (b->format) {
    case VK_FORMAT_R16G16B16A16_SFLOAT: bpp = 8; break;
    case VK_FORMAT_R32G32B32A32_SFLOAT: bpp = 16; break;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: bpp = 4; break;
    case VK_FORMAT_R16_SFLOAT: bpp = 2; break;
    default: return;
    }
    if (!(b->aspect & VK_IMAGE_ASPECT_COLOR_BIT) || b->samples > 1) return;
#ifdef __ANDROID__
    vk_mali_rp_flush_clears_for(b->image);
#endif
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    uint64_t size = (uint64_t)b->width * b->height * bpp;
    VkSpan out = vk_readback(size);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                           .imageExtent = {b->width, b->height, 1}};
    vkCmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    vk_readback_ready(size);
    char rp[300];
    snprintf(rp, sizeof rp, "%s.raw", path);
    FILE *f = fopen(rp, "wb");
    if (f) { fwrite(out.ptr, 1, size, f); fclose(f); }
    LOG("[vk] raw %s: %ux%u vkformat %d\n", rp, b->width, b->height, (int)b->format);
}

void renderer_save_texture_tex(TexBackend *b, const char *path) {
    extern uint32_t vk_dump_depth_layer;
    if (!b || !b->image || ((b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT) && vk_dump_depth_layer == ~0u)) return;
    extern const float *vk_shot_crop(void);
    float crop[4] = {0, 0, 1, 1};
    if (strstr(path, "frame_")) memcpy(crop, vk_shot_crop(), sizeof crop);
    uint32_t w = (uint32_t)(b->width * crop[2]), h = (uint32_t)(b->height * crop[3]);
    if (!w || !h) return;
#ifdef __ANDROID__
    vk_mali_rp_flush_clears_for(b->image);
#endif
    vk_end_pass();
    VkImage img;
    VmaAllocation mem;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &img, &mem, NULL));
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    vk_image_init_layout(cb, img, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView tv;
    VK_CHECK(vkCreateImageView(g_vk.dev, &vci, NULL, &tv));
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = tv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    const VkFormat rgba8 = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipeline p = present_pipeline_fs(VK_FORMAT_R8G8B8A8_UNORM, strstr(path, "pass_") ? "present_a.frag" : "present.frag");
    if (p && vk_begin_rendering(cb, &ri, &rgba8, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT)) {
        VkDescriptorSet ds = vk_alloc_set(present_set_layout);
        VkDescriptorImageInfo ii = {vk_default_sampler(true), raw_view(b), VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &ds, 0, NULL);
        VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
        VkRect2D sc = {{0, 0}, {w, h}};
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);
        float pv[8] = {renderer_origin_lower_left() && !strstr(path, "window") ? 1.0f : 0.0f, 0, 0, 0, crop[0], crop[1], crop[2], crop[3]};
        vkCmdPushConstants(cb, present_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pv);
        ss_forget();  // (static-VI pipeline and another layout: draws re-bind state)
        vkCmdDraw(cb, 3, 1, 0, 0);
        vk_end_rendering(cb);
    }
    vk_full_barrier(cb);
    VkSpan out = vk_readback((uint64_t)w * h * 4);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    vk_readback_ready((uint64_t)w * h * 4);
    vk_save_png(path, out.ptr, w, h);
    vk_rp_forget_view(tv);
    vkDestroyImageView(g_vk.dev, tv, NULL);
    vmaDestroyImage(g_vk.vma, img, mem);
}

// ================================================================== executor (renderer.m exec_list)
// LARECOMP_VK_SPLIT_US=<us> (Android, async; 3000 outside Qualcomm's driver): a pass translating that long without a submission is
// ended and submitted after a draw, so the GPU starts on it while the rest is translated (the next draw reopens it,
// loading its targets). BOTW's G-buffer is one pass of ~3250 draws, ~10 ms of translation the GPU waited for.
// LARECOMP_AB=<frames>:<switch> (a measurement): the switch alternates every <frames> presented frames - on (1) in
// the odd stretches - so both sides run in the same heat (back-to-back runs on a warm phone differed by more than the
// change); LARECOMP_LOG_PACE tags each frame "ab 0/1". Switches: split (no long-pass split), ubo (constant buffers
// read in place), sgsr (Snapdragon GSR 1 for the scene instead of the setting's upscaler), nobarrier (no barrier at
// the start of a pass: unsafe, what they cost), copy (feedback copies instead of in-place reads), chunk (submissions
// every 0.5 ms of translation instead of LARECOMP_VK_CHUNK_US). -1: not under test.
int vk_ab(const char *what) {
    int n = ab_n;
    static char w[32];
    if (n < 0) {
        const char *e = getenv("LARECOMP_AB"), *c = e ? strchr(e, ':') : NULL;
        n = e ? atoi(e) : 0;
        snprintf(w, sizeof w, "%s", c ? c + 1 : "");
        ab_n = n > 0 ? n : 0;
    }
    if (n <= 0 || (what && strcmp(what, w))) return -1;
    return (int)((renderer_present_count() / (uint64_t)n) & 1);
}

static void split_long_pass(void) {
#ifdef __ANDROID__
    static long split = -1;
    static int split_explicit = -1;
    if (split < 0) {  // (3 ms by default; not on Qualcomm's driver, as LARECOMP_VK_CHUNK_US)
        extern bool vk_driver_is_qualcomm(void);
        const char *e = getenv("LARECOMP_VK_SPLIT_US");
        split_explicit = (e && *e) ? 1 : 0;
        split = e ? atol(e) : vk_driver_is_qualcomm() ? 0 : 3000;
    }
    extern bool vk_async_on(void);
    if (g_vk.mali_rp_merge_opt && !split_explicit) {
        if (in_pass && vk_mali_should_split_pass(true, false, g_mali_pass_draws, false) &&
            AB("split") != 1 && vk_async_on() && !no_chunks_now())
            renderer_submit();
        return;
    }
    static unsigned n;  // (the clock every 32 draws: a clock read per draw showed up in the profile)
    if (split <= 0 || !in_pass || (++n & 31) || AB("split") == 1 || !vk_async_on() || !last_submit_ns)
        return;
    const uint64_t elapsed = SDL_GetTicksNS() - last_submit_ns;
    const uint64_t split_ns = (uint64_t)split * 1000;
    if (elapsed <= split_ns || no_chunks_now()) return;
    // A time-driven submit stores and reloads a tiler's attachments. Give a depth+MRT pass one more interval
    // to reach its own boundary, retaining the normal deadline for same-attachment feedback.
    if (mali_tile_split && mali_mrt_pass && !mali_pass_feedback && elapsed < 2 * split_ns) {
        atomic_fetch_add_explicit(&mali_tiles.deferrals, 1, memory_order_relaxed);
        return;
    }
    if (mali_tile_stats) {
        atomic_fetch_add_explicit(&mali_tiles.timed_splits, 1, memory_order_relaxed);
        if (mali_mrt_pass) atomic_fetch_add_explicit(&mali_tiles.mrt_splits, 1, memory_order_relaxed);
    }
    submit_profiled_split(GP_LONG_PASS);
#endif
}

static void exec_list(uint64_t handle, int depth) {
#ifdef __ANDROID__
    if (g_vk.mali_rp_store_opt || g_vk.classic_roaa || g_vk.mali_narrow_barriers) g_exec_depth = depth;
#endif
    uint64_t p = handle;
    for (int guard = 0; guard < 10000000; guard++) {
        CmdRec *r = (CmdRec *)(uintptr_t)p;
        void *x = r->extra;
        g_cur_rec = r;
        if (nlclear && r->op != CMD_CLEAR_COLOR && r->op != CMD_CLEAR_DEPTH_STENCIL) nlclear = 0;  // (begin_pass's, used up)
        if (r->op < CMD_COUNT) op_counts[r->op]++;
        if ((dchain || dchain_after) && r->op != CMD_DISPATCH && !dchain_keeps(r->op)) {  // (the dispatches' run ends)
            dchain = false;
            if (dchain_after) vk_full_barrier(vk_cmd());
            dchain_after = false;
        }
        switch (r->op) {
        case CMD_END:
#ifdef __ANDROID__
            if (g_vk.mali_rp_store_opt || g_vk.classic_roaa || g_vk.mali_narrow_barriers) g_exec_depth = depth > 0 ? depth - 1 : 0;
#endif
            return;
        case CMD_JUMP: p = r->x[0]; continue;
        case CMD_CALL: {
            const uint64_t *h = x;
            for (uint64_t i = 0; i < r->x[0] && depth < 8; i++) exec_list(h[i], depth + 1);
#ifdef __ANDROID__
            if (g_vk.mali_rp_store_opt || g_vk.classic_roaa || g_vk.mali_narrow_barriers) g_exec_depth = depth;
#endif
            break;
        }
        case CMD_BIND_PROGRAM: st.program = (NvnProgram *)(uintptr_t)r->x[0]; break;
        case CMD_BIND_BLEND: { uint8_t *b = x; pipeline_dirty |= memcmp(st.blend[b[0] & 7], b, 8) != 0; memcpy(st.blend[b[0] & 7], b, 8); break; }
        case CMD_BIND_CHANNEL_MASK: pipeline_dirty |= memcmp(&st.channel_mask, x, 4) != 0; memcpy(&st.channel_mask, x, 4); break;
        case CMD_BIND_COLOR: pipeline_dirty |= memcmp(st.color_state, x, 4) != 0; memcpy(st.color_state, x, 4); break;
        case CMD_BIND_DEPTH_STENCIL: memcpy(st.ds, x, 8); break;
        case CMD_BIND_MULTISAMPLE: pipeline_dirty |= st.ms[0xC] != ((uint8_t *)x)[0xC]; memcpy(st.ms, x, 0x18); break;
        case CMD_BIND_POLYGON: pipeline_dirty |= st.poly[2] != ((uint8_t *)x)[2]; memcpy(st.poly, x, 4); break;
        case CMD_BIND_VERTEX_ATTRIB: {
            int n = (int)r->x[0] > 16 ? 16 : (int)r->x[0];
            bool chg = n != st.nattrib || memcmp(st.attrib, x, n * 4) != 0;
            if (chg) vi_gen++;
            if (!g_vk.dyn_vi) pipeline_dirty |= chg;
            st.nattrib = n;
            memcpy(st.attrib, x, n * 4);
            break;
        }
        case CMD_BIND_VERTEX_STREAM: {
            int n = (int)r->x[0] > 16 ? 16 : (int)r->x[0];
            bool chg = n != st.nstream || memcmp(st.stream, x, n * 8) != 0;
            if (chg) vi_gen++;
            if (!g_vk.dyn_vi) pipeline_dirty |= chg;
            st.nstream = n;
            memcpy(st.stream, x, n * 8);
            break;
        }
        case CMD_BIND_VERTEX_BUFFERS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(&st.vbuf[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_UNIFORM_BUFFERS:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 18 && r->x[0] < 6; i++)
                memcpy(&st.ubuf[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_STORAGE_BUFFERS:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 16 && r->x[0] < 6; i++)
                memcpy(&st.sbuf[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_BIND_TEXTURES:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 32 && r->x[0] < 6; i++)
                memcpy(&st.tex[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_BIND_TEXTURES_DEFERRED:  // (stage, first, count, handles): the handles as they are now
            if (r->x[3] >= GUEST_LO && r->x[3] + r->x[2] * 8 <= GUEST_HI)
                for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 32 && r->x[0] < 6; i++)
                    memcpy(&st.tex[r->x[0]][r->x[1] + i], (const uint8_t *)(uintptr_t)r->x[3] + i * 8, 8);
            break;
        case CMD_BIND_IMAGES:
            for (uint64_t i = 0; i < r->x[2] && r->x[1] + i < 8 && r->x[0] < 6; i++)
                memcpy(&st.img[r->x[0]][r->x[1] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_SET_TEXTURE_POOL: st.tpool = (NvnDescPool *)(uintptr_t)r->x[0]; break;
        case CMD_SET_SAMPLER_POOL: st.spool = (NvnDescPool *)(uintptr_t)r->x[0]; break;
        case CMD_SET_RENDER_TARGETS: {
            const struct { uint64_t tex[8]; NvnTextureView views[8]; uint8_t has_view[8]; uint64_t depth;
                           NvnTextureView dview; uint8_t has_dview; } *rt = x;
            RtState prev = st.rt;  // the same targets again: keep the pass (a restart = full barrier + reload)
            memset(&st.rt, 0, sizeof st.rt);
            st.rt.ncolor = (int)r->x[0] > 8 ? 8 : (int)r->x[0];
            for (int i = 0; i < st.rt.ncolor; i++) {
                st.rt.color[i] = (NvnTexture *)(uintptr_t)rt->tex[i];
                st.rt.cview[i] = rt->views[i];
                st.rt.has_cview[i] = rt->has_view[i];
            }
            st.rt.depth = (NvnTexture *)(uintptr_t)rt->depth;
            st.rt.dview = rt->dview;
            st.rt.has_dview = rt->has_dview;
            static int always = -1;
            if (always < 0) always = getenv("LARECOMP_VK_PASS_RESTART") != NULL;
            if (always || memcmp(&prev, &st.rt, sizeof prev)) {
                if (in_pass && !st.rt_dirty) prof_dirty[3]++;
                st.rt_dirty = true;
                snapshots_flush_fb_dirty("rt-change");
            }
            break;
        }
        case CMD_SET_VIEWPORTS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.viewport[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_SET_SCISSORS:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.scissor[r->x[0] + i], (uint8_t *)x + i * 16, 16);
            break;
        case CMD_SET_DEPTH_RANGES:
            for (uint64_t i = 0; i < r->x[1] && r->x[0] + i < 16; i++) memcpy(st.depth_range[r->x[0] + i], (uint8_t *)x + i * 8, 8);
            break;
        case CMD_SET_BLEND_COLOR: memcpy(st.blend_color, x, 16); break;
        case CMD_SET_STENCIL: {
            int face = (int)r->x[0];
            for (int f = 0; f < 2; f++) {
                if (!(face & (1 << f))) continue;
                if (r->x[6] == 0) st.stencil_ref[f] = (uint32_t)r->x[1];
                else if (r->x[6] == 1) st.stencil_mask[f] = (uint32_t)r->x[1];
                else st.stencil_vmask[f] = (uint32_t)r->x[1];
            }
            break;
        }
        case CMD_SET_LINE_WIDTH:  // (not applied: lines are drawn 1 px wide. LARECOMP_LOG_LINES=1: the game's widths, #609)
        case CMD_SET_POINT_SIZE: {
            static int lg = -1;
            if (lg < 0) lg = getenv("LARECOMP_LOG_LINES") != NULL;
            if (lg) LOG("[lines] %s %.3f\n", r->op == CMD_SET_LINE_WIDTH ? "line width" : "point size", r->f[0]);
            break;
        }
        case CMD_SET_POLYGON_OFFSET: memcpy(st.poly_offset, r->f, sizeof st.poly_offset); break;
        case CMD_SET_PRIMITIVE_RESTART: st.prim_restart = r->x[0] != 0; st.restart_index = (uint32_t)r->x[1]; break;
        case CMD_SET_DEPTH_CLAMP: pipeline_dirty |= st.depth_clamp != (r->x[0] != 0); st.depth_clamp = r->x[0] != 0; break;
        case CMD_SET_COPY_STRIDES: st.copy_row_stride = r->x[0]; st.copy_image_stride = r->x[1]; break;
        case CMD_CLEAR_COLOR: {
            snap_reason = "clear-color"; snapshots_invalidate(NULL);
            int index = (int)r->x[0];
            static long clears_from = -1;  // (LARECOMP_LOG_CLEARS=<from frame>)
            if (clears_from < 0) clears_from = getenv("LARECOMP_LOG_CLEARS") ? atol(getenv("LARECOMP_LOG_CLEARS")) : 0x7fffffffL;
            if ((long)renderer_present_count() >= clears_from && index < st.rt.ncolor && st.rt.color[index]) {
                const float *c = x;
                LOG("[cclear] frame %llu idx %d %ux%u f%#x @%llx mask %#x color %.3f %.3f %.3f %.3f\n",
                    (unsigned long long)renderer_present_count(), index, st.rt.color[index]->width, st.rt.color[index]->height,
                    st.rt.color[index]->format, (unsigned long long)st.rt.color[index]->addr, (uint32_t)r->x[2], c[0], c[1], c[2], c[3]);
            }
            if (ct_on() && index < st.rt.ncolor && st.rt.color[index])
                LOG("[ct] clear-color %p mask %#x sc %d %d %d %d\n", (void *)st.rt.color[index], (uint32_t)r->x[2], st.scissor[0][0], st.scissor[0][1],
                    st.scissor[0][2], st.scissor[0][3]);
            if (index < st.rt.ncolor && st.rt.color[index]) alias_before_write(st.rt.color[index], 0, "clear");
            if (index < st.rt.ncolor && st.rt.color[index]) {
            }
            if (index < st.rt.ncolor && st.rt.color[index]) {
#ifdef __ANDROID__
                if (mali_try_defer_rt_clear(index, x, (uint32_t)r->x[2], false, 0.0f, false, 0, 0)) break;
                if (st.rt.color[index]->backend) vk_mali_rp_flush_clears_for(((TexBackend *)st.rt.color[index]->backend)->image);
#endif
                clear(index, (int)r->x[5], x, (uint32_t)r->x[2], false, 0, false, 0, 0);
            }
            break;
        }
        case CMD_CLEAR_TEXTURE: {
            // ClearTexture(cmd, texture, view, region, color, mask): a render-target clear of the texture alone (renderer.m)
            const struct { uint64_t tex; NvnTextureView view; uint8_t has_view; int32_t region[6]; float color[4]; } *ct = x;
            NvnTexture *t = (NvnTexture *)(uintptr_t)ct->tex;
            if (!t) break;
            snap_reason = "clear-texture"; snapshots_invalidate(NULL);
            alias_before_write(t, 0, "clear");
            uint32_t ct_mask = (uint32_t)r->x[4] ? (uint32_t)r->x[4] : 0xFu;
#ifdef __ANDROID__
            bool ct_whole = false;
            if (mali_try_defer_clear_texture(t, &ct->view, ct->has_view != 0, ct->region, ct->color, ct_mask, &ct_whole))
                break;
            if (t->backend) vk_mali_rp_flush_clears_for(((TexBackend *)t->backend)->image);
#endif
            RtState saved = st.rt;
            int32_t sc[4];
            memcpy(sc, st.scissor[0], sizeof sc);
            vk_end_pass();
            memset(&st.rt, 0, sizeof st.rt);
            st.rt.ncolor = 1;
            st.rt.color[0] = t;
            if (ct->has_view) { st.rt.cview[0] = ct->view; st.rt.has_cview[0] = 1; }
            st.rt_dirty = true;
            const int32_t *rg = ct->region;
            if (rg[3] > 0 && rg[4] > 0) { st.scissor[0][0] = rg[0]; st.scissor[0][1] = rg[1]; st.scissor[0][2] = rg[3]; st.scissor[0][3] = rg[4]; }
            else { st.scissor[0][0] = st.scissor[0][1] = 0; st.scissor[0][2] = st.scissor[0][3] = 16384; }
#ifdef __ANDROID__
            if (g_vk.mali_rp_merge_opt) g_mali_ct_lclear = ct_whole;
#endif
            clear(0, (int)r->x[6], ct->color, (uint32_t)r->x[4] ? (uint32_t)r->x[4] : 0xF, false, 0, false, 0, 0);
#ifdef __ANDROID__
            if (g_vk.mali_rp_merge_opt) g_mali_ct_lclear = false;
#endif
            vk_end_pass();
            st.rt = saved;
            memcpy(st.scissor[0], sc, sizeof sc);
            st.rt_dirty = true;
            break;
        }
        case CMD_CLEAR_DEPTH_STENCIL:
            snap_reason = "clear-depth"; snapshots_invalidate(NULL);
            if (ct_on() && st.rt.depth)
                LOG("[ct] clear-depth %p d%d s%d sc %d %d %d %d\n", (void *)st.rt.depth, r->x[0] != 0, r->x[2] != 0, st.scissor[0][0],
                    st.scissor[0][1], st.scissor[0][2], st.scissor[0][3]);
            if (st.rt.depth && naliases) {  // (copy aliases: which aspects of the depth target this clear replaces whole)
                NvnTexture *d = st.rt.depth;
                bool whole = st.scissor[0][0] <= 0 && st.scissor[0][1] <= 0 && (int64_t)st.scissor[0][0] + st.scissor[0][2] >= (int64_t)d->width &&
                             (int64_t)st.scissor[0][1] + st.scissor[0][3] >= (int64_t)d->height &&
                             !(st.rt.has_dview && (((st.rt.dview.setmask & 1) && st.rt.dview.base_level) ||
                                                   ((st.rt.dview.setmask & 2) && st.rt.dview.min_layer)));
                for (int i = 0; i < st.rt.ncolor; i++)  // (the clear covers the smallest attachment only)
                    if (st.rt.color[i] && (st.rt.color[i]->width < d->width || st.rt.color[i]->height < d->height)) whole = false;
                VkImageAspectFlags full = 0;
                if (whole && r->x[0] != 0) full |= VK_IMAGE_ASPECT_DEPTH_BIT;
                if (whole && renderer_format_has_stencil(d->format) && (r->x[2] & 0xFF) == 0xFF) full |= VK_IMAGE_ASPECT_STENCIL_BIT;
                if (!renderer_format_has_stencil(d->format)) full |= VK_IMAGE_ASPECT_STENCIL_BIT;
                if (ct_on())
                    LOG("[ct] alias clear %p full %#x (whole %d, x0 %llu x1 %#llx x2 %#llx, dview %d/%#x, ncolor %d)\n", (void *)d, full, whole,
                        (unsigned long long)r->x[0], (unsigned long long)r->x[1], (unsigned long long)r->x[2], st.rt.has_dview,
                        st.rt.dview.setmask, st.rt.ncolor);
                alias_before_write(d, full, "clear");
            }
            if (!st.rt.ncolor) rt_depth_once(st.rt.depth, renderer_present_count());
            if (st.rt.depth) {
                bool has_stencil = renderer_format_has_stencil(st.rt.depth->format);
#ifdef __ANDROID__
                if (mali_try_defer_rt_clear(-1, NULL, 0, r->x[0] != 0, r->f[0], has_stencil && r->x[2] != 0,
                                            (uint32_t)r->x[1], (uint32_t)r->x[2]))
                    break;
                if (st.rt.depth->backend) vk_mali_rp_flush_clears_for(((TexBackend *)st.rt.depth->backend)->image);
#endif
                clear(-1, 0, NULL, 0, r->x[0] != 0, r->f[0], has_stencil && r->x[2] != 0, (uint32_t)r->x[1], (uint32_t)r->x[2]);
            }
            break;
        case CMD_DISPATCH: dispatch_compute((uint32_t)r->x[0], (uint32_t)r->x[1], (uint32_t)r->x[2], 0); break;
        case CMD_DISPATCH_INDIRECT: dispatch_compute(0, 0, 0, r->x[0]); break;
        case CMD_DRAW_ARRAYS: frame_draws++; draw(r, false); split_long_pass(); break;
        case CMD_DRAW_ELEMENTS: frame_draws++; draw(r, true); split_long_pass(); break;
        case CMD_UPDATE_UNIFORM_BUFFER: {
            uint64_t dst = r->x[0] + r->x[2], sz = r->x[3];
            if (ct_on()) LOG("[ct] ubo-update %llx + %llx size %llx%s\n", (unsigned long long)r->x[0], (unsigned long long)r->x[2],
                             (unsigned long long)sz, sz && memcmp((const void *)(uintptr_t)dst, x, sz) ? "" : " (same)");
            if (sz && memcmp((const void *)(uintptr_t)dst, x, sz)) {
                memcpy((void *)(uintptr_t)dst, x, sz);
                guest_copy_invalidate(dst, dst + sz);
#ifdef __ANDROID__
                if (cbwin_wanted())
                    cbwin_invalidate_outside(&g_cbwin_cache,
                                             cbwin_seq_key(atomic_load_explicit(&cbwin_retire_gen, memory_order_acquire)),
                                             dst, dst + sz);
#endif
            }
            break;
        }
        case CMD_BARRIER: snapshots_flush_fb_dirty("barrier"); break;
        case CMD_FENCE_SYNC: {
            static int fence_flush = -1;
            if (fence_flush < 0) fence_flush = getenv("LARECOMP_FENCE_FLUSH") ? 1 : 0;
            if (fence_flush) renderer_flush();
            extern void nvn_sync_set_seq(uint64_t guest, uint64_t seq);
            if (r->x[1]) nvn_sync_set_seq(r->x[1], renderer_fence_seq());
            break;
        }
        case CMD_REPORT_COUNTER: {
            // The game times its GPU work with these (two per frame) and drops to 30 fps when that looks slow: the
            // host clock now, replaced by the GPU's time at this point once the submission is done (cq_resolve).
            uint64_t *out = (uint64_t *)(uintptr_t)r->x[1];
            uint32_t type = (uint32_t)r->x[0];
            static uint32_t seen;
            if (type < 32 && !(seen & (1u << type))) { seen |= 1u << type; LOG("[nvn] ReportCounter type %u\n", type); }
            int mode = vk_counter_mode();
            // The game's own dynamic resolution (its 3D scene 1600x900 down to 1280x720 in 5% steps) goes by the GPU
            // time these show, and nothing else (its 20 fps step uses its CPU stopwatch: SavageWindRecomp's notes).
            // Its size changes reallocate the scaled targets every few frames (the dark leaves came at those steps):
            // the game is shown no GPU time - every counter of a presented frame the same - and stays at 1600x900;
            // Video > Internal resolution > Dynamic is ours (output_scale.c). The GPU timestamps of our submissions
            // stay (ADPF, the pacer). LARECOMP_GAME_DYNRES=1: the game's own, as before (POCO F7 Ultra, the Great
            // Plateau, 100 s: 105 of 991 frames at 1280x720 and 8 changes with it, none without, the same fps).
            static int game_dynres = -1;
            if (game_dynres < 0) game_dynres = getenv("LARECOMP_GAME_DYNRES") && atoi(getenv("LARECOMP_GAME_DYNRES")) != 0;
            bool frozen = mode == 1 || !game_dynres;
            static uint64_t frame_seen = ~0ull, frame_ts;
            extern uint64_t vk_frame_counter(void);
            if (frozen && vk_frame_counter() != frame_seen) { frame_seen = vk_frame_counter(); frame_ts = ns_to_gpu_ticks(plat_now_ns()); }
            if (!out) break;
            if ((uint64_t)(uintptr_t)out < GUEST_LO || (uint64_t)(uintptr_t)out >= GUEST_HI) {  // (not guest memory)
                static int bad;
                if (bad++ < 5) LOG("[nvn] ReportCounter record %p: destination %p is not guest memory, skipped\n", (void *)r, (void *)out);
                break;
            }
            // Type 1 is SAMPLES_PASSED, the game's occlusion test: a count of 0 told it everything it tested was
            // hidden, and what it thinks hidden it stops animating (birds, smoke and mist far off, frozen in the sky
            // until Link moved). It grows by a lot at every report, so any two give a difference: always visible.
            // (LARECOMP_SAMPLES_PASSED=0: zero, as before)
            static int samples = -1;
            static uint64_t samples_n;
            if (samples < 0) samples = !getenv("LARECOMP_SAMPLES_PASSED") || atoi(getenv("LARECOMP_SAMPLES_PASSED")) != 0;
            out[0] = type == 1 && samples ? (samples_n += 1u << 20) : 0;
            out[1] = frozen ? frame_ts : mode == 3 ? SDL_GetTicksNS() : ns_to_gpu_ticks(plat_now_ns());  // (3 legacy: ns, the old bug)
            static uint64_t *prev_out;  // (frame pacing: the pair's start)
            if (!frozen && (mode == 0 || mode == 2)) out[1] = pace_end_counter(prev_out, out, out[1]);
            prev_out = out;
            {   // (test) LARECOMP_TEST_COUNTER_DELAY_MS=<ms>: stall the host after a frame's first counter - a slow CPU
                // (LARECOMP_TEST_SLOW_AT=<frame>:<count>: only those presented frames, 40 ms unless the delay is set:
                // the game's dynamic resolution drops at a known frame)
                static double delay = -1;
                static uint64_t delayed_frame = ~0ull, slow_at, slow_n;
                if (delay < 0) {
                    delay = getenv("LARECOMP_TEST_COUNTER_DELAY_MS") ? atof(getenv("LARECOMP_TEST_COUNTER_DELAY_MS")) : 0;
                    const char *e = getenv("LARECOMP_TEST_SLOW_AT");
                    if (e && sscanf(e, "%llu:%llu", (unsigned long long *)&slow_at, (unsigned long long *)&slow_n) == 2 && delay <= 0) delay = 40;
                }
                bool in_window = !slow_n || (renderer_present_count() >= slow_at && renderer_present_count() < slow_at + slow_n);
                if (delay > 0 && in_window && vk_frame_counter() != delayed_frame) {
                    delayed_frame = vk_frame_counter();
                    SDL_DelayPrecise((Uint64)(delay * 1e6));
                }
            }
            if (mode == 2 && type == 0 && !frozen) {  // (type 0: timestamp)
                VkCommandBuffer cb = vk_cmd();  // (first: may begin the buffer, which resets the slot's queries)
                CounterQ *q = &cq[cur_sub];
                pthread_mutex_lock(&cq_lock);
                if (q->pool && q->n < CQ_MAX) {
                    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q->pool, q->n);
#ifdef __ANDROID__
                    if (vk_timing_trace_on()) { q->frame[q->n] = vk_frame_counter(); q->host_ns[q->n] = plat_now_ns(); }
#endif
                    q->out[q->n++] = out;
                }
#ifdef __ANDROID__
                else vk_timing_trace_query_failure(-1, 1, q->seq);
#endif
                pthread_mutex_unlock(&cq_lock);
            }
            break;
        }
        case CMD_COPY_TEXTURE_TO_TEXTURE: { const TexRefRec *t = x; copy_texture(&t[0], &t[1], r->x[6]); break; }
        case CMD_DOWNSAMPLE: { const TexRefRec *t = x; copy_texture(&t[0], &t[1], 1); break; }
        case CMD_COPY_BUFFER_TO_TEXTURE: copy_buffer_to_texture(r->x[0], x, r->x[5], r->x[6]); break;
        case CMD_COPY_TEXTURE_TO_BUFFER: copy_texture_to_buffer(x, r->x[3], r->x[5], r->x[6]); break;
        case CMD_COPY_BUFFER_TO_BUFFER:
            wait_why = "buffer -> buffer copy";
            {   // LARECOMP_LOG_BUFCOPY=1: the first 30 (where in the frame, how large: each waits for the GPU here)
                static int log = -1, n;
                if (log < 0) log = getenv("LARECOMP_LOG_BUFCOPY") != NULL;
                if (log && n++ < 30) {
                    // (whether the GPU writes the source: its bytes before and after the wait)
                    uint64_t h0 = hmix(1469598103934665603ull, (const void *)(uintptr_t)r->x[0], r->x[2] < 4096 ? r->x[2] : 4096);
                    renderer_flush();
                    uint64_t h1 = hmix(1469598103934665603ull, (const void *)(uintptr_t)r->x[0], r->x[2] < 4096 ? r->x[2] : 4096);
                    LOG("[vk] frame %llu: buffer copy %llx -> %llx, %llu bytes; the source %s by the wait\n",
                        (unsigned long long)renderer_present_count(), (unsigned long long)r->x[0], (unsigned long long)r->x[1],
                        (unsigned long long)r->x[2], h0 == h1 ? "unchanged" : "CHANGED");
                }
            }
            renderer_flush();
            memmove((void *)(uintptr_t)r->x[1], (void *)(uintptr_t)r->x[0], r->x[2]);
            guest_copy_flush();
            break;
        default: break;
        }
        p += r->size;
    }
#ifdef __ANDROID__
    if (g_vk.mali_rp_store_opt || g_vk.classic_roaa || g_vk.mali_narrow_barriers) g_exec_depth = depth > 0 ? depth - 1 : 0;
#endif
}

#ifdef __ANDROID__
// LARECOMP_VK_ASYNC=1: queued for the render thread (vulkan/async.c), which runs vk_execute_now
bool vk_async_on(void);
void vk_async_execute(uint64_t handle);
void vk_execute_now(uint64_t handle);
void backend_execute(uint64_t handle) {
    if (vk_async_on()) vk_async_execute(handle);
    else vk_execute_now(handle);
}
void vk_execute_now(uint64_t handle) {
#else
void backend_execute(uint64_t handle) {
#endif
#ifdef __ANDROID__
    if (prewarm_enabled()) prewarm_tick();
    compute_warm_tick();
    hit_warm_tick();
#endif
    PROF_T0();
#ifdef __ANDROID__
    game_pending = true;  // (renderer_fence_seq)
#endif
    static int log_lists = -1;  // LARECOMP_LOG_LISTS=1: the command lists of one frame in 120 (draws, passes, time)
    if (log_lists < 0) log_lists = getenv("LARECOMP_LOG_LISTS") != NULL;
    uint64_t ll_d = stat_draws, ll_p = stat_passes, ll_t = log_lists ? plat_now_ns() : 0;
    exec_list(handle, 0);
    if (log_lists && renderer_present_count() % 120 == 0)
        LOG("[lists] frame %llu: list %llx %llu draws %llu passes %.2f ms\n", (unsigned long long)renderer_present_count(),
            (unsigned long long)handle, (unsigned long long)(stat_draws - ll_d), (unsigned long long)(stat_passes - ll_p),
            (plat_now_ns() - ll_t) / 1e6);
    PROF_ADD(prof_exec);
    if (prof) cum_exec += SDL_GetTicksNS() - prof_t0_;
    static int sync_submit = -1;
    if (sync_submit < 0) sync_submit = getenv("LARECOMP_SYNC_SUBMIT") ? 1 : 0;
    if (sync_submit) renderer_flush();
    else renderer_submit();
#ifdef __ANDROID__
    game_pending = false;
    if (prewarm_enabled()) prewarm_tick();
    compute_warm_tick();
    hit_warm_tick();
#endif
}

// What the Vulkan side holds, for the memory mappings log (platform/android.c): on a Mali the process's large mallocs
// and the driver's own maps grew all session long (#249 #264)
int vk_live_counts(char *out, int cap) {
    extern int vk_texture_count(void);
    extern uint64_t vk_texture_bytes(uint64_t *targets);
    uint64_t ring = 0, rt = 0, tex = vk_texture_bytes(&rt);
    for (int i = 0; i < nchunks; i++) ring += chunks[i].size;
    return snprintf(out, (size_t)cap, "programs %d, pipelines %d + compute %d, textures %d (%llu MB, render targets %llu MB), "
                    "ring %llu MB in %d, buffer cache %llu MB, known keys %zu programs / %zu pipelines; malloc grown by shader modules %lld MB, pipelines %lld MB + compute %lld MB, images %lld MB", atomic_load(&live_programs), atomic_load(&live_gpipes),
                    atomic_load(&live_cpipes), vk_texture_count(), (unsigned long long)(tex >> 20), (unsigned long long)(rt >> 20),
                    (unsigned long long)(ring >> 20), nchunks, (unsigned long long)(vc_bytes >> 20),
                    atomic_load(&program_keys), atomic_load(&pipeline_keys), atomic_load(&g_mgrow[MG_MODULE]) >> 20,
                    atomic_load(&g_mgrow[MG_GPIPE]) >> 20, atomic_load(&g_mgrow[MG_CPIPE]) >> 20,
                    atomic_load(&g_mgrow[MG_IMAGE]) >> 20);
}
