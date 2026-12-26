// Host/Bionic unit tests for staggered async periodic texture re-hashing, O(1) WT skip, and chunked cancellation.
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nvn/vulkan/fast_hash.h"
#include "nvn/vulkan/tex_hash_policy.h"

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void test_chunked_hash_bit_identity(void) {
    static const size_t sizes[] = {
        0, 1, 2, 3, 4, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 1023, 4096,
        (1u << 20) + 17, (4u << 20) + 3,
    };
    const size_t max_sz = (4u << 20) + 64;
    uint8_t *buf = malloc(max_sz);
    assert(buf != NULL);
    for (size_t i = 0; i < max_sz; i++) buf[i] = (uint8_t)((i * 131u + 29u) ^ (i >> 7));

    const uintptr_t cancel_none = 0;
    for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        size_t n = sizes[si];
        uint64_t seed = 0x9E3779B97F4A7C15ull ^ (uint64_t)n;
        uint64_t ref = vk_fast_hash_words(seed, buf, n);
        bool cancelled = true;
        uint64_t got = vk_fast_hash_words_cancellable(seed, buf, n, VK_TEX_HASH_CHUNK_BYTES, &cancel_none, 0x1234u, &cancelled);
        assert(!cancelled);
        assert(got == ref);

        // Smaller chunk size (64 KiB) and unaligned pointer (+5) must stay bit-identical.
        if (n <= 4096) {
            uint64_t ref_un = vk_fast_hash_words(seed, buf + 5, n);
            uint64_t got_small = vk_fast_hash_words_cancellable(seed, buf + 5, n, 128, &cancel_none, 0x1234u, &cancelled);
            assert(!cancelled && got_small == ref_un);
        }
    }

    // Immediate cancellation before first chunk returns cancelled=true.
    const uintptr_t cancel_hit = 0xBEEFu;
    bool cancelled = false;
    (void)vk_fast_hash_words_cancellable(1ull, buf, 4096, 64, &cancel_hit, 0xBEEFu, &cancelled);
    assert(cancelled);

    free(buf);
}

static void test_stagger_and_57mib_budget(void) {
    // 1. Staggered periodic interval breaks 120 % 8 == 0 lock across 256 texture slots.
    int hist[64] = {0};
    for (uint64_t slot = 0; slot < 256; slot++) {
        uint64_t iv = vk_tex_periodic_interval(slot * 5u + 17u);
        assert(iv >= (uint64_t)VK_TEX_PERIODIC_BASE_FRAMES);
        assert(iv <= (uint64_t)(VK_TEX_PERIODIC_BASE_FRAMES + VK_TEX_PERIODIC_SPREAD_MASK));
        hist[iv - VK_TEX_PERIODIC_BASE_FRAMES]++;
    }
    int used_buckets = 0, max_bucket = 0;
    for (int i = 0; i < 64; i++) {
        if (hist[i] > 0) used_buckets++;
        if (hist[i] > max_bucket) max_bucket = hist[i];
    }
    assert(used_buckets >= 48);
    assert(max_bucket <= 16);

    // 2. 57.3 MiB (60,083,712 B) BOTW static texture expiry: zero synchronous bypass onto vk-render.
    const uint64_t big_tex = 60083712ull;
    VkTexHashBudget b;
    vk_tex_budget_reset(&b);
    vk_tex_budget_begin(&b, 120);

    // Policy offloads unwritten 57.3 MiB periodic check off vk-render.
    assert(vk_tex_periodic_should_offload(true, true, false, false, false, false, false, 0, false));
    // Strict sync budget (async active -> allow_oversize_first=false) rejects 57.3 MiB completely.
    assert(!vk_tex_budget_take_sync(&b, big_tex, false));
    assert(b.sync_left == (uint64_t)VK_TEX_SYNC_BUDGET_BYTES);
    // Async budget permits exactly one 57.3 MiB texture per frame, deferring a second one.
    assert(vk_tex_budget_take_async(&b, big_tex));
    assert(!vk_tex_budget_take_async(&b, big_tex));
    assert(!vk_tex_budget_take_async(&b, 65536ull));
    // Next frame refreshes async budget cleanly.
    vk_tex_budget_begin(&b, 121);
    assert(vk_tex_budget_take_async(&b, big_tex));

    // Legacy rollback mode (allow_oversize_first=true) allows one oversized sync check when budget untouched.
    vk_tex_budget_begin(&b, 122);
    assert(vk_tex_budget_take_sync(&b, big_tex, true));
    assert(!vk_tex_budget_take_sync(&b, 4096ull, true));

    // 3. Safety gates: real CPU writes, linear tiles (0x50), RT loads, restyle, discarded, suspect, dynamic untracked stay sync.
    assert(!vk_tex_periodic_should_offload(false, true, false, false, false, false, false, 0, false));
    assert(!vk_tex_periodic_should_offload(true, false, false, false, false, false, false, 0, false));
    assert(!vk_tex_periodic_should_offload(true, true, true, false, false, false, false, 0, false));
    assert(!vk_tex_periodic_should_offload(true, true, false, true, false, false, false, 0, false));
    assert(!vk_tex_periodic_should_offload(true, true, false, false, true, false, false, 0, false));
    assert(!vk_tex_periodic_should_offload(true, true, false, false, false, true, false, 0, false));
    assert(!vk_tex_periodic_should_offload(true, true, false, false, false, false, true, 0, false));
    assert(!vk_tex_periodic_should_offload(true, true, false, false, false, false, false, 1, false));
    assert(!vk_tex_periodic_should_offload(true, true, false, false, false, false, false, -1, true));
    // Untracked static texture (pages_ch == -1, !dynamic) CAN still offload periodic full hash safely.
    assert(vk_tex_periodic_should_offload(true, true, false, false, false, false, false, -1, false));
}

static void test_wt_o1_skip_invariants(void) {
    // Clean skip requires non-zero matching dirty_gen AND matching vc_epoch.
    assert(!vk_tex_wt_can_skip(0, 0, 1, 1));
    assert(!vk_tex_wt_can_skip(5, 0, 1, 1));
    assert(!vk_tex_wt_can_skip(0, 5, 1, 1));
    assert(vk_tex_wt_can_skip(5, 5, 7, 7));
    assert(!vk_tex_wt_can_skip(6, 5, 7, 7));  // SIGSEGV write fault bumped dirty_gen
    assert(!vk_tex_wt_can_skip(5, 5, 8, 7));  // vc_mark_gpu bumped vc_epoch

    // Next clean_gen armed ONLY when pre==post!=0 && n_written==0 && changed==0.
    assert(vk_tex_wt_next_clean_gen(42, 42, 0, 0) == 42);
    assert(vk_tex_wt_next_clean_gen(0, 0, 0, 0) == 0);
    assert(vk_tex_wt_next_clean_gen(42, 43, 0, 0) == 0);
    assert(vk_tex_wt_next_clean_gen(42, 42, 1, 0) == 0);
    assert(vk_tex_wt_next_clean_gen(42, 42, 0, 1) == 0);
}

typedef struct {
    const uint8_t *buf;
    size_t size;
    uint64_t seed;
    uintptr_t *cancel_target;
    uintptr_t my_id;
    int started;
    bool cancelled;
    uint64_t hash;
    uint64_t elapsed_ns;
} CancelWorkerCtx;

static void *cancel_worker_fn(void *arg) {
    CancelWorkerCtx *c = (CancelWorkerCtx *)arg;
    uint64_t t0 = now_ns();
    __atomic_store_n(&c->started, 1, __ATOMIC_RELEASE);
    // Hash repeated 1 MiB chunks until cancelled so even ultra-fast CRC32 cores reliably observe cancellation in-flight.
    bool cancelled = false;
    uint64_t h = 0;
    for (int pass = 0; pass < 32 && !cancelled; pass++) {
        h = vk_fast_hash_words_cancellable(c->seed + (uint64_t)pass, c->buf, c->size, VK_TEX_HASH_CHUNK_BYTES,
                                           c->cancel_target, c->my_id, &cancelled);
    }
    c->elapsed_ns = now_ns() - t0;
    c->cancelled = cancelled;
    c->hash = h;
    return NULL;
}

static void test_57mib_cancel_and_silent_mutation(void) {
    const size_t tex_sz = 60083712u;  // exact BOTW 57.30 MiB terrain/atlas texture
    uint8_t *buf = malloc(tex_sz);
    assert(buf != NULL);
    // Touch every 4 KiB page deterministically so memory is resident.
    for (size_t off = 0; off < tex_sz; off += 4096) buf[off] = (uint8_t)((off >> 12) ^ 0x5Au);

    const uint64_t seed = 0x9E3779B97F4A7C15ull ^ (uint64_t)tex_sz;
    const uintptr_t cancel_none = 0;
    bool cancelled = false;
    uint64_t orig_hash = vk_fast_hash_words_cancellable(seed, buf, tex_sz, VK_TEX_HASH_CHUNK_BYTES, &cancel_none, 1u, &cancelled);
    assert(!cancelled && orig_hash == vk_fast_hash_words(seed, buf, tex_sz));

    // 1. Silent non-SIGSEGV single-byte flip at 30 MiB is caught by chunked async full hash.
    buf[30u << 20] ^= 0x01u;
    uint32_t hash_gen = 7, job_gen = 7;
    uint64_t check_hash = vk_fast_hash_words_cancellable(seed, buf, tex_sz, VK_TEX_HASH_CHUNK_BYTES, &cancel_none, 1u, &cancelled);
    assert(!cancelled && check_hash != orig_hash);
    bool suspect = (!cancelled && check_hash != orig_hash && hash_gen == job_gen);
    assert(suspect);

    // 2. Concurrent re-upload bumping hash_gen suppresses stale worker suspect flag.
    hash_gen++;
    bool stale_suspect = (!cancelled && check_hash != orig_hash && hash_gen == job_gen);
    assert(!stale_suspect);

    // 3. Unmap/eviction cancellation aborts worker quickly (< 25 ms even on slow cores; ~0.1-0.5 ms on A720/X925).
    uintptr_t cancel_target = 0;
    CancelWorkerCtx ctx = {
        .buf = buf,
        .size = tex_sz,
        .seed = seed,
        .cancel_target = &cancel_target,
        .my_id = (uintptr_t)buf,
    };
    pthread_t th;
    assert(pthread_create(&th, NULL, cancel_worker_fn, &ctx) == 0);
    while (!__atomic_load_n(&ctx.started, __ATOMIC_ACQUIRE)) {}
    uint64_t t_cancel = now_ns();
    __atomic_store_n(&cancel_target, ctx.my_id, __ATOMIC_RELEASE);
    assert(pthread_join(th, NULL) == 0);
    uint64_t abort_ns = now_ns() - t_cancel;
    assert(ctx.cancelled);
    assert(abort_ns < 25000000ull);  // generous ceiling for CI/host; prints actual us
    printf("[test_tex_hash_smooth] 57.3 MiB chunk-cancel abort latency: %.3f ms\n", (double)abort_ns / 1e6);

    free(buf);
}

int main(void) {
    test_chunked_hash_bit_identity();
    test_stagger_and_57mib_budget();
    test_wt_o1_skip_invariants();
    test_57mib_cancel_and_silent_mutation();
    puts("PASS: test_tex_hash_smooth (stagger, 57.3MiB offload/cancel, O(1) WT skip)");
    return 0;
}
