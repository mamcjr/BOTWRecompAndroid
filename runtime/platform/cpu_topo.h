// Pure-C sysfs CPU topology classifier for heterogeneous Android big.LITTLE / tri-cluster SoCs.
// Zero Android/Vulkan dependencies so both platform/android.c and unit tests can include it directly.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifndef PLAT_CPU_ROLE_DEFINED
#define PLAT_CPU_ROLE_DEFINED
enum {
    PLAT_CPU_ROLE_ALL = 0,
    PLAT_CPU_ROLE_RENDER = 1,
    PLAT_CPU_ROLE_PRESENT = 2,
    PLAT_CPU_ROLE_GUEST_HOT = 3,
    PLAT_CPU_ROLE_WORKER = 4,
    PLAT_CPU_ROLE_AUX = 5,
};
#endif

#ifndef PLAT_CPU_AFFINITY_X925_SOLO
#define PLAT_CPU_AFFINITY_X925_SOLO 4
#endif
#ifndef PLAT_CPU_AFFINITY_MAX
#define PLAT_CPU_AFFINITY_MAX PLAT_CPU_AFFINITY_X925_SOLO
#endif

typedef struct {
    uint64_t allowed_mask;
    uint64_t little_mask;    // efficiency tier (e.g. cpus 0-3 A720 on Mali, cpus 0-5 on Oryon 6+2)
    uint64_t big_mask;       // high-capacity cluster (cpus 4-7 on 4+3+1, cpus 6-7 on Oryon 6+2)
    uint64_t mid_big_mask;   // big_mask without prime (cpus 4-6 X4), or guest_hot_mask on 6+2
    uint64_t prime_mask;     // highest tier (cpu 7 on 4+3+1, cpus 6-7 on 6+2)
    uint64_t render_pair_mask; // asymmetric big-split render pair (cpus 6-7 = prime + top X4 on 4+3+1)
    uint64_t guest_pair_mask;  // asymmetric big-split guest pair (cpus 4-5 = remaining X4s on 4+3+1)
    uint64_t worker_mask;    // background worker cluster (cpus 0-3 on 4+3+1, cpus 0-1 on Oryon 6+2)
    uint64_t guest_hot_mask; // promoted hot guest cluster (big_mask/mid_big on 4+3+1, cpus 2-5 on 6+2)
    int n_allowed;
    int n_little;
    int n_big;
    int n_mid_big;
    int n_prime;
    int n_render_pair;
    int n_guest_pair;
    int n_worker;
    int n_guest_hot;
    bool dual_6plus2;        // true on L2-only 6+2 heterogeneous SoCs (e.g. Snapdragon 8 Elite / SM8750)
    bool valid;              // true when heterogeneous 4+3+1 / big+little (n_big >= 4) or Dual-L2 6+2
    bool used_capacity;      // true if cpu_capacity was used, false if cpuinfo_max_freq fallback
} PlatCpuTopo;

static inline int plat_cpu_popcnt64(uint64_t m) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_popcountll(m);
#else
    int n = 0;
    while (m) { m &= m - 1; n++; }
    return n;
#endif
}

// shared_l3: 1 = L3 cache present, 0 = L2 verified & L3 absent (e.g. dual-L2 Oryon 6+2), -1 = unknown (fails closed).
static inline void plat_cpu_topo_classify_cache(const uint32_t *cap, const long *max_khz, int shared_l3, int ncpu,
                                                uint64_t allowed_mask, PlatCpuTopo *out) {
    if (!out) return;
    *out = (PlatCpuTopo){0};
    out->allowed_mask = allowed_mask;
    if (ncpu <= 0 || !allowed_mask) return;
    if (ncpu > 64) ncpu = 64;
    out->n_allowed = plat_cpu_popcnt64(allowed_mask);

    // Decide whether cpu_capacity gives >= 2 distinct positive scores across every allowed CPU.
    uint64_t first_cap = 0;
    bool cap_distinct = false, cap_complete = (cap != NULL);
    if (cap) {
        for (int c = 0; c < ncpu; c++) {
            if (!(allowed_mask & (1ull << c))) continue;
            if (cap[c] == 0) { cap_complete = false; continue; }
            if (!first_cap) first_cap = cap[c];
            else if (cap[c] != first_cap) cap_distinct = true;
        }
    }

    typedef struct {
        int cpu;
        uint64_t score;
    } CpuScore;
    CpuScore items[64];
    int count = 0;
    bool used_cap = cap_distinct && cap_complete;

    for (int c = 0; c < ncpu; c++) {
        if (!(allowed_mask & (1ull << c))) continue;
        uint64_t sc = 0;
        if (used_cap && cap && cap[c] > 0) sc = cap[c];
        else if (!used_cap && max_khz && max_khz[c] > 0) sc = (uint64_t)max_khz[c];
        if (sc > 0) items[count++] = (CpuScore){c, sc};
    }
    if (count < 2) return;

    // Sort ascending by score, breaking ties by CPU index.
    for (int i = 1; i < count; i++) {
        CpuScore key = items[i];
        int j = i - 1;
        while (j >= 0 && (items[j].score > key.score ||
                          (items[j].score == key.score && items[j].cpu > key.cpu))) {
            items[j + 1] = items[j];
            j--;
        }
        items[j + 1] = key;
    }

    // Group into tiers using a 10% relative tolerance without multiplying large integers.
    uint64_t tier_masks[64] = {0};
    int ntiers = 0;
    uint64_t tier_min = items[0].score;
    tier_masks[0] = 1ull << items[0].cpu;
    ntiers = 1;
    for (int i = 1; i < count; i++) {
        uint64_t thresh = (tier_min / 100ull) * 110ull + ((tier_min % 100ull) * 110ull) / 100ull;
        if (items[i].score > thresh) {
            tier_min = items[i].score;
            ntiers++;
        }
        tier_masks[ntiers - 1] |= 1ull << items[i].cpu;
    }

    out->used_capacity = used_cap;
    out->little_mask = tier_masks[0];
    out->n_little = plat_cpu_popcnt64(out->little_mask);
    if (ntiers < 2) return;

    for (int t = 1; t < ntiers; t++) out->big_mask |= tier_masks[t];
    out->prime_mask = tier_masks[ntiers - 1];
    out->n_big = plat_cpu_popcnt64(out->big_mask);
    out->n_prime = plat_cpu_popcnt64(out->prime_mask);

    uint64_t mid = out->big_mask & ~out->prime_mask;
    if (plat_cpu_popcnt64(mid) >= 2) out->mid_big_mask = mid;
    else out->mid_big_mask = out->big_mask;
    out->n_mid_big = plat_cpu_popcnt64(out->mid_big_mask);

    if (out->n_big >= 4 && out->n_little >= 2) {
        out->worker_mask = out->little_mask;
        out->n_worker = out->n_little;
        out->guest_hot_mask = out->big_mask;
        out->n_guest_hot = out->n_big;
        // Asymmetric big-cluster split for 4+3+1 SoCs (e.g. Dimensity 9400+ / 9500):
        // render_pair = {prime, highest-indexed mid_big} (cpus 6-7), guest_pair = remaining mid_big (cpus 4-5).
        if (out->n_prime == 1 && plat_cpu_popcnt64(mid) >= 3) {
            uint64_t top_mid = 0;
            for (int c = 63; c >= 0; c--) {
                if (mid & (1ull << c)) { top_mid = 1ull << c; break; }
            }
            if (top_mid) {
                out->render_pair_mask = out->prime_mask | top_mid;
                out->guest_pair_mask = mid & ~top_mid;
                out->n_render_pair = plat_cpu_popcnt64(out->render_pair_mask);
                out->n_guest_pair = plat_cpu_popcnt64(out->guest_pair_mask);
            }
        }
        out->dual_6plus2 = false;
        out->valid = true;
        return;
    }

    // Dual-L2 6+2 topology (e.g. SM8750 Oryon verified without shared L3: cpus 0-5 L2 #0 + cpus 6-7 L2 #1).
    if (shared_l3 == 0 && ntiers == 2 && out->n_prime == 2 && out->n_little >= 6) {
        uint64_t m = out->little_mask, w = 0;
        int picked = 0;
        for (int c = 0; c < 64 && picked < 2; c++) {
            if (m & (1ull << c)) {
                w |= 1ull << c;
                picked++;
            }
        }
        out->worker_mask = w;
        out->n_worker = plat_cpu_popcnt64(w);
        out->guest_hot_mask = m & ~w;
        out->n_guest_hot = plat_cpu_popcnt64(out->guest_hot_mask);
        out->mid_big_mask = out->guest_hot_mask;
        out->n_mid_big = out->n_guest_hot;
        out->dual_6plus2 = true;
        out->valid = (out->n_worker == 2 && out->n_guest_hot >= 4 && out->n_big == 2);
    }
}

static inline void plat_cpu_topo_classify(const uint32_t *cap, const long *max_khz, int ncpu,
                                          uint64_t allowed_mask, PlatCpuTopo *out) {
    plat_cpu_topo_classify_cache(cap, max_khz, -1, ncpu, allowed_mask, out);
}

static inline bool plat_cpu_topo_supports_x925_solo(const PlatCpuTopo *t) {
    return t && t->valid && !t->dual_6plus2 && t->n_prime == 1 && t->n_mid_big >= 3 && t->n_little >= 2;
}

static inline uint64_t plat_cpu_topo_mask_for_role(const PlatCpuTopo *t, int mode, int role) {
    if (!t || mode <= 0 || !t->valid) return 0;
    if (t->dual_6plus2) {
        switch (role) {
        case PLAT_CPU_ROLE_ALL:
        case PLAT_CPU_ROLE_AUX:
            return t->allowed_mask;
        case PLAT_CPU_ROLE_RENDER:
            return t->prime_mask;
        case PLAT_CPU_ROLE_PRESENT:
        case PLAT_CPU_ROLE_GUEST_HOT:
            return mode == 3 ? 0 : t->guest_hot_mask;
        case PLAT_CPU_ROLE_WORKER:
            return t->worker_mask;
        default:
            return 0;
        }
    }
    if (mode == PLAT_CPU_AFFINITY_X925_SOLO && plat_cpu_topo_supports_x925_solo(t)) {
        switch (role) {
        case PLAT_CPU_ROLE_ALL:
            return t->allowed_mask;
        case PLAT_CPU_ROLE_RENDER:
            return t->prime_mask;
        case PLAT_CPU_ROLE_PRESENT:
        case PLAT_CPU_ROLE_GUEST_HOT:
            return t->mid_big_mask;
        case PLAT_CPU_ROLE_WORKER:
        case PLAT_CPU_ROLE_AUX:
            return t->little_mask;
        default:
            return 0;
        }
    }
    switch (role) {
    case PLAT_CPU_ROLE_ALL:
    case PLAT_CPU_ROLE_AUX:
        return t->allowed_mask;
    case PLAT_CPU_ROLE_RENDER:
    case PLAT_CPU_ROLE_PRESENT:
        // Always include non-parked X4 cores alongside X925 (never pin solely to 1 prime core).
        return t->big_mask;
    case PLAT_CPU_ROLE_GUEST_HOT:
        if (mode == 3) return 0;
        if (mode == 2 && t->n_mid_big >= 3) return t->mid_big_mask;
        return t->big_mask;
    case PLAT_CPU_ROLE_WORKER:
        return t->little_mask;
    default:
        return 0;
    }
}

typedef struct {
    bool fallen_back;
    uint32_t epoch;
} PlatX925SoloState;

static inline int plat_cpu_affinity_mode_resolve(const PlatCpuTopo *t, int configured_mode, bool fallen_back) {
    if (!t || !t->valid) return 0;
    if (configured_mode == PLAT_CPU_AFFINITY_X925_SOLO &&
        (fallen_back || !plat_cpu_topo_supports_x925_solo(t))) {
        return 1;
    }
    return configured_mode;
}

static inline uint32_t plat_x925_solo_bump_epoch(PlatX925SoloState *s, bool clear_solo_fallback) {
    if (!s) return 0;
    if (clear_solo_fallback) s->fallen_back = false;
    return ++s->epoch;
}

typedef bool (*PlatCpuMaskReadFn)(void *ctx, uint64_t *out_mask);
typedef bool (*PlatCpuMaskWriteFn)(void *ctx, uint64_t mask);

// Parse a Linux sysfs cpulist (e.g. "0-7\n", "0-3,5,7") into a 64-bit CPU bitmask.
static inline uint64_t plat_cpu_topo_parse_cpulist(const char *s) {
    if (!s) return 0;
    uint64_t mask = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || *s == ',') s++;
        if (!*s) break;
        if (*s < '0' || *s > '9') break;
        unsigned lo = 0;
        while (*s >= '0' && *s <= '9') {
            if (lo < 1000u) lo = lo * 10u + (unsigned)(*s - '0');
            s++;
        }
        unsigned hi = lo;
        if (*s == '-') {
            s++;
            if (*s < '0' || *s > '9') break;
            hi = 0;
            while (*s >= '0' && *s <= '9') {
                if (hi < 1000u) hi = hi * 10u + (unsigned)(*s - '0');
                s++;
            }
        }
        if (*s && *s != ',' && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') break;
        if (hi >= lo) {
            for (unsigned c = lo; c <= hi && c < 64u; c++) mask |= 1ull << c;
        }
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (*s == ',') s++;
        else if (*s) break;
    }
    return mask;
}

// Recover the process's true cgroup-allowed CPU mask when an OEM Game Booster (e.g. ColorOS 17 on MT6993)
// pins the Java UI thread (getpid()) to a subset such as 0xf0 (cpu4-7) while online CPUs are 0xff (cpu0-7).
// Probing via write_self(online_mask) lets the kernel intersect against cpuset_cpus_allowed, then restores
// the calling thread's prior affinity.
static inline uint64_t plat_cpu_topo_probe_effective_mask(uint64_t ui_mask, uint64_t online_mask,
                                                          PlatCpuMaskReadFn read_self,
                                                          PlatCpuMaskWriteFn write_self, void *ctx) {
    uint64_t eff = ui_mask;
    if (!online_mask || !read_self || !write_self) return eff;
    if ((ui_mask & online_mask) == online_mask && ui_mask != 0) return eff;

    uint64_t saved_self = 0;
    if (!read_self(ctx, &saved_self) || !saved_self) return eff;
    uint64_t probed = 0;
    bool wrote = write_self(ctx, online_mask);
    if (wrote && read_self(ctx, &probed)) {
        if (plat_cpu_popcnt64(probed) > plat_cpu_popcnt64(eff)) eff = probed;
    }
    if (wrote && saved_self != probed) {
        write_self(ctx, saved_self);
    }
    return eff;
}

// Verify render-thread X925_SOLO mask, retrying once before triggering big-cluster fallback.
static inline bool plat_x925_solo_verify_mask(const PlatCpuTopo *t, PlatCpuMaskReadFn read_fn,
                                              PlatCpuMaskWriteFn write_fn, void *ctx,
                                              uint64_t *out_got, bool *out_retried_ok) {
    if (out_got) *out_got = 0;
    if (out_retried_ok) *out_retried_ok = false;
    if (!t || !t->valid || !plat_cpu_topo_supports_x925_solo(t) || !read_fn || !write_fn) return true;
    uint64_t got = 0;
    if (read_fn(ctx, &got) && got == t->prime_mask) {
        if (out_got) *out_got = got;
        return true;
    }
    write_fn(ctx, t->prime_mask);
    uint64_t retry_got = 0;
    if (read_fn(ctx, &retry_got) && retry_got == t->prime_mask) {
        if (out_got) *out_got = got;
        if (out_retried_ok) *out_retried_ok = true;
        return true;
    }
    if (out_got) *out_got = retry_got ? retry_got : got;
    return false;
}
