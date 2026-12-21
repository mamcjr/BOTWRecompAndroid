// Android: the game's command lists translated on a render thread of their own (LARECOMP_VK_ASYNC=0: off).
//
// The game's thread records its commands into its own command memory (cmdbuf.c) and, at submit, used to translate
// them to Vulkan right there: 3.5-5.5 ms of each frame, a third of a 60 fps frame on top of the game's own work. Here
// the game's thread only queues the request and goes on; the render thread runs the same translation in the same order.
// That is the contract a real GPU has too: the game reuses command memory, and rewrites what the GPU reads, only after
// waiting on a fence - so the fences cover the translation: a fence gets a logical number when it is queued (or when
// its command list is), and a wait first waits for the render thread to reach it, then for the GPU as before.
//
// Requests: EXEC (a command list), PRESENT (the window's half of backend_present: the game's half - pacing, input,
// tests - stays on the game's thread), FENCE (nvnQueueFenceSync), CALL (vk_async_call: a write the render thread
// reads, in order). Everything else that reaches into the renderer from
// the game's thread (a texture destroyed, a movie frame, the heap, a reset) first waits for the queue to empty
// (vk_async_drain): those are rare, and so they run as before, with the render thread idle.
#ifdef __ANDROID__
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../nvn.h"
#include "../../platform.h"
#include "../../benchmark_perf.h"
#include "../../rt.h"
#include "vk.h"

enum { REQ_EXEC, REQ_PRESENT, REQ_FENCE, REQ_CALL };
static void snap_buf_put(uint8_t *b);  // (below: a list copy's buffer back to the pool)
typedef struct { int type; uint64_t a; void *p; uint64_t id; } Req;

#define QN 4096  // requests in flight (a frame has a few dozen)
static Req q[QN];
static uint64_t q_head, q_tail;   // q_tail: next id to queue (ids start at 1), q_head: next to run
static uint64_t q_done;           // the last id the render thread finished
static int q_presents;            // PRESENT requests queued and not finished (the game's lead)
// Lock-free watchdog snapshots: never mix atomic reads with the queue's non-atomic fields.
static _Atomic uint64_t q_watch_queued, q_watch_done;
static _Atomic int q_watch_presents;
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_more = PTHREAD_COND_INITIALIZER, q_less = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t p_lock = PTHREAD_MUTEX_INITIALIZER;  // producers: an id, its list's fences and its push together
pthread_t g_vk_render_thread;  // (also read by device.c renderer_present_count, many times a draw)
_Atomic bool g_vk_render_started;
static int on = -1;

// The game's thread may run this many frames ahead of the render thread (the translation of one frame overlaps the
// game's work on the next; more only adds latency). LARECOMP_VK_ASYNC_AHEAD=n.
static int ahead = 1;

// The render thread's work for its last frame (requests run between two presents, ns): the frame pacer's other half
static uint64_t frame_work, last_frame_work, frame_cpu, last_frame_cpu;
uint64_t vk_async_frame_work_ns(void) { return __atomic_load_n(&last_frame_work, __ATOMIC_RELAXED); }
uint64_t vk_async_frame_cpu_ns(void) { return __atomic_load_n(&last_frame_cpu, __ATOMIC_RELAXED); }

void kernel_blocking_begin(void);        // kernel.c: core 0 to the game's other threads while a guest thread waits here
void kernel_blocking_end(void);
void vk_execute_now(uint64_t handle);    // exec.c: translate and submit a command list
void vk_present_now(NvnTexture *t, uint64_t asked);  // device.c: the window's half of backend_present
void nvn_sync_set_seq(uint64_t guest, uint64_t seq);
uint64_t renderer_fence_seq(void);

// Parse bounded integer environment settings without atoi's overflow/partial-string ambiguity.
static bool env_int_bounded(const char *name, int fallback, int min, int max, int *out) {
    const char *s = getenv(name);
    if (!s || !*s) { *out = fallback; return true; }
    errno = 0;
    char *end = NULL;
    long value = strtol(s, &end, 10);
    while (end && *end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) end++;
    if (errno == ERANGE || end == s || !end || *end || value < min || value > max) {
        *out = fallback;
        return false;
    }
    *out = (int)value;
    return true;
}

static pthread_once_t async_config_once = PTHREAD_ONCE_INIT;
static void async_config_init(void) {
    int enabled = 1;
    if (!env_int_bounded("LARECOMP_VK_ASYNC", 1, 0, 1, &enabled))
        LOG("[vk] invalid LARECOMP_VK_ASYNC; using the default (on)\n");
    on = enabled;
    // More than three queued presents adds input-to-display latency without useful overlap
    // for this single render consumer. Keep the default at one frame.
    if (!env_int_bounded("LARECOMP_VK_ASYNC_AHEAD", 1, 1, 3, &ahead))
        LOG("[vk] invalid LARECOMP_VK_ASYNC_AHEAD (expected 1..3); using 1\n");
    if (on) LOG("[vk] async: command lists translated on a render thread (%d frame%s ahead)\n", ahead, ahead > 1 ? "s" : "");
}
bool vk_async_on(void) {
    pthread_once(&async_config_once, async_config_init);
    return on;
}

bool vk_async_is_render_thread(void) { return atomic_load_explicit(&g_vk_render_started, memory_order_acquire) && pthread_equal(pthread_self(), g_vk_render_thread); }

// Thread CPU time excludes GPU fences, swapchain acquisition and time descheduled by Android.
static uint64_t render_cpu_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void *render_main(void *arg) {
    (void)arg;
#ifdef __ANDROID__
    vk_fp_thread("vk-render");  // (made from a game thread: its FPCR - device.c vk_fp_host)
#endif
    extern void plat_thread_unpin(void);
    plat_thread_unpin();
#ifdef __ANDROID__
    extern void plat_render_thread_pin(void);
    plat_render_thread_pin();
#endif
    // Keep the established ADPF signal by default. CPU-only timing is an explicit experiment:
    // excluding descheduling/waits can understate the work seen by Android's frequency governor.
    int cpu_timing_setting = 0;
    if (!env_int_bounded("LARECOMP_ADPF_CPU_TIME", 0, 0, 1, &cpu_timing_setting))
        LOG("[vk] invalid LARECOMP_ADPF_CPU_TIME; keeping elapsed-time ADPF accounting\n");
    bool cpu_timing = cpu_timing_setting != 0;
    pthread_mutex_lock(&q_lock);
    for (;;) {
        if (q_head == q_tail) vk_wd_set(WD_R_WAIT_GAME, 0);  // (freeze watchdog: where this thread is)
        while (q_head == q_tail) pthread_cond_wait(&q_more, &q_lock);
        Req r = q[q_head % QN];
        pthread_mutex_unlock(&q_lock);
        vk_wd_set(r.type == REQ_EXEC ? WD_R_TRANSLATE : r.type == REQ_PRESENT ? WD_R_PRESENT_REQ : r.type == REQ_FENCE ? WD_R_FENCE_REQ : WD_R_CALL_REQ, r.id);
        uint64_t t0 = plat_now_ns(), cpu0 = cpu_timing ? render_cpu_ns() : 0;
        extern void vk_tl(const char *what, uint64_t a, uint64_t b);  // (exec.c: LARECOMP_FRAME_TIMELINE)
        vk_tl(r.type == REQ_EXEC ? "render: list start" : r.type == REQ_PRESENT ? "render: present start" : "render: fence", r.id, 0);
        if (r.type == REQ_EXEC) { vk_execute_now(r.a); snap_buf_put(r.p); }  // (r.p: the list copy, vk_async_execute)
        else if (r.type == REQ_PRESENT) vk_present_now((NvnTexture *)r.p, r.a);
        else if (r.type == REQ_CALL) { ((void (*)(void *))(uintptr_t)r.a)(r.p); free(r.p); }
        if (r.type == REQ_EXEC || r.type == REQ_PRESENT) vk_tl(r.type == REQ_EXEC ? "render: list end" : "render: present end", r.id, 0);
        else if (r.type == REQ_FENCE) nvn_sync_set_seq(r.a, renderer_fence_seq());
        uint64_t elapsed = plat_now_ns() - t0;
        frame_cpu += cpu_timing ? render_cpu_ns() - cpu0 : elapsed;
        frame_work += elapsed;
        if (r.type == REQ_PRESENT) {
            __atomic_store_n(&last_frame_work, frame_work, __ATOMIC_RELAXED);
            extern void plat_render_work(uint64_t work_ns, uint64_t target_ns);
            extern int fps_mode_now(void);
            __atomic_store_n(&last_frame_cpu, frame_cpu, __ATOMIC_RELAXED);
            plat_render_work(frame_cpu, fps_mode_now() == 5 ? 8333333ull : 16666667ull);  // (ADPF: clocks for 60 fps on this thread too; 120 at 120)
            frame_work = frame_cpu = 0;
        }
        pthread_mutex_lock(&q_lock);
        q_head++;
        q_done = r.id;
        atomic_store_explicit(&q_watch_done, r.id, memory_order_relaxed);
        if (r.type == REQ_PRESENT) {
            q_presents--;
            atomic_store_explicit(&q_watch_presents, q_presents, memory_order_relaxed);
        }
        pthread_cond_broadcast(&q_less);
    }
    return NULL;
}

static uint64_t push(int type, uint64_t a, void *p) {
    pthread_mutex_lock(&q_lock);
    if (!atomic_load_explicit(&g_vk_render_started, memory_order_acquire)) {
        int create_rc = pthread_create(&g_vk_render_thread, NULL, render_main, NULL);
        if (create_rc != 0) {
            // Do not publish a started renderer when no consumer exists: every
            // subsequent producer would otherwise wait forever on q_less.
            pthread_mutex_unlock(&q_lock);
            FATAL("[vk] cannot start async render thread: %d\n", create_rc);
        }
        atomic_store_explicit(&g_vk_render_started, true, memory_order_release);
    }
    if (q_tail - q_head >= QN || (type == REQ_PRESENT && q_presents >= ahead)) {
        // Snapshot while holding q_lock: q_head/q_tail are producer-consumer state,
        // and reading them after unlock races both the render thread and other producers.
        uint64_t backlog = q_tail - q_head;
        pthread_mutex_unlock(&q_lock);
        WdMark wm = vk_wd_enter(WD_G_QUEUE_FULL, backlog);
        kernel_blocking_begin();
        pthread_mutex_lock(&q_lock);
        while (q_tail - q_head >= QN || (type == REQ_PRESENT && q_presents >= ahead)) pthread_cond_wait(&q_less, &q_lock);
        pthread_mutex_unlock(&q_lock);
        kernel_blocking_end();
        vk_wd_leave(wm);
        pthread_mutex_lock(&q_lock);
    }
    uint64_t id = ++q_tail;  // (ids 1, 2, ...: the request at index id - 1)
    {
        extern void vk_tl(const char *what, uint64_t a, uint64_t b);
        vk_tl(type == REQ_EXEC ? "game: list sent" : type == REQ_PRESENT ? "game: present sent" : "game: fence sent", id, 0);
    }
    q[(id - 1) % QN] = (Req){type, a, p, id};
    // Publish only after the request slot is fully initialized; watchdog snapshots
    // must never report a queued id whose payload has not been written yet.
    atomic_store_explicit(&q_watch_queued, id, memory_order_relaxed);
    // Capture admission after any queue-full wait. The consumer still needs q_lock to pop it.
    if (type == REQ_PRESENT && g_benchmark && bench_present_stages_on())
        bench_present_enqueued(a, plat_now_ns());
    if (type == REQ_PRESENT) {
        q_presents++;
        atomic_store_explicit(&q_watch_presents, q_presents, memory_order_relaxed);
    }
    pthread_cond_signal(&q_more);
    pthread_mutex_unlock(&q_lock);
    return id;
}

// Until the render thread has finished request `id` (0: nothing to wait for).
// Both waits hand core 0 to the game's other threads while they wait (kernel_blocking_begin, as push's queue-full wait
// does): a texture destroyed or registered drains the queue on the game's thread, and with core 0 kept, a core-0 thread
// whose sleep ended waited behind it for the render thread's whole backlog (#497: a 100 ms sleep 10 s long).
void vk_async_wait_id(uint64_t id) {
    if (!id || !atomic_load_explicit(&g_vk_render_started, memory_order_acquire) || vk_async_is_render_thread()) return;
    pthread_mutex_lock(&q_lock);
    bool done = q_done >= id;
    pthread_mutex_unlock(&q_lock);
    if (done) return;
    WdMark wm = vk_wd_enter(WD_G_WAIT_ID, id);
    kernel_blocking_begin();
    pthread_mutex_lock(&q_lock);
    while (q_done < id) pthread_cond_wait(&q_less, &q_lock);
    pthread_mutex_unlock(&q_lock);
    kernel_blocking_end();
    vk_wd_leave(wm);
}

// Until every request queued so far has run (the render thread is idle after it).
void vk_async_drain(void) {
    if (!atomic_load_explicit(&g_vk_render_started, memory_order_acquire) || vk_async_is_render_thread()) return;
    pthread_mutex_lock(&q_lock);
    uint64_t id = q_tail;
    bool done = q_done >= id;
    pthread_mutex_unlock(&q_lock);
    if (done) return;
    WdMark wm = vk_wd_enter(WD_G_DRAIN, id);
    kernel_blocking_begin();
    pthread_mutex_lock(&q_lock);
    while (q_done < id) pthread_cond_wait(&q_less, &q_lock);
    pthread_mutex_unlock(&q_lock);
    kernel_blocking_end();
    vk_wd_leave(wm);
}

// The freeze watchdog's lock-free snapshot: the renderer may be stuck holding q_lock, so
// these dedicated atomics avoid both blocking and mixed atomic/non-atomic access to queue state.
void vk_async_wd_info(uint64_t *queued, uint64_t *done, int *presents) {
    *queued = atomic_load_explicit(&q_watch_queued, memory_order_relaxed);
    *done = atomic_load_explicit(&q_watch_done, memory_order_relaxed);
    *presents = atomic_load_explicit(&q_watch_presents, memory_order_relaxed);
}

// The fences a command list signals (CMD_FENCE_SYNC, in it or in the lists it calls) get the list's request: a wait
// on one first waits for the render thread to have translated it (its GPU submission is only known then).
static void mark_fence(const CmdRec *r, uint64_t id) {
    NvnSync *s = HOST(NvnSync, r->x[1]);
    if (!s) { s = calloc(1, sizeof *s); SET_HOST(r->x[1], s); }
    s->signaled = 1;
    s->lseq = id;
}
static void mark_fences(uint64_t p, uint64_t id, int depth) {
    for (int guard = 0; guard < 10000000; guard++) {
        const CmdRec *r = (const CmdRec *)(uintptr_t)p;
        if (r->op == CMD_END) return;
        if (r->op == CMD_JUMP) { p = r->x[0]; continue; }
        if (r->op == CMD_CALL && depth < 8) {
            const uint64_t *h = (const uint64_t *)r->extra;
            for (uint64_t i = 0; i < r->x[0]; i++) mark_fences(h[i], id, depth + 1);
        } else if (r->op == CMD_FENCE_SYNC && r->x[1]) {
            mark_fence(r, id);
        }
        if (!r->size)
            FATAL("vk: zero-sized fence-list record before CMD_END\n");
        if (p > UINT64_MAX - r->size)
            FATAL("vk: fence-list address overflow\n");
        p += r->size;
    }
    FATAL("vk: fence-list traversal exceeded its record limit (possible cycle)\n");
}

// A copy of a submitted list, the lists it calls inlined: NVN reads the lists (in control memory) when they are
// submitted, so a game may record over them right after (BOTW does), while the render thread runs them later.
// (fence: where the copy's CMD_FENCE_SYNC records are, noted while copying, so mark_fences doesn't walk the whole copy
// again - that walk was ~19% of the game's presenting thread; nfence -1: more than fit, or a call deeper than 8
// copied as a record, walk it)
typedef struct { uint8_t *b; size_t n, cap; size_t fence[64]; int nfence; bool hist; } Snap;

// LARECOMP_CMD_HIST=1: the records copied per opcode - how many, their bytes, the bytes past the fixed header
// (copied data) and the largest - logged every 3000 lists with the frames in between. Atomic counters: several of
// the game's threads submit lists. Off: one test per list.
static _Atomic uint64_t hist_n[CMD_COUNT + 1], hist_bytes[CMD_COUNT + 1], hist_extra[CMD_COUNT + 1];
static _Atomic uint32_t hist_max[CMD_COUNT + 1];
static void hist_note(uint32_t op, uint32_t size) {
    uint32_t k = op < CMD_COUNT ? op : CMD_COUNT;
    atomic_fetch_add_explicit(&hist_n[k], 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&hist_bytes[k], size, memory_order_relaxed);
    atomic_fetch_add_explicit(&hist_extra[k], size > sizeof(CmdRec) ? size - sizeof(CmdRec) : 0, memory_order_relaxed);
    uint32_t m = atomic_load_explicit(&hist_max[k], memory_order_relaxed);
    while (size > m && !atomic_compare_exchange_weak_explicit(&hist_max[k], &m, size, memory_order_relaxed, memory_order_relaxed)) {}
}
static void hist_report(uint64_t lists) {
    static const char *names[CMD_COUNT + 1] = {
        "END", "JUMP", "CALL", "BIND_PROGRAM", "BIND_BLEND", "BIND_CHANNEL_MASK", "BIND_COLOR", "BIND_DEPTH_STENCIL",
        "BIND_MULTISAMPLE", "BIND_POLYGON", "BIND_VERTEX_ATTRIB", "BIND_VERTEX_STREAM", "BIND_VERTEX_BUFFERS",
        "BIND_UNIFORM_BUFFERS", "BIND_STORAGE_BUFFERS", "BIND_TEXTURES", "BIND_IMAGES", "SET_TEXTURE_POOL",
        "SET_SAMPLER_POOL", "SET_RENDER_TARGETS", "SET_VIEWPORTS", "SET_SCISSORS", "SET_DEPTH_RANGES", "SET_BLEND_COLOR",
        "SET_STENCIL", "SET_PRIMITIVE_RESTART", "SET_ALPHA_REF", "SET_DEPTH_BOUNDS", "SET_POLYGON_OFFSET", "SET_LINE_WIDTH",
        "SET_POINT_SIZE", "SET_SAMPLE_MASK", "SET_RENDER_ENABLE", "CLEAR_COLOR", "CLEAR_DEPTH_STENCIL", "CLEAR_TEXTURE",
        "CLEAR_BUFFER", "DRAW_ARRAYS", "DRAW_ELEMENTS", "DRAW_ARRAYS_INDIRECT", "DRAW_ELEMENTS_INDIRECT", "DISPATCH",
        "DISPATCH_INDIRECT", "COPY_BUFFER_TO_BUFFER", "COPY_BUFFER_TO_TEXTURE", "COPY_TEXTURE_TO_BUFFER",
        "COPY_TEXTURE_TO_TEXTURE", "DOWNSAMPLE", "UPDATE_UNIFORM_BUFFER", "FENCE_SYNC", "WAIT_SYNC", "BARRIER",
        "SIGNAL_EVENT", "WAIT_EVENT", "REPORT_COUNTER", "DISCARD_COLOR", "DISCARD_DEPTH_STENCIL", "SET_COPY_STRIDES",
        "DRAW_TEXTURE", "RESOLVE_DEPTH", "SET_DEPTH_CLAMP", "BIND_TEXTURES_DEFERRED", "?"
    };
    extern uint64_t renderer_present_count(void);
    static uint64_t last_frame;
    uint64_t frame = renderer_present_count(), frames = frame - last_frame;
    last_frame = frame;
    uint64_t n[CMD_COUNT + 1], b[CMD_COUNT + 1], x[CMD_COUNT + 1], tn = 0, tb = 0, tx = 0;
    uint32_t mx[CMD_COUNT + 1];
    for (int i = 0; i <= CMD_COUNT; i++) {
        n[i] = atomic_exchange_explicit(&hist_n[i], 0, memory_order_relaxed);
        b[i] = atomic_exchange_explicit(&hist_bytes[i], 0, memory_order_relaxed);
        x[i] = atomic_exchange_explicit(&hist_extra[i], 0, memory_order_relaxed);
        mx[i] = atomic_exchange_explicit(&hist_max[i], 0, memory_order_relaxed);
        tn += n[i], tb += b[i], tx += x[i];
    }
    if (!frames) frames = 1;
    LOG("[cmdhist] %llu lists, %llu frames: %llu records %.1f KB a frame (%.1f KB of it copied data, header %u bytes)\n",
        (unsigned long long)lists, (unsigned long long)frames, (unsigned long long)(tn / frames), tb / 1024.0 / frames,
        tx / 1024.0 / frames, (unsigned)sizeof(CmdRec));
    for (int shown = 0; shown < 16; shown++) {  // (the largest by bytes first)
        int best = -1;
        for (int i = 0; i <= CMD_COUNT; i++)
            if (b[i] && (best < 0 || b[i] > b[best])) best = i;
        if (best < 0) break;
        LOG("[cmdhist]   %-24s %7llu a frame, %7.1f KB a frame (data %6.1f KB), largest %u bytes\n", names[best],
            (unsigned long long)(n[best] / frames), b[best] / 1024.0 / frames, x[best] / 1024.0 / frames, mx[best]);
        b[best] = 0;
    }
}

// The copies' buffers come from a small pool, the render thread giving each back once its list has run: a fresh buffer
// per list grew by doubling reallocs (each copying the list so far), was shrunk by another and freed by munmap - on the
// game's main thread, between its wait for the GPU and its next frame (TOTKDroid's PR #100 by never-stock, MIT: list
// copies 4.2 -> 0.5 ms on a Pixel 9 Pro). A buffer starts at the last list's size. At most 4 are kept, none over 8 MB.
// LARECOMP_AB=<n>:snappool, side 0: a buffer per list.
#define SNAP_HDR 16  // (the buffer's capacity, before its data)
#define SNAP_KEEP_MAX (8u << 20)
static pthread_mutex_t snap_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *snap_pool[4];
static int snap_npool;
static size_t snap_hint = 0x10000;  // (snap_pool_lock)
static size_t snap_cap(const uint8_t *b) { return *(const size_t *)(b - SNAP_HDR); }
static bool snap_pool_on(void) {
    extern int vk_ab(const char *what);
    return vk_ab("snappool") != 0;
}
static uint8_t *snap_buf_grow(uint8_t *b, size_t want) {
    if (want > SIZE_MAX - SNAP_HDR)
        FATAL("vk: command list copy size overflow\n");
    uint8_t *h = realloc(b ? b - SNAP_HDR : NULL, SNAP_HDR + want);
    if (!h) FATAL("vk: out of memory for a command list copy\n");
    *(size_t *)h = want;
    if (!b) *(size_t *)(h + sizeof(size_t)) = 0;
    return h + SNAP_HDR;
}
static uint8_t *snap_buf_get(size_t want, bool pool) {
    uint8_t *b = NULL;
    if (pool) {
        // Read the adaptive hint and take a reusable buffer under the same lock.
        // The previous two-lock path added an avoidable mutex round-trip to every
        // copied command list on the game's submission thread.
        pthread_mutex_lock(&snap_pool_lock);
        if (snap_hint > want) want = snap_hint;
        for (int i = 0; i < snap_npool; i++)
            if (snap_cap(snap_pool[i]) >= want) { b = snap_pool[i]; snap_pool[i] = snap_pool[--snap_npool]; break; }
        pthread_mutex_unlock(&snap_pool_lock);
    }
    return b ? b : snap_buf_grow(NULL, want);
}
static void snap_buf_put(uint8_t *b) {  // (the render thread, a list run)
    if (!b) return;
    // The producer already made the A/B decision for this buffer. Carry it in
    // the unused header word so completion does not re-enter vk_ab per list.
    bool pool = *(const size_t *)(b - SNAP_HDR + sizeof(size_t)) != 0;
    if (pool && snap_cap(b) <= SNAP_KEEP_MAX) {
        pthread_mutex_lock(&snap_pool_lock);
        if (snap_npool < (int)(sizeof snap_pool / sizeof *snap_pool)) {
            snap_pool[snap_npool++] = b;
            b = NULL;
        } else {  // (full: the smallest one goes instead, so a load's small lists don't keep the large ones out)
            int least = 0;
            for (int i = 1; i < snap_npool; i++)
                if (snap_cap(snap_pool[i]) < snap_cap(snap_pool[least])) least = i;
            if (snap_cap(b) > snap_cap(snap_pool[least])) {
                uint8_t *old = snap_pool[least];
                snap_pool[least] = b;
                b = old;
            }
        }
        pthread_mutex_unlock(&snap_pool_lock);
    }
    if (b) free(b - SNAP_HDR);
}

static void snap_add(Snap *s, uint64_t p, int depth) {
    for (int guard = 0; guard < 10000000; guard++) {
        const CmdRec *r = (const CmdRec *)(uintptr_t)p;
        if (r->op == CMD_END) return;
        if (r->op == CMD_JUMP) { p = r->x[0]; continue; }
        if (!r->size)
            FATAL("vk: zero-sized command record before CMD_END\n");
        if (r->size < sizeof(CmdRec))
            FATAL("vk: invalid command record size %u\n", r->size);
        if (r->op == CMD_CALL && depth < 8) {
            const uint64_t *h = (const uint64_t *)r->extra;
            for (uint64_t i = 0; i < r->x[0]; i++) snap_add(s, h[i], depth + 1);
        } else {
            if ((size_t)r->size > SIZE_MAX - s->n)
                FATAL("vk: command list copy size overflow\n");
            size_t need = s->n + (size_t)r->size;
            if (need > s->cap) {
                size_t grown = need > SIZE_MAX / 2 ? need : need * 2;
                if (grown < 0x10000) grown = 0x10000;
                s->cap = grown;
                s->b = snap_buf_grow(s->b, s->cap);
            }
            if (r->op == CMD_FENCE_SYNC && r->x[1] && s->nfence >= 0) {
                if (s->nfence < (int)(sizeof s->fence / sizeof *s->fence)) s->fence[s->nfence++] = s->n;
                else s->nfence = -1;
            } else if (r->op == CMD_CALL) {
                s->nfence = -1;  // (deeper than 8, copied as a record: its lists' fences aren't noted - walk it)
            }
            memcpy(s->b + s->n, r, r->size);
            s->n = need;
            if (s->hist) hist_note(r->op, r->size);
        }
        if (p > UINT64_MAX - r->size)
            FATAL("vk: command list address overflow\n");
        p += r->size;
    }
    FATAL("vk: command list traversal exceeded its record limit (possible cycle)\n");
}
static pthread_once_t cmd_hist_once = PTHREAD_ONCE_INIT;
static _Atomic int cmd_hist_enabled_value = -1;
static void cmd_hist_init(void) {
    const char *e = getenv("LARECOMP_CMD_HIST");
    int enabled = 0;
    if (e && *e) {
        errno = 0;
        char *end = NULL;
        long value = strtol(e, &end, 10);
        while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) end++;
        if (errno != ERANGE && end != e && end && !*end && (value == 0 || value == 1))
            enabled = (int)value;
        else
            LOG("[vk] invalid LARECOMP_CMD_HIST (expected 0 or 1); command history disabled\n");
    }
    atomic_store_explicit(&cmd_hist_enabled_value, enabled, memory_order_release);
}
static bool cmd_hist_enabled(void) {
    int enabled = atomic_load_explicit(&cmd_hist_enabled_value, memory_order_acquire);
    if (enabled < 0) {
        pthread_once(&cmd_hist_once, cmd_hist_init);
        enabled = atomic_load_explicit(&cmd_hist_enabled_value, memory_order_acquire);
    }
    return enabled != 0;
}
static uint8_t *snap_list(uint64_t handle, Snap *s) {
    s->hist = cmd_hist_enabled();
    bool pool = snap_pool_on();
    s->b = snap_buf_get(0x10000, pool);
    *(size_t *)(s->b - SNAP_HDR + sizeof(size_t)) = pool ? 1 : 0;
    s->cap = snap_cap(s->b);
    snap_add(s, handle, 0);
    if (s->n > SIZE_MAX - sizeof(CmdRec))
        FATAL("vk: command list terminator size overflow\n");
    size_t need = s->n + sizeof(CmdRec);
    if (need > s->cap) s->b = snap_buf_grow(s->b, s->cap = need);
    if (pool) {  // (the next list: about this one's size)
        pthread_mutex_lock(&snap_pool_lock);
        // Keep the reuse hint bounded; the actual list can still grow on demand.
        snap_hint = need >= SNAP_KEEP_MAX - SNAP_KEEP_MAX / 4 ? SNAP_KEEP_MAX : need + need / 4;
        pthread_mutex_unlock(&snap_pool_lock);
    }
    memset(s->b + s->n, 0, sizeof(CmdRec));  // CMD_END
    ((CmdRec *)(s->b + s->n))->size = sizeof(CmdRec);
    return s->b;
}

static pthread_once_t no_copy_once = PTHREAD_ONCE_INIT;
static _Atomic int no_copy_enabled = -1;
static void no_copy_init(void) {
    atomic_store_explicit(&no_copy_enabled, getenv("LARECOMP_NO_LIST_COPY") != NULL,
                          memory_order_release);
}
static bool no_list_copy(void) {
    int enabled = atomic_load_explicit(&no_copy_enabled, memory_order_acquire);
    if (enabled < 0) {
        pthread_once(&no_copy_once, no_copy_init);
        enabled = atomic_load_explicit(&no_copy_enabled, memory_order_acquire);
    }
    return enabled != 0;
}

void vk_async_execute(uint64_t handle) {
    Snap s = {0};
    uint8_t *copy = no_list_copy() ? NULL : snap_list(handle, &s);
    if (copy) handle = (uint64_t)(uintptr_t)copy;
    {
        static _Atomic uint64_t lists;
        if (copy && s.hist) {
            uint64_t k = atomic_fetch_add_explicit(&lists, 1, memory_order_relaxed) + 1;
            if (!(k % 3000)) hist_report(3000);
        }
    }
    pthread_mutex_lock(&p_lock);
    pthread_mutex_lock(&q_lock);
    uint64_t next = q_tail + 1;  // (the id the push gets: the list's fences carry it before the render thread sees them)
    pthread_mutex_unlock(&q_lock);
    if (copy && s.nfence >= 0)
        for (int i = 0; i < s.nfence; i++) mark_fence((const CmdRec *)(copy + s.fence[i]), next);
    else mark_fences(handle, next, 0);
    push(REQ_EXEC, handle, copy);  // (the render thread frees the copy once run)
    pthread_mutex_unlock(&p_lock);
}

void vk_async_present(NvnTexture *t) {
    pthread_mutex_lock(&p_lock);
    uint64_t asked = plat_now_ns();
    if (g_benchmark) bench_handoff(asked);
    push(REQ_PRESENT, asked, t);  // (a: when the game handed it over: device.c vsync_update)
    pthread_mutex_unlock(&p_lock);
}

// fn(arg) in order with the requests queued so far: by the render thread after them (it frees arg after), or right
// here when it has nothing left to run (arg freed here too). The game's writes into state the render thread reads
// while translating - a texture pool slot (objects.c register_texture) - without waiting for it to catch up.
void vk_async_call(void (*fn)(void *), void *arg) {
    pthread_mutex_lock(&p_lock);
    pthread_mutex_lock(&q_lock);
    bool idle = !atomic_load_explicit(&g_vk_render_started, memory_order_acquire) || q_done == q_tail;
    pthread_mutex_unlock(&q_lock);
    if (idle || vk_async_is_render_thread()) {
        fn(arg);
        free(arg);
    } else {
        push(REQ_CALL, (uint64_t)(uintptr_t)fn, arg);
    }
    pthread_mutex_unlock(&p_lock);
}

uint64_t vk_async_fence(uint64_t guest_sync) {
    pthread_mutex_lock(&p_lock);
    uint64_t id = push(REQ_FENCE, guest_sync, NULL);
    pthread_mutex_unlock(&p_lock);
    return id;
}
#else
typedef int vk_async_unused;  // (Android only)
#endif
