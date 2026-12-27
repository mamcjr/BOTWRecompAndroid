// Standalone host/Bionic unit test for runtime/platform/cpu_topo.h + live sysfs & pthread inheritance check.
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef __ANDROID__
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#endif

#include "../runtime/platform/cpu_topo.h"

static void test_dimensity_9400_plus_capacity(void) {
    // SM-X730 sysfs cpu_capacity: 4x A720 (502,502,502,472) + 3x X4 (880) + 1x X925 (1024)
    const uint32_t cap[8] = {502, 502, 502, 472, 880, 880, 880, 1024};
    const long khz[8] = {2400000, 2400000, 2400000, 2400000, 3300000, 3300000, 3300000, 3730000};
    PlatCpuTopo t;
    plat_cpu_topo_classify(cap, khz, 8, 0xFFull, &t);

    assert(t.valid);
    assert(t.used_capacity);
    assert(t.allowed_mask == 0xFFull);
    assert(t.little_mask == 0x0Full && t.n_little == 4);
    assert(t.big_mask == 0xF0ull && t.n_big == 4);
    assert(t.mid_big_mask == 0x70ull && t.n_mid_big == 3);
    assert(t.prime_mask == 0x80ull && t.n_prime == 1);

    // Off (mode 0) must return 0 (no-op) for every role.
    assert(plat_cpu_topo_mask_for_role(&t, 0, PLAT_CPU_ROLE_RENDER) == 0);
    assert(plat_cpu_topo_mask_for_role(&t, 0, PLAT_CPU_ROLE_WORKER) == 0);

    // Cluster mode (1): hot threads share 4-7, workers bound strictly to 0-3 (never single-core {7}).
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_RENDER) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_PRESENT) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_GUEST_HOT) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_WORKER) == 0x0Full);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_ALL) == 0xFFull);

    // Split mode (2): render/present stay 4-7 (non-parkable X4 fallback), hot guests 4-6, workers 0-3.
    assert(plat_cpu_topo_mask_for_role(&t, 2, PLAT_CPU_ROLE_RENDER) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 2, PLAT_CPU_ROLE_PRESENT) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 2, PLAT_CPU_ROLE_GUEST_HOT) == 0x70ull);
    assert(plat_cpu_topo_mask_for_role(&t, 2, PLAT_CPU_ROLE_WORKER) == 0x0Full);

    // Render+Workers mode (3): render/present 4-7, workers 0-3, guests unpinned (0).
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_RENDER) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_PRESENT) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_GUEST_HOT) == 0);
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_WORKER) == 0x0Full);

    // Never output a 1-core prime mask standalone in modes 0..3.
    for (int m = 0; m <= 3; m++) {
        for (int r = 0; r <= PLAT_CPU_ROLE_AUX; r++) {
            uint64_t mask = plat_cpu_topo_mask_for_role(&t, m, r);
            assert(mask != 0x80ull);
        }
    }

    // Opt-in X925 solo mode (mode 4): X925 exclusive to render, X4s to present/hot guests, A720s to workers & aux.
    assert(plat_cpu_topo_supports_x925_solo(&t));
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_RENDER) == 0x80ull);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_PRESENT) == 0x70ull);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_GUEST_HOT) == 0x70ull);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_WORKER) == 0x0Full);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_AUX) == 0x0Full);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_ALL) == 0xFFull);

    // Asymmetric big-cluster split (modes 5 & 6): render pair {6,7} (survives cpu7 park on cpu6),
    // guest pair {4,5}, workers {0..3}, aux/demoted capped to {0..5} (0x3F, zero overlap with render pair).
    assert(t.render_pair_mask == 0xC0ull && t.n_render_pair == 2);
    assert(t.guest_pair_mask == 0x30ull && t.n_guest_pair == 2);
}

static void test_dimensity_9500_mt6993_capacity(void) {
    // OPPO PLG110 (MT6993) sysfs: 4x C1-Pro (460,460,477,460) + 3x C1-Premium (871) + 1x C1-Ultra (1024), shared L3.
    const uint32_t cap[8] = {460, 460, 477, 460, 871, 871, 871, 1024};
    const long khz[8] = {2700000, 2700000, 2700000, 2700000, 3500000, 3500000, 3500000, 4210000};
    PlatCpuTopo t;
    plat_cpu_topo_classify_cache(cap, khz, 1, 8, 0xFFull, &t);

    assert(t.valid && !t.dual_6plus2 && t.used_capacity);
    assert(t.little_mask == 0x0Full && t.n_little == 4);
    assert(t.big_mask == 0xF0ull && t.n_big == 4);
    assert(t.mid_big_mask == 0x70ull && t.n_mid_big == 3);
    assert(t.prime_mask == 0x80ull && t.n_prime == 1);
    assert(t.worker_mask == 0x0Full && t.guest_hot_mask == 0xF0ull);
    // Cluster mode (1) used for both 40 and 60 FPS on Mali 4+3+1 SoCs.
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_RENDER) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_PRESENT) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_GUEST_HOT) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_WORKER) == 0x0Full);
}

static void test_max_freq_fallback(void) {
    const uint32_t cap[8] = {0};
    const long khz[8] = {2400000, 2400000, 2400000, 2400000, 3300000, 3300000, 3300000, 3730000};
    PlatCpuTopo t;
    plat_cpu_topo_classify(cap, khz, 8, 0xFFull, &t);

    assert(t.valid);
    assert(!t.used_capacity);
    assert(t.little_mask == 0x0Full);
    assert(t.big_mask == 0xF0ull);
    assert(t.mid_big_mask == 0x70ull);
}

static void test_sd8_gen3_and_invalid_topologies(void) {
    // Snapdragon 8 Gen 3: 2 little + 5 big + 1 prime -> valid=true
    const uint32_t cap_8g3[8] = {380, 380, 720, 720, 720, 810, 810, 1024};
    PlatCpuTopo t;
    plat_cpu_topo_classify(cap_8g3, NULL, 8, 0xFFull, &t);
    assert(t.valid);
    assert(t.little_mask == 0x03ull && t.n_little == 2);
    assert(t.big_mask == 0xFCull && t.n_big == 6);

    // Snapdragon 8 Elite (SM8750 Oryon 6+2 L2-only dual-cluster: shared_l3 == 0 -> valid=true)
    const uint32_t cap_8e[8] = {792, 792, 792, 792, 792, 792, 1024, 1024};
    plat_cpu_topo_classify_cache(cap_8e, NULL, 0, 8, 0xFFull, &t);
    assert(t.valid && t.dual_6plus2);
    assert(t.little_mask == 0x3Full && t.n_little == 6);
    assert(t.big_mask == 0xC0ull && t.n_big == 2);
    assert(t.prime_mask == 0xC0ull && t.n_prime == 2);
    assert(t.worker_mask == 0x03ull && t.n_worker == 2);
    assert(t.guest_hot_mask == 0x3Cull && t.n_guest_hot == 4);
    assert(plat_cpu_topo_mask_for_role(&t, 0, PLAT_CPU_ROLE_RENDER) == 0);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_RENDER) == 0xC0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_PRESENT) == 0x3Cull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_GUEST_HOT) == 0x3Cull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_WORKER) == 0x03ull);
    assert(plat_cpu_topo_mask_for_role(&t, 2, PLAT_CPU_ROLE_PRESENT) == 0x3Cull);
    assert(plat_cpu_topo_mask_for_role(&t, 2, PLAT_CPU_ROLE_GUEST_HOT) == 0x3Cull);
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_RENDER) == 0xC0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_PRESENT) == 0);
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_GUEST_HOT) == 0);
    assert(plat_cpu_topo_mask_for_role(&t, 3, PLAT_CPU_ROLE_WORKER) == 0x03ull);
    assert(!plat_cpu_topo_supports_x925_solo(&t));
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_RENDER) == 0xC0ull);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_PRESENT) == 0x3Cull);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_AUX) == 0xFFull);

    // Shared-L3 6+2 (e.g. Snapdragon 695: 6x A55 + 2x A78 with shared L3) and unknown-L3 must fail closed.
    plat_cpu_topo_classify_cache(cap_8e, NULL, 1, 8, 0xFFull, &t);
    assert(!t.valid && !t.dual_6plus2);
    plat_cpu_topo_classify_cache(cap_8e, NULL, -1, 8, 0xFFull, &t);
    assert(!t.valid && !t.dual_6plus2);

    // 4+4 big.LITTLE -> valid=true; 4+2 / 2+6 (shared L3) -> valid=false; 10-core 1+2+3+4 -> valid=true
    const uint32_t cap_4p4[8] = {400, 400, 400, 400, 900, 900, 900, 900};
    plat_cpu_topo_classify_cache(cap_4p4, NULL, 1, 8, 0xFFull, &t);
    assert(t.valid && !t.dual_6plus2 && t.little_mask == 0x0Full && t.big_mask == 0xF0ull);
    assert(!plat_cpu_topo_supports_x925_solo(&t));
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_RENDER) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_AUX) == 0xFFull);

    const uint32_t cap_4p2[6] = {400, 400, 400, 400, 900, 900};
    plat_cpu_topo_classify_cache(cap_4p2, NULL, 1, 6, 0x3Full, &t);
    assert(!t.valid);

    const uint32_t cap_10[10] = {300, 300, 300, 300, 650, 650, 650, 880, 880, 1024};
    plat_cpu_topo_classify_cache(cap_10, NULL, 1, 10, 0x3FFull, &t);
    assert(t.valid && t.n_little == 4 && t.n_big == 6 && t.n_mid_big == 5 && t.n_prime == 1);

    // Partial-zero cpu_capacity must fall back to max_khz while preserving full allowed_mask.
    const uint32_t cap_partial[8] = {500, 500, 500, 0, 880, 880, 880, 1024};
    const long khz_d9400[8] = {2400000, 2400000, 2400000, 2400000, 3300000, 3300000, 3300000, 3730000};
    plat_cpu_topo_classify_cache(cap_partial, khz_d9400, 1, 8, 0xFFull, &t);
    assert(t.valid && !t.used_capacity && t.allowed_mask == 0xFFull && t.n_allowed == 8);

    // Symmetric 8-core -> valid=false
    const long khz_sym[8] = {2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2000000, 2000000};
    plat_cpu_topo_classify(NULL, khz_sym, 8, 0xFFull, &t);
    assert(!t.valid);

    // Offlined prime cpu7 -> allowed 0x7F leaves 3 big cores < 4 -> valid=false (allowed_mask preserved)
    const uint32_t cap_d9400[8] = {502, 502, 502, 472, 880, 880, 880, 1024};
    plat_cpu_topo_classify(cap_d9400, NULL, 8, 0x7Full, &t);
    assert(!t.valid && t.allowed_mask == 0x7Full);

    // Unreadable/empty sysfs -> valid=false
    plat_cpu_topo_classify(NULL, NULL, 8, 0xFFull, &t);
    assert(!t.valid);
}

#ifdef __ANDROID__
typedef struct {
    uint64_t worker_mask;
    uint64_t readback_mask;
} ChildArg;

static void *worker_child_fn(void *p) {
    ChildArg *a = (ChildArg *)p;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        if (a->worker_mask & (1ull << c)) CPU_SET(c, &set);
    }
    assert(sched_setaffinity(0, sizeof set, &set) == 0);
    CPU_ZERO(&set);
    assert(sched_getaffinity(0, sizeof set, &set) == 0);
    uint64_t got = 0;
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        if (CPU_ISSET(c, &set)) got |= 1ull << c;
    }
    a->readback_mask = got;
    return NULL;
}

static void test_live_android_sysfs_and_child_isolation(void) {
    cpu_set_t proc_set;
    CPU_ZERO(&proc_set);
    assert(sched_getaffinity(getpid(), sizeof proc_set, &proc_set) == 0);
    uint64_t allowed = 0;
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        if (CPU_ISSET(c, &proc_set)) allowed |= 1ull << c;
    }

    uint32_t cap[64] = {0};
    long khz[64] = {0};
    int max_c = 0;
    bool any_l3 = false, all_l2 = (allowed != 0);
    for (int c = 0; c < 64; c++) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE *fc = fopen(path, "re");
        if (fc) {
            unsigned v = 0;
            if (fscanf(fc, "%u", &v) == 1) cap[c] = v;
            fclose(fc);
            if (c + 1 > max_c) max_c = c + 1;
        }
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *ff = fopen(path, "re");
        if (ff) {
            long v = 0;
            if (fscanf(ff, "%ld", &v) == 1) khz[c] = v;
            fclose(ff);
            if (c + 1 > max_c) max_c = c + 1;
        }
        if (allowed & (1ull << c)) {
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index3/level", c);
            FILE *fl3 = fopen(path, "re");
            if (fl3) { any_l3 = true; fclose(fl3); }
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index2/level", c);
            FILE *fl2 = fopen(path, "re");
            if (fl2) fclose(fl2);
            else all_l2 = false;
        }
    }
    int shared_l3 = any_l3 ? 1 : (all_l2 ? 0 : -1);

    PlatCpuTopo t;
    plat_cpu_topo_classify_cache(cap, khz, shared_l3, max_c, allowed, &t);
    printf("[live] valid=%d dual6p2=%d shared_l3=%d src=%s allowed=0x%llx little=0x%llx big=0x%llx mid=0x%llx prime=0x%llx worker=0x%llx hot=0x%llx\n",
           t.valid, t.dual_6plus2, shared_l3, t.used_capacity ? "cap" : "khz",
           (unsigned long long)t.allowed_mask, (unsigned long long)t.little_mask,
           (unsigned long long)t.big_mask, (unsigned long long)t.mid_big_mask,
           (unsigned long long)t.prime_mask, (unsigned long long)t.worker_mask,
           (unsigned long long)t.guest_hot_mask);
    if (!t.valid) {
        printf("[live] SKIP: non-target or unrecognized live topology\n");
        return;
    }
    if (t.dual_6plus2) {
        assert(t.little_mask == 0x3Full);
        assert(t.big_mask == 0xC0ull);
        assert(t.worker_mask == 0x03ull);
        assert(t.guest_hot_mask == 0x3Cull);
    } else if (t.n_little == 4 && t.n_big == 4 && t.n_prime == 1) {
        assert(t.little_mask == 0x0Full);
        assert(t.big_mask == 0xF0ull);
        assert(t.mid_big_mask == 0x70ull);
        assert(t.worker_mask == 0x0Full);
    }

    // Pin parent to big/prime cluster, spawn child worker that pins to worker cluster,
    // verify child does not remain on parent's cluster and parent keeps its cluster mask.
    uint64_t render_mask = plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_RENDER);
    uint64_t worker_mask = plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_WORKER);
    assert(render_mask != 0 && worker_mask != 0 && (render_mask & worker_mask) == 0);
    assert((render_mask & t.allowed_mask) == render_mask && (worker_mask & t.allowed_mask) == worker_mask);
    cpu_set_t big_set;
    CPU_ZERO(&big_set);
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        if (render_mask & (1ull << c)) CPU_SET(c, &big_set);
    }
    assert(sched_setaffinity(0, sizeof big_set, &big_set) == 0);

    ChildArg arg = {.worker_mask = worker_mask};
    pthread_t th;
    assert(pthread_create(&th, NULL, worker_child_fn, &arg) == 0);
    pthread_join(th, NULL);
    assert(arg.readback_mask == worker_mask);

    cpu_set_t after_set;
    CPU_ZERO(&after_set);
    assert(sched_getaffinity(0, sizeof after_set, &after_set) == 0);
    uint64_t after = 0;
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++) {
        if (CPU_ISSET(c, &after_set)) after |= 1ull << c;
    }
    assert(after == render_mask);
}
#endif

typedef struct {
    uint64_t allowed_mask;
    uint64_t cur_mask;
    int read_calls;
    int write_calls;
} MockSoloMaskCtx;

static bool mock_read_mask(void *ctx, uint64_t *out_mask) {
    MockSoloMaskCtx *m = (MockSoloMaskCtx *)ctx;
    m->read_calls++;
    *out_mask = m->cur_mask;
    return true;
}

static bool mock_write_mask(void *ctx, uint64_t mask) {
    MockSoloMaskCtx *m = (MockSoloMaskCtx *)ctx;
    m->write_calls++;
    uint64_t eff = mask & m->allowed_mask;
    if (!eff) return false;
    m->cur_mask = eff;
    return true;
}

static void test_x925_solo_fallback_and_resume_recovery(void) {
    const uint32_t cap_d9400[8] = {502, 502, 502, 472, 880, 880, 880, 1024};
    PlatCpuTopo t;
    plat_cpu_topo_classify(cap_d9400, NULL, 8, 0xFFull, &t);
    assert(plat_cpu_topo_supports_x925_solo(&t));

    // Case 1: Transient reset to 0xFF while cpu7 is online -> verify retries and restores 0x80 without fallback.
    MockSoloMaskCtx transient = {.allowed_mask = 0xFFull, .cur_mask = 0xFFull};
    uint64_t got = 0;
    bool retried_ok = false;
    assert(plat_x925_solo_verify_mask(&t, mock_read_mask, mock_write_mask, &transient, &got, &retried_ok));
    assert(retried_ok && got == 0xFFull && transient.cur_mask == 0x80ull && transient.write_calls == 1);

    // Case 2: Repeated background park (cpu7 offline -> fallback to 0xF0) + foreground resume recovery.
    PlatX925SoloState st = {.fallen_back = false, .epoch = 0};
    for (int cycle = 0; cycle < 3; cycle++) {
        assert(plat_cpu_affinity_mode_resolve(&t, PLAT_CPU_AFFINITY_X925_SOLO, st.fallen_back) ==
               PLAT_CPU_AFFINITY_X925_SOLO);

        MockSoloMaskCtx parked = {.allowed_mask = 0x7Full, .cur_mask = 0x7Full};
        assert(!plat_x925_solo_verify_mask(&t, mock_read_mask, mock_write_mask, &parked, &got, &retried_ok));
        assert(!retried_ok && got == 0x7Full);

        // Fallback bumps epoch WITHOUT clearing fallen_back latch.
        st.fallen_back = true;
        uint32_t fb_epoch = plat_x925_solo_bump_epoch(&st, false);
        assert(fb_epoch == (uint32_t)(cycle * 2 + 1) && st.fallen_back);
        assert(plat_cpu_affinity_mode_resolve(&t, PLAT_CPU_AFFINITY_X925_SOLO, st.fallen_back) == 1);
        assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_RENDER) == 0xF0ull);

        // Foreground resume calls bump_epoch(true), clearing latch so X925_SOLO {7} is restored.
        uint32_t res_epoch = plat_x925_solo_bump_epoch(&st, true);
        assert(res_epoch == (uint32_t)(cycle * 2 + 2) && !st.fallen_back);
        assert(plat_cpu_affinity_mode_resolve(&t, PLAT_CPU_AFFINITY_X925_SOLO, st.fallen_back) ==
               PLAT_CPU_AFFINITY_X925_SOLO);
        assert(plat_cpu_topo_mask_for_role(&t, PLAT_CPU_AFFINITY_X925_SOLO, PLAT_CPU_ROLE_RENDER) == 0x80ull);
    }
}

static bool mock_read_fail(void *ctx, uint64_t *out_mask) {
    (void)ctx;
    *out_mask = 0;
    return false;
}

static bool mock_read_zero(void *ctx, uint64_t *out_mask) {
    (void)ctx;
    *out_mask = 0;
    return true;
}

static bool mock_write_fail(void *ctx, uint64_t mask) {
    MockSoloMaskCtx *m = (MockSoloMaskCtx *)ctx;
    (void)mask;
    m->write_calls++;
    return false;
}

static void test_cpulist_and_coloros_subset_probe(void) {
    assert(plat_cpu_topo_parse_cpulist("0-7\n") == 0xFFull);
    assert(plat_cpu_topo_parse_cpulist("0-3,4-7") == 0xFFull);
    assert(plat_cpu_topo_parse_cpulist("0,2-3,7") == ((1ull << 0) | (1ull << 2) | (1ull << 3) | (1ull << 7)));
    assert(plat_cpu_topo_parse_cpulist("4-7") == 0xF0ull);
    assert(plat_cpu_topo_parse_cpulist("") == 0);
    assert(plat_cpu_topo_parse_cpulist(NULL) == 0);
    // Edge cases: >=64 CPUs clamped to 0..63, reversed/malformed tokens safely ignored/stopped.
    assert(plat_cpu_topo_parse_cpulist("0-127") == ~0ull);
    assert(plat_cpu_topo_parse_cpulist("60-70") == (0xFull << 60));
    assert(plat_cpu_topo_parse_cpulist("64-127") == 0);
    assert(plat_cpu_topo_parse_cpulist("3-1") == 0);
    assert(plat_cpu_topo_parse_cpulist("0-3,abc,5") == 0x0Full);
    assert(plat_cpu_topo_parse_cpulist("0-") == 0);
    assert(plat_cpu_topo_parse_cpulist("0-3x,5") == 0);

    // Case 1 (ColorOS 17 MT6993): Java UI thread subset-pinned to 0xF0 (cpu4-7), but cgroup allows 0xFF.
    // Effective probe must expand to 0xFF, restore caller's prior mask, and classify MT6993 as valid=true mode 1.
    MockSoloMaskCtx coloros = {.allowed_mask = 0xFFull, .cur_mask = 0xF0ull};
    uint64_t eff = plat_cpu_topo_probe_effective_mask(0xF0ull, 0xFFull, mock_read_mask, mock_write_mask, &coloros);
    assert(eff == 0xFFull);
    assert(coloros.cur_mask == 0xF0ull);  // caller mask restored cleanly

    const uint32_t cap_mt6993[8] = {460, 460, 477, 460, 871, 871, 871, 1024};
    const long khz_mt6993[8] = {2700000, 2700000, 2700000, 2700000, 3500000, 3500000, 3500000, 4210000};
    PlatCpuTopo t;
    plat_cpu_topo_classify_cache(cap_mt6993, khz_mt6993, 1, 8, eff, &t);
    assert(t.valid && t.allowed_mask == 0xFFull && t.little_mask == 0x0Full && t.big_mask == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_RENDER) == 0xF0ull);
    assert(plat_cpu_topo_mask_for_role(&t, 1, PLAT_CPU_ROLE_WORKER) == 0x0Full);

    // Case 2 (Genuine cgroup cpuset restriction): cgroup itself allows only 0xF0 -> must remain 0xF0 and fail closed.
    MockSoloMaskCtx cgroup_restricted = {.allowed_mask = 0xF0ull, .cur_mask = 0xF0ull};
    uint64_t eff_r = plat_cpu_topo_probe_effective_mask(0xF0ull, 0xFFull, mock_read_mask, mock_write_mask, &cgroup_restricted);
    assert(eff_r == 0xF0ull);
    plat_cpu_topo_classify_cache(cap_mt6993, khz_mt6993, 1, 8, eff_r, &t);
    assert(!t.valid);

    // Case 3 (Already full mask 0xFF): zero unnecessary write_self calls.
    MockSoloMaskCtx already_full = {.allowed_mask = 0xFFull, .cur_mask = 0xFFull};
    assert(plat_cpu_topo_probe_effective_mask(0xFFull, 0xFFull, mock_read_mask, mock_write_mask, &already_full) == 0xFFull);
    assert(already_full.write_calls == 0);

    // Case 4 (Safety fallbacks): online_mask==0, NULL callbacks, read_self failure/zero, write_self failure.
    assert(plat_cpu_topo_probe_effective_mask(0xF0ull, 0, mock_read_mask, mock_write_mask, &already_full) == 0xF0ull);
    assert(plat_cpu_topo_probe_effective_mask(0xF0ull, 0xFFull, NULL, mock_write_mask, &already_full) == 0xF0ull);
    assert(plat_cpu_topo_probe_effective_mask(0xF0ull, 0xFFull, mock_read_mask, NULL, &already_full) == 0xF0ull);

    MockSoloMaskCtx rf = {.allowed_mask = 0xFFull, .cur_mask = 0xF0ull};
    assert(plat_cpu_topo_probe_effective_mask(0xF0ull, 0xFFull, mock_read_fail, mock_write_mask, &rf) == 0xF0ull);
    assert(rf.write_calls == 0 && rf.cur_mask == 0xF0ull);
    assert(plat_cpu_topo_probe_effective_mask(0xF0ull, 0xFFull, mock_read_zero, mock_write_mask, &rf) == 0xF0ull);
    assert(rf.write_calls == 0 && rf.cur_mask == 0xF0ull);

    MockSoloMaskCtx wf = {.allowed_mask = 0xFFull, .cur_mask = 0xF0ull};
    assert(plat_cpu_topo_probe_effective_mask(0xF0ull, 0xFFull, mock_read_mask, mock_write_fail, &wf) == 0xF0ull);
    assert(wf.write_calls == 1 && wf.cur_mask == 0xF0ull);
}

int main(void) {
    test_dimensity_9400_plus_capacity();
    test_dimensity_9500_mt6993_capacity();
    test_max_freq_fallback();
    test_sd8_gen3_and_invalid_topologies();
    test_x925_solo_fallback_and_resume_recovery();
    test_cpulist_and_coloros_subset_probe();
#ifdef __ANDROID__
    test_live_android_sysfs_and_child_isolation();
#endif
    printf("PASS test_mali_cpu_affinity (all assertions)\n");
    return 0;
}
