// Policy and persistent worker pool for parallel CPU BC1-BC7 / BC1->ASTC texture decoding on BC-less GPUs.
// Included from runtime/nvn/vulkan/textures.c and tools/test_bc_parallel.c.
#pragma once

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#if !defined(VK_VERSION_1_0)
#include <vulkan/vulkan_core.h>
#endif

#ifdef __ANDROID__
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

enum {
    VK_BC_PARALLEL_DEFAULT_THREADS = 4,
    VK_BC_PARALLEL_MAX_THREADS = 8,
};

static inline int vk_bc_parallel_threads(const char *env_val, bool no_env, bool cpu_bc_device, int default_threads,
                                         bool *from_env) {
    if (from_env) *from_env = false;
    if (no_env) return 1;
    if (default_threads < 1) default_threads = 1;
    if (default_threads > VK_BC_PARALLEL_MAX_THREADS) default_threads = VK_BC_PARALLEL_MAX_THREADS;
    int def = cpu_bc_device ? default_threads : 1;
    if (env_val && *env_val) {
        char *end = NULL;
        errno = 0;
        long n = strtol(env_val, &end, 10);
        if (end == env_val) return def;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
        if (*end != '\0') return def;
        if (from_env) *from_env = true;
        if (errno == ERANGE) return n == LONG_MIN ? 1 : VK_BC_PARALLEL_MAX_THREADS;
        if (n <= 1) return 1;
        if (n > VK_BC_PARALLEL_MAX_THREADS) return VK_BC_PARALLEL_MAX_THREADS;
        return (int)n;
    }
    return def;
}

static inline bool vk_bc_parallel_should_split(VkFormat bc, uint32_t wb, uint32_t hb, bool is_astc, int threads) {
    if (threads <= 1 || wb == 0 || hb == 0) return false;
    uint64_t blocks = (uint64_t)wb * hb;
    if (is_astc) return blocks >= 4096;
    bool heavy = bc == VK_FORMAT_BC6H_UFLOAT_BLOCK || bc == VK_FORMAT_BC6H_SFLOAT_BLOCK ||
                 bc == VK_FORMAT_BC7_UNORM_BLOCK || bc == VK_FORMAT_BC7_SRGB_BLOCK;
    if (heavy) return blocks >= 512 && hb >= 4;
    return blocks >= 2048 && hb >= 4;
}

static inline uint32_t vk_bc_chunk_size(uint32_t total, int threads, uint32_t min_chunk) {
    if (total == 0) return 0;
    if (min_chunk == 0) min_chunk = 1;
    if (threads <= 1) return total;
    uint64_t target = (uint64_t)(uint32_t)threads * 16u;
    uint32_t chunk = (uint32_t)(((uint64_t)total + target - 1u) / target);
    if (chunk < min_chunk) chunk = min_chunk;
    if (chunk > total) chunk = total;
    return chunk;
}

static inline int vk_bc_popcount64(uint64_t v) {
    int c = 0;
    for (; v; v &= v - 1) c++;
    return c;
}

static inline int vk_bc_default_threads(const long *mhz, int n, uint64_t allowed_mask) {
    if (!mhz || n <= 0) return VK_BC_PARALLEL_DEFAULT_THREADS;
    if (n > 64) n = 64;
    long min_mhz = LONG_MAX, max_mhz = 0;
    int n_allowed = 0;
    for (int c = 0; c < n; c++) {
        if (!(allowed_mask & (1ull << c)) || mhz[c] <= 0) continue;
        if (mhz[c] < min_mhz) min_mhz = mhz[c];
        if (mhz[c] > max_mhz) max_mhz = mhz[c];
        n_allowed++;
    }
    if (n_allowed == 0) {
        uint64_t valid = n == 64 ? allowed_mask : (allowed_mask & ((1ull << n) - 1ull));
        int bits = vk_bc_popcount64(valid);
        return (bits > 0 && bits < VK_BC_PARALLEL_DEFAULT_THREADS) ? bits : VK_BC_PARALLEL_DEFAULT_THREADS;
    }
    if (min_mhz >= max_mhz)
        return n_allowed < VK_BC_PARALLEL_DEFAULT_THREADS ? n_allowed : VK_BC_PARALLEL_DEFAULT_THREADS;
    int n_fast = 0;
    for (int c = 0; c < n; c++) {
        if ((allowed_mask & (1ull << c)) && mhz[c] > min_mhz) n_fast++;
    }
    if (n_fast < 2)
        return n_allowed < VK_BC_PARALLEL_DEFAULT_THREADS ? n_allowed : VK_BC_PARALLEL_DEFAULT_THREADS;
    return n_fast < VK_BC_PARALLEL_DEFAULT_THREADS ? n_fast : VK_BC_PARALLEL_DEFAULT_THREADS;
}

static inline uint64_t vk_bc_select_fast_cpus(const long *mhz, int n, uint64_t allowed_mask, int threads) {
    if (!mhz || n <= 0) return 0;
    if (n > 64) n = 64;
    long min_mhz = LONG_MAX, max_mhz = 0;
    int n_allowed = 0;
    for (int c = 0; c < n; c++) {
        if (!(allowed_mask & (1ull << c)) || mhz[c] <= 0) continue;
        if (mhz[c] < min_mhz) min_mhz = mhz[c];
        if (mhz[c] > max_mhz) max_mhz = mhz[c];
        n_allowed++;
    }
    if (n_allowed < 4 || min_mhz >= max_mhz) return 0;
    uint64_t fast = 0;
    int n_fast = 0;
    for (int c = 0; c < n; c++) {
        if ((allowed_mask & (1ull << c)) && mhz[c] > min_mhz) {
            fast |= 1ull << c;
            n_fast++;
        }
    }
    return (n_fast >= 2 && n_fast >= threads) ? fast : 0;
}

#if defined(__ANDROID__) && defined(__ELF__)
extern void plat_thread_unpin(void) __attribute__((weak));
extern bool plat_worker_thread_pin(void) __attribute__((weak));
extern int plat_cpu_affinity_mode(void) __attribute__((weak));
extern uint64_t plat_cpu_role_mask(int role) __attribute__((weak));
extern uint64_t plat_cpu_all_cores_mask(void) __attribute__((weak));
extern uint32_t plat_cpu_affinity_epoch(void) __attribute__((weak));
#endif
#ifdef __ANDROID__

static inline bool vk_bc_read_affinity_mask(pid_t pid, uint64_t *mask_out) {
    unsigned long allowed[16] = {0};
    if (syscall(__NR_sched_getaffinity, pid, sizeof allowed, allowed) < 0) return false;
    if (sizeof(unsigned long) == 8) {
        for (size_t i = 1; i < sizeof allowed / sizeof allowed[0]; i++) {
            if (allowed[i] != 0) return false;
        }
        *mask_out = (uint64_t)allowed[0];
    } else {
        for (size_t i = 2; i < sizeof allowed / sizeof allowed[0]; i++) {
            if (allowed[i] != 0) return false;
        }
        *mask_out = (uint64_t)allowed[0] | ((uint64_t)allowed[1] << 32);
    }
    return true;
}

static inline uint64_t vk_bc_effective_affinity(uint64_t *cur_out) {
    uint64_t mask = 0;
    if (!vk_bc_read_affinity_mask(0, &mask)) return 0;
    if (cur_out) *cur_out = mask;
    // Recover wider process cpuset if render thread was pinned without modifying android.c (strict superset check).
    uint64_t pid_mask = 0;
    if (vk_bc_read_affinity_mask(getpid(), &pid_mask) &&
        (pid_mask & mask) == mask && pid_mask != mask) {
        mask = pid_mask;
    }
    return mask;
}

static inline void vk_bc_read_max_freqs(uint64_t allowed_mask, long mhz[64]) {
    for (int c = 0; c < 64; c++) {
        mhz[c] = 0;
        if (!(allowed_mask & (1ull << c))) continue;
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        if (fscanf(f, "%ld", &mhz[c]) != 1) mhz[c] = 0;
        fclose(f);
    }
}
#endif

static inline int vk_bc_detect_default_threads(void) {
#ifdef __ANDROID__
    uint64_t allowed_mask = vk_bc_effective_affinity(NULL);
    if (!allowed_mask) return VK_BC_PARALLEL_DEFAULT_THREADS;
    long mhz[64];
    vk_bc_read_max_freqs(allowed_mask, mhz);
    return vk_bc_default_threads(mhz, 64, allowed_mask);
#else
    return VK_BC_PARALLEL_DEFAULT_THREADS;
#endif
}

static inline bool vk_bc_fast_pin_enabled(void) {
    const char *e = getenv("LARECOMP_BC_FAST_PIN");
    return !e || atoi(e) != 0;
}

#ifdef __ANDROID__
static inline void vk_bc_set_affinity_tid(pid_t tid, uint64_t mask) {
    if (!mask) return;
    unsigned long amask[16] = {0};
    if (sizeof(unsigned long) == 8) {
        amask[0] = (unsigned long)mask;
    } else {
        amask[0] = (unsigned long)(uint32_t)mask;
        amask[1] = (unsigned long)(uint32_t)(mask >> 32);
    }
    syscall(__NR_sched_setaffinity, tid, sizeof amask, amask);
}

static inline void vk_bc_set_affinity(uint64_t mask) { vk_bc_set_affinity_tid(0, mask); }

static inline uint64_t vk_bc_capture_fast_mask(int threads) {
    if (plat_cpu_affinity_mode && plat_cpu_role_mask) {
        int m = plat_cpu_affinity_mode();
        if (m == 4) {
            uint64_t x4_mask = plat_cpu_role_mask(3 /* PLAT_CPU_ROLE_GUEST_HOT */);
            if (x4_mask) return x4_mask;
        }
    }
    uint64_t allowed_mask = vk_bc_effective_affinity(NULL);
    if (!allowed_mask) return 0;
    long mhz[64];
    vk_bc_read_max_freqs(allowed_mask, mhz);
    return vk_bc_select_fast_cpus(mhz, 64, allowed_mask, threads);
}
#endif

static inline void vk_bc_worker_setup(int threads) {
#ifdef __ANDROID__
    prctl(PR_SET_NAME, "vk-bc", 0, 0, 0);
    if (plat_worker_thread_pin) {
        if (plat_worker_thread_pin()) return;
    } else if (plat_thread_unpin) {
        plat_thread_unpin();
    }
    uint64_t cur_mask = 0;
    uint64_t allowed_mask = vk_bc_effective_affinity(&cur_mask);
    if (!allowed_mask) return;
    long mhz[64];
    vk_bc_read_max_freqs(allowed_mask, mhz);
    uint64_t fast = vk_bc_select_fast_cpus(mhz, 64, allowed_mask, threads);
    uint64_t target = fast ? fast : (allowed_mask != cur_mask ? allowed_mask : 0);
    if (target && target != cur_mask) vk_bc_set_affinity(target);
#else
    (void)threads;
#endif
}

typedef void (*VkBcTaskFn)(void *ctx, uint32_t start, uint32_t count);

typedef struct VkBcPool VkBcPool;

typedef struct {
    VkBcPool *pool;
    int id;
    uint64_t start_gen;
    int threads;
} VkBcWorkerArg;

// Persistent worker pool for CPU BC texture decode; caller invokes vk_bc_pool_run from a single owner thread.
struct VkBcPool {
    pthread_mutex_t mu;
    pthread_cond_t work_cv;
    pthread_cond_t done_cv;
    bool init;
    bool init_failed;
    bool spawn_failed;
    bool stop;
    int nworkers;
    int threads;
    uint64_t gen;
    int remaining;
    _Atomic uint64_t next;
    uint32_t chunk;
    VkBcTaskFn fn;
    void *ctx;
    uint32_t total;
    pthread_t th[VK_BC_PARALLEL_MAX_THREADS - 1];
    VkBcWorkerArg warg[VK_BC_PARALLEL_MAX_THREADS - 1];
#ifdef __ANDROID__
    pid_t wtid[VK_BC_PARALLEL_MAX_THREADS - 1];
    bool wready[VK_BC_PARALLEL_MAX_THREADS - 1];
    uint64_t wrest_mask[VK_BC_PARALLEL_MAX_THREADS - 1];
    uint64_t fast_mask;
    bool fast_cfg_ready;
    int fast_threads;
    int aff_mode;
    uint32_t aff_epoch;
#endif
};

static inline void vk_bc_pool_drain(VkBcPool *p, VkBcTaskFn fn, void *ctx, uint32_t total, uint32_t chunk) {
    for (;;) {
        uint64_t s = atomic_fetch_add_explicit(&p->next, chunk, memory_order_relaxed);
        if (s >= (uint64_t)total) break;
        uint32_t c = (uint32_t)((uint64_t)total - s);
        if (c > chunk) c = chunk;
        fn(ctx, (uint32_t)s, c);
    }
}

static inline void *vk_bc_pool_worker(void *arg) {
    VkBcWorkerArg *wa = (VkBcWorkerArg *)arg;
    VkBcPool *p = wa->pool;
    int id = wa->id;
    uint64_t seen = wa->start_gen;
    vk_bc_worker_setup(wa->threads);
    pthread_mutex_lock(&p->mu);
#ifdef __ANDROID__
    p->wtid[id - 1] = (pid_t)syscall(__NR_gettid);
    uint64_t my_rest = 0;
    if (vk_bc_read_affinity_mask(0, &my_rest)) p->wrest_mask[id - 1] = my_rest;
    p->wready[id - 1] = true;
    pthread_cond_signal(&p->done_cv);
#endif
    for (;;) {
        while (!p->stop && p->gen == seen) pthread_cond_wait(&p->work_cv, &p->mu);
        if (p->stop) break;
        seen = p->gen;
        if (id >= p->threads) continue;
        VkBcTaskFn fn = p->fn;
        void *ctx = p->ctx;
        uint32_t total = p->total;
        uint32_t chunk = p->chunk;
        pthread_mutex_unlock(&p->mu);

        vk_bc_pool_drain(p, fn, ctx, total, chunk);

        pthread_mutex_lock(&p->mu);
        if (--p->remaining == 0) pthread_cond_signal(&p->done_cv);
    }
    pthread_mutex_unlock(&p->mu);
    return NULL;
}

static inline void vk_bc_pool_run(VkBcPool *p, VkBcTaskFn fn, void *ctx, uint32_t total, uint32_t min_chunk,
                                  int threads) {
    if (!fn || total == 0) return;
    if (threads > VK_BC_PARALLEL_MAX_THREADS) threads = VK_BC_PARALLEL_MAX_THREADS;
    if (!p || p->init_failed || threads <= 1 || total <= 1) {
        fn(ctx, 0, total);
        return;
    }
    if (!p->init) {
        if (pthread_mutex_init(&p->mu, NULL) != 0) {
            p->init_failed = true;
            fn(ctx, 0, total);
            return;
        }
        if (pthread_cond_init(&p->work_cv, NULL) != 0) {
            pthread_mutex_destroy(&p->mu);
            p->init_failed = true;
            fn(ctx, 0, total);
            return;
        }
        if (pthread_cond_init(&p->done_cv, NULL) != 0) {
            pthread_cond_destroy(&p->work_cv);
            pthread_mutex_destroy(&p->mu);
            p->init_failed = true;
            fn(ctx, 0, total);
            return;
        }
        p->init = true;
    }
    int want_workers = threads - 1;
    while (p->nworkers < want_workers && !p->spawn_failed) {
        int idx = p->nworkers;
        p->warg[idx] = (VkBcWorkerArg){.pool = p, .id = idx + 1, .start_gen = p->gen, .threads = threads};
        if (pthread_create(&p->th[idx], NULL, vk_bc_pool_worker, &p->warg[idx]) != 0) {
            p->spawn_failed = true;
            break;
        }
        p->nworkers++;
    }
    int active_threads = threads < p->nworkers + 1 ? threads : p->nworkers + 1;
    if (active_threads <= 1) {
        fn(ctx, 0, total);
        return;
    }
    uint32_t chunk = vk_bc_chunk_size(total, active_threads, min_chunk);
#ifdef __ANDROID__
    int cur_mode = plat_cpu_affinity_mode ? plat_cpu_affinity_mode() : 0;
    uint32_t cur_epoch = plat_cpu_affinity_epoch ? plat_cpu_affinity_epoch() : 0;
    bool epoch_changed = p->fast_cfg_ready && (cur_mode != p->aff_mode || cur_epoch != p->aff_epoch);
    if (!p->fast_cfg_ready || cur_mode != p->aff_mode || cur_epoch != p->aff_epoch || threads != p->fast_threads) {
        p->fast_mask = vk_bc_capture_fast_mask(threads);
        p->fast_threads = threads;
        p->aff_mode = cur_mode;
        p->aff_epoch = cur_epoch;
        p->fast_cfg_ready = true;
    }
#endif

    pthread_mutex_lock(&p->mu);
#ifdef __ANDROID__
    while (!p->stop) {
        bool all_ready = true;
        for (int i = 0; i < active_threads - 1; i++) {
            if (!p->wready[i]) {
                all_ready = false;
                break;
            }
        }
        if (all_ready) break;
        pthread_cond_wait(&p->done_cv, &p->mu);
    }
    if (epoch_changed) {
        uint64_t role_rest = plat_cpu_role_mask ? plat_cpu_role_mask(4 /* PLAT_CPU_ROLE_WORKER */) : 0;
        if (!role_rest && plat_cpu_all_cores_mask) role_rest = plat_cpu_all_cores_mask();
        for (int i = 0; i < p->nworkers; i++) {
            if (!p->wready[i]) continue;
            if (role_rest) p->wrest_mask[i] = role_rest;
            else if (p->wtid[i] > 0) {
                uint64_t cur = 0;
                if (vk_bc_read_affinity_mask(p->wtid[i], &cur)) p->wrest_mask[i] = cur;
            }
            if (p->wtid[i] > 0 && p->wrest_mask[i] && i >= active_threads - 1)
                vk_bc_set_affinity_tid(p->wtid[i], p->wrest_mask[i]);
        }
    }
    bool boosted = vk_bc_fast_pin_enabled() && p->fast_mask != 0;
    if (boosted) {
        for (int i = 0; i < active_threads - 1; i++) {
            if (p->wtid[i] > 0 && (epoch_changed || p->wrest_mask[i] != p->fast_mask))
                vk_bc_set_affinity_tid(p->wtid[i], p->fast_mask);
        }
    } else if (epoch_changed) {
        for (int i = 0; i < active_threads - 1; i++) {
            if (p->wtid[i] > 0 && p->wrest_mask[i])
                vk_bc_set_affinity_tid(p->wtid[i], p->wrest_mask[i]);
        }
    }
#endif
    p->fn = fn;
    p->ctx = ctx;
    p->total = total;
    p->chunk = chunk;
    p->threads = active_threads;
    p->remaining = active_threads - 1;
    atomic_store_explicit(&p->next, 0, memory_order_relaxed);
    p->gen++;
    pthread_cond_broadcast(&p->work_cv);
    pthread_mutex_unlock(&p->mu);

    vk_bc_pool_drain(p, fn, ctx, total, chunk);

    pthread_mutex_lock(&p->mu);
    while (p->remaining > 0) pthread_cond_wait(&p->done_cv, &p->mu);
    pthread_mutex_unlock(&p->mu);
#ifdef __ANDROID__
    if (boosted) {
        for (int i = 0; i < active_threads - 1; i++) {
            if (p->wtid[i] > 0 && p->wrest_mask[i] && p->wrest_mask[i] != p->fast_mask)
                vk_bc_set_affinity_tid(p->wtid[i], p->wrest_mask[i]);
        }
    }
#endif
}

static inline void vk_bc_pool_destroy(VkBcPool *p) {
    if (!p) return;
    if (p->init) {
        pthread_mutex_lock(&p->mu);
        p->stop = true;
        pthread_cond_broadcast(&p->work_cv);
        pthread_mutex_unlock(&p->mu);
        for (int i = 0; i < p->nworkers; i++) pthread_join(p->th[i], NULL);
        pthread_cond_destroy(&p->work_cv);
        pthread_cond_destroy(&p->done_cv);
        pthread_mutex_destroy(&p->mu);
    }
    *p = (VkBcPool){0};
}
