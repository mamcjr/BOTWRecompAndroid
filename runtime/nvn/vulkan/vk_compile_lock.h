// One pipeline compile at a time, for Arm's older drivers (from TOTKDroid #258; taken in device.c, around vkCreate*Pipelines).
// Off unless LARECOMP_COMPILE_LOCK=1, on any driver: BOTW never crashed in that compiler in our runs, and with the lock its
// first entry with an empty cache showed black and white silhouettes for 13 s after the fade-in (2026-12-28).
//
// Arm's shader compiler (libGLES_mali.so, cmpbe_v2_compile_multiple_shaders) holds a lock of its own while it compiles
// a pipeline's stages, but frees what they left after it lets go of it, and compiles a single stage (every compute
// shader) without it. TOTKDroid crashed in there on a Redmi Note 12 Pro+ (Mali-G68, r32p1) with empty shader caches,
// several threads building pipelines: 6 of 25 runs of 2 min. With one vkCreate*Pipelines at a time: 0 of 20 (2026-12-28).
//
// With one at a time the order counts. Whoever came first, BOTW's first minute in the world on that phone had 22 s of waits
// instead of 7, one frame of 6.4 s, and a scene that filled in 40 s instead of 15: eight compute shaders of 2-3 s each stood
// between its pipelines. So the ranks below (with them: 7 s of waits, a scene in 21 s, but its effects' particles at 46 s
// instead of 20 and a frame of up to 2.9 s, a draw's build behind a compute shader's; those compute shaders are compiled on the
// start screen now, romfs_precompile.c effect_compute_fn): the best one in line goes next, and
// - a worse one doesn't start for a moment after a better one's end (`grace_ns`, 10 of them for a compute shader): the next of
//   those is often milliseconds away;
// - a compute shader that has stood for `patience_ns` goes with the scene's pipelines, or it could wait for ever;
// - one worker at most is at the compute shaders (exec.c compute_queue), or they would all stand in line with them;
// - a queued one that a draw comes to wait for is a waited one from then on (vk_compile_want);
// - the one in the driver goes to the fast cores while a draw waits (`hurry`; 6 of that phone's 8 are slow ones).
//
// A compile that doesn't come back holds the others for `limit_ns` only, less than a draw waits for its own build (10 s,
// exec.c build_wait_max_ns: past that its shader counts as stuck): then the next one starts beside it. The compute shaders
// behind a hung one of theirs stay unmade, though (exec.c build_compute_line).
//
// The queue itself is here for tools/test_compile_lock.c.
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

enum {
    VK_COMPILE_WAITED,   // a draw waits for it
    VK_COMPILE_BODY,     // Link's and the enemies' damage variants (hit_warm.inc): some 50, 60 ms each, and a hit can come soon
    VK_COMPILE_QUEUED,   // a pipeline of the scene: its draws are skipped meanwhile
    VK_COMPILE_COMPUTE,  // a compute shader: an effect's particles
    VK_COMPILE_AHEAD,    // the rest made ahead, on the warm lane
    VK_COMPILE_RANKS
};

bool vk_compile_lock_on(void);
extern _Thread_local const void *vk_compile_job;  // the queued job this thread runs; NULL: its compiles are waited for
extern _Thread_local int vk_compile_rank;         // the rank of what it compiles then (a compute shader: VK_COMPILE_COMPUTE)
void vk_compile_wait_for(const void *job);  // render thread: it waits for that queued job (NULL: no longer)
void vk_compile_hurry(int tid, bool on);    // (exec.c) that thread to the fast cores / back to all of them
void vk_compile_standing(bool in_line);     // (exec.c) this thread stands in line / no more: not a stuck job (watchdog.c)

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    uint64_t running, last;  // the compile in the driver (0: none) and the last one let in, by number
    uint64_t since;          // when `running` started
    int tid;                 // its thread, if it is a queued one (0: a waited one)
    bool hurried;
    int line[VK_COMPILE_RANKS];        // how many of each rank stand in line
    uint64_t ended[VK_COMPILE_RANKS];  // when the last of each ended
    const void *want;        // the queued job the render thread waits for
    uint64_t limit_ns, grace_ns, patience_ns;
    void (*hurry)(int tid, bool on);
} VkCompileLock;
#define VK_COMPILE_LOCK_INIT(limit, grace, patience, hurry) \
    {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0, 0, false, {0}, {0}, NULL, (limit), (grace), (patience), (hurry)}

static inline uint64_t vk_compile_clock(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static inline void vk_compile_hurry_locked(VkCompileLock *l) {
    if (!l->running || !l->tid || l->hurried || !l->hurry) return;
    l->hurried = true;
    l->hurry(l->tid, true);
}

// job: the queued job it is for, NULL for one a draw waits for. rank: a queued one's. tid: this thread. Returns the compile's
// number, for vk_compile_leave.
static inline uint64_t vk_compile_enter(VkCompileLock *l, const void *job, int rank, int tid) {
    pthread_mutex_lock(&l->m);
    int in = -1, r;
    const uint64_t t0 = vk_compile_clock();
    for (;;) {
        uint64_t now = vk_compile_clock(), left = 250000000;  // (woken by vk_compile_leave; the timeout is for the limit)
        if (rank == VK_COMPILE_COMPUTE && now - t0 >= l->patience_ns) rank = VK_COMPILE_QUEUED;
        r = !job || job == l->want ? VK_COMPILE_WAITED : rank;
        if (r != in) {
            if (in >= 0) l->line[in]--;
            l->line[in = r]++;
        }
        bool wait = l->running && now - l->since < l->limit_ns;
        if (wait && r == VK_COMPILE_WAITED) vk_compile_hurry_locked(l);
        const uint64_t grace = l->grace_ns * (r == VK_COMPILE_COMPUTE ? 10 : 1);
        for (int b = 0; b < r; b++) {
            if (l->line[b]) { wait = true; continue; }
            if (b == VK_COMPILE_BODY && r == VK_COMPILE_QUEUED) continue;  // (the scene goes on between two of those)
            uint64_t dt = now - l->ended[b];
            if (dt >= grace) continue;
            if (!wait || grace - dt < left) left = grace - dt;
            wait = true;
        }
        if (!wait) break;
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += (long)(left < 250000000 ? left : 250000000);
        if (until.tv_nsec >= 1000000000L) until.tv_sec++, until.tv_nsec -= 1000000000L;
        pthread_cond_timedwait(&l->c, &l->m, &until);
    }
    l->line[r]--;
    if (l->running && l->hurried) l->hurry(l->tid, false);  // (past the limit: it gives the fast core back)
    uint64_t n = l->running = ++l->last;
    l->since = vk_compile_clock();
    l->tid = job ? tid : 0;
    l->hurried = false;
    if (r == VK_COMPILE_WAITED) vk_compile_hurry_locked(l);
    pthread_mutex_unlock(&l->m);
    return n;
}

static inline void vk_compile_leave(VkCompileLock *l, uint64_t n, const void *job, int rank, int tid) {
    pthread_mutex_lock(&l->m);
    l->ended[!job || job == l->want ? VK_COMPILE_WAITED : rank] = vk_compile_clock();
    if (l->running == n) {  // (else it ran past the limit and another took its place)
        l->running = 0;
        if (l->hurried) l->hurry(tid, false);
    }
    pthread_cond_broadcast(&l->c);
    pthread_mutex_unlock(&l->m);
}

static inline void vk_compile_want(VkCompileLock *l, const void *job) {
    pthread_mutex_lock(&l->m);
    l->want = job;
    if (job) vk_compile_hurry_locked(l);  // (that one, or the one it stands behind)
    pthread_cond_broadcast(&l->c);
    pthread_mutex_unlock(&l->m);
}
