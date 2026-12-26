// Policy helpers for staggered async periodic texture verification and O(1) write-tracking skips.
// Included from runtime/nvn/vulkan/textures.c, runtime/nvn/vulkan/exec.c, and tools/test_tex_hash_smooth.c.
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    VK_TEX_PERIODIC_BASE_FRAMES = 120,
    VK_TEX_PERIODIC_SPREAD_MASK = 63,        // [120 .. 183] frames (~3.0 .. 4.6 s @ 40 FPS), breaking 120 % 8 == 0 lock
    VK_TEX_SYNC_BUDGET_BYTES    = 4u << 20,  // strict 4 MiB synchronous budget per frame
    VK_TEX_ASYNC_BUDGET_BYTES   = 4u << 20,  // per-frame background enqueue budget (allows 1 oversized texture/frame)
    VK_TEX_HASH_CHUNK_BYTES     = 1u << 20,  // 1 MiB chunk -> < 0.3 ms cancellation latency on worker core
};

// Deterministic per-slot periodic interval in [120 .. 183] frames.
// Breaks the 120 % 8 == 0 phase-lock so textures uploaded together on load frames de-phase cleanly.
static inline uint64_t vk_tex_periodic_interval(uint64_t slot_key) {
    uint64_t m = (slot_key ^ (slot_key >> 7) ^ (slot_key >> 14)) * 0x9E3779B97F4A7C15ull;
    uint64_t jitter = (m >> 58) & (uint64_t)VK_TEX_PERIODIC_SPREAD_MASK;
    return (uint64_t)VK_TEX_PERIODIC_BASE_FRAMES + jitter;
}

typedef struct {
    uint64_t frame;
    uint64_t sync_left;
    uint64_t async_left;
} VkTexHashBudget;

static inline void vk_tex_budget_reset(VkTexHashBudget *b) {
    if (!b) return;
    b->frame = ~0ull;
    b->sync_left = 0;
    b->async_left = 0;
}

static inline void vk_tex_budget_begin(VkTexHashBudget *b, uint64_t frame) {
    if (!b || b->frame == frame) return;
    b->frame = frame;
    b->sync_left = (uint64_t)VK_TEX_SYNC_BUDGET_BYTES;
    b->async_left = (uint64_t)VK_TEX_ASYNC_BUDGET_BYTES;
}

// Synchronous periodic budget: when allow_oversize_first is false (default whenever async worker is active),
// textures larger than 4 MiB never bypass the cap onto vk-render.
static inline bool vk_tex_budget_take_sync(VkTexHashBudget *b, uint64_t bytes, bool allow_oversize_first) {
    if (!b) return false;
    bool ok = b->sync_left >= bytes || (allow_oversize_first && b->sync_left == (uint64_t)VK_TEX_SYNC_BUDGET_BYTES);
    if (!ok) return false;
    b->sync_left = b->sync_left > bytes ? b->sync_left - bytes : 0;
    return true;
}

// Asynchronous worker enqueue budget: permits at most one oversized (> 4 MiB) texture per frame on the worker,
// or up to 4 MiB of smaller periodic checks, keeping DRAM bandwidth smooth.
static inline bool vk_tex_budget_take_async(VkTexHashBudget *b, uint64_t bytes) {
    if (!b) return false;
    bool ok = b->async_left >= bytes || b->async_left == (uint64_t)VK_TEX_ASYNC_BUDGET_BYTES;
    if (!ok) return false;
    b->async_left = b->async_left > bytes ? b->async_left - bytes : 0;
    return true;
}

// Decide whether a periodic safety-net full hash can be offloaded off vk-render to the background worker.
// Never offloads real CPU writes (ch > 0), first uploads, RT loads, restyles, discarded textures,
// worker-flagged suspects, or linear terrain-height tiles (flags & 0x50).
static inline bool vk_tex_periodic_should_offload(bool async_enabled, bool uploaded, bool for_rt_load, bool restyle,
                                                  bool discarded, bool suspect, bool linear_flags, int pages_ch,
                                                  bool is_dynamic) {
    if (!async_enabled || !uploaded || for_rt_load || restyle || discarded || suspect || linear_flags) return false;
    if (pages_ch > 0) return false;
    // When write tracking is unavailable or GPU-written (pages_ch < 0), keep known-dynamic textures synchronous.
    if (pages_ch < 0 && is_dynamic) return false;
    return true;
}

// O(1) page write-tracking skip invariant for static/unwritten textures:
// safe iff plat_wt_dirty_gen() and vc_epoch are both non-zero/unchanged since a clean full scan
// where n_written == 0 (all pages in range were PROT_READ / wt_state == 1) and changed == 0.
static inline bool vk_tex_wt_can_skip(uint64_t cur_wt_gen, uint64_t clean_wt_gen, uint32_t cur_vc_epoch,
                                      uint32_t clean_vc_epoch) {
    return cur_wt_gen != 0 && clean_wt_gen != 0 && cur_wt_gen == clean_wt_gen && cur_vc_epoch == clean_vc_epoch;
}

static inline uint64_t vk_tex_wt_next_clean_gen(uint64_t pre_wt_gen, uint64_t post_wt_gen, int n_written, int changed) {
    if (pre_wt_gen != 0 && post_wt_gen == pre_wt_gen && n_written == 0 && changed == 0) return pre_wt_gen;
    return 0;
}
