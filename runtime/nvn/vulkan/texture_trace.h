// LARECOMP_TEXTURE_TRACE=1 accounting (textures.c): texture uploads per format pair and conversion kind, the images'
// residency, and the BC shadow resolves (the GPU's drawing into a BC texture read back and decoded on the CPU).
// Pure and single-threaded: textures.c calls it under its own lock, only with the trace on. tools/test_texture_trace.c.
//
// Residency is keyed by the allocation, not the texture: an image the content cache keeps, a texture re-uploaded or
// a view made of it is not a new image; one destroyed by the game stays "retired" (in flight) until the submissions
// that may use it complete and it is really freed. Physical bytes: the allocation's size (VMA); guest bytes: the size
// the game gave the texture (its own, compressed layout) - their ratio is what expanding a format costs.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(VK_VERSION_1_0)
#include <vulkan/vulkan_core.h>
#endif

// native: uploaded as it is (bc-native: a BC format the GPU samples); bc1-astc: BC1 into ASTC 4x4 on the CPU;
// bc-expand: other BC into an uncompressed format on the CPU; astc-cpu: ASTC decoded on the CPU (desktop GPUs);
// bc-shadow: the shadow a BC texture is drawn into through (its blocks as texels)
enum { TT_NATIVE, TT_BC_NATIVE, TT_BC1_ASTC, TT_BC_EXPAND, TT_ASTC_CPU, TT_SHADOW, TT_BC_EAC, TT_BC3_ASTC, TT_KINDS };
static const char *const tt_kind_names[TT_KINDS] = {"native", "bc-native", "bc1-astc", "bc-expand", "astc-cpu", "bc-shadow",
                                                    "bc-eac", "bc3-astc"};
#define TT_MAX_ROWS 192  // (the last one: "other", once the rest are taken)
#define TT_TOP 12        // rows a table shows

typedef struct {
    uint32_t nvn;      // the game's format
    int32_t src, dst;  // its Vulkan format and the image's (bc-shadow: the BC format and the shadow's)
    uint8_t kind;
    uint64_t levels, blocks, in_bytes, staging, cpu_ns, max_ns;  // uploads, this window
    uint64_t live, guest, peak, retired, images, created, freed;  // residency, since the start
    uint64_t sh_events, sh_wait_ns, sh_max_wait_ns, sh_cpu_ns;    // shadow resolves, this window
} TtRow;

typedef struct { const void *key; uint32_t row; uint8_t state; uint64_t bytes, guest; } TtAlloc;  // state: TT_A_*
enum { TT_A_EMPTY, TT_A_LIVE, TT_A_RETIRED, TT_A_GONE };

typedef struct {
    TtRow row[TT_MAX_ROWS];
    int nrow;
    TtAlloc *tab;
    uint32_t cap, fill;                   // (fill: live, retired and gone slots)
    uint64_t live, guest, peak, retired;  // all rows
    uint64_t images, untracked;           // live images; retired / freed allocations it never saw made (not textures)
    uint64_t win_ns, win_frame;           // the window's start
    uint64_t windows, quiet_windows;      // windows, and those without a shadow resolve
    uint64_t sh_events, sh_slices, sh_levels, sh_read, sh_up, sh_wait_ns, sh_max_wait_ns, sh_cpu_ns, sh_rec_ns, sh_frames;
    uint64_t sh_frame, sh_frame_wait_ns, sh_max_frame_wait_ns;  // (the last resolve's frame, its waits, the window's most)
} TtState;

// A row for the format pair and kind, made the first time
static inline int tt_row(TtState *s, uint32_t nvn, int32_t src, int32_t dst, int kind) {
    for (int i = 0; i < s->nrow; i++) {
        const TtRow *r = &s->row[i];
        if (r->nvn == nvn && r->src == src && r->dst == dst && r->kind == kind) return i;
    }
    if (s->nrow == TT_MAX_ROWS - 1) {  // (full: everything else in the last one)
        TtRow *o = &s->row[TT_MAX_ROWS - 1];
        if (o->nvn != 0xFFFFFFFFu) o->nvn = 0xFFFFFFFFu, o->src = o->dst = -1, o->kind = (uint8_t)kind;
        return TT_MAX_ROWS - 1;
    }
    TtRow *r = &s->row[s->nrow];
    memset(r, 0, sizeof *r);
    r->nvn = nvn, r->src = src, r->dst = dst, r->kind = (uint8_t)kind;
    return s->nrow++;
}

static inline void tt_upload(TtState *s, int row, uint64_t blocks, uint64_t in_bytes, uint64_t staging, uint64_t cpu_ns) {
    TtRow *r = &s->row[row];
    r->levels++, r->blocks += blocks, r->in_bytes += in_bytes, r->staging += staging, r->cpu_ns += cpu_ns;
    if (cpu_ns > r->max_ns) r->max_ns = cpu_ns;
}

static inline uint32_t tt_hash(const void *k, uint32_t cap) {
    uint64_t h = (uint64_t)(uintptr_t)k * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> 32) & (cap - 1);
}
static inline TtAlloc *tt_find(TtState *s, const void *key) {
    if (!s->cap || !key) return NULL;
    for (uint32_t i = tt_hash(key, s->cap), n = 0; n < s->cap; i = (i + 1) & (s->cap - 1), n++) {
        TtAlloc *a = &s->tab[i];
        if (a->state == TT_A_EMPTY) return NULL;
        if (a->key == key && a->state != TT_A_GONE) return a;
    }
    return NULL;
}
static inline bool tt_grow(TtState *s) {  // (rehash without the gone slots; double when over half are in use)
    uint32_t used = 0;
    for (uint32_t i = 0; i < s->cap; i++) used += s->tab[i].state == TT_A_LIVE || s->tab[i].state == TT_A_RETIRED;
    uint32_t cap = s->cap ? s->cap : 1024;
    while (used * 2 >= cap) cap *= 2;
    TtAlloc *t = (TtAlloc *)calloc(cap, sizeof *t);
    if (!t) return false;
    for (uint32_t i = 0; i < s->cap; i++) {
        const TtAlloc *a = &s->tab[i];
        if (a->state != TT_A_LIVE && a->state != TT_A_RETIRED) continue;
        uint32_t j = tt_hash(a->key, cap);
        while (t[j].state != TT_A_EMPTY) j = (j + 1) & (cap - 1);
        t[j] = *a;
    }
    free(s->tab);
    s->tab = t, s->cap = cap, s->fill = used;
    return true;
}

static inline void tt_free(TtState *s, const void *key);

// An image made: bytes of memory (physical), guest bytes of the game's texture
static inline void tt_alloc(TtState *s, const void *key, int row, uint64_t bytes, uint64_t guest) {
    if (!key) return;
    if (tt_find(s, key)) tt_free(s, key);  // (an allocation never seen freed: the handle reused)
    if ((s->fill + 1) * 4 >= s->cap * 3 && !tt_grow(s)) return;
    uint32_t i = tt_hash(key, s->cap);
    while (s->tab[i].state == TT_A_LIVE || s->tab[i].state == TT_A_RETIRED) i = (i + 1) & (s->cap - 1);
    if (s->tab[i].state == TT_A_EMPTY) s->fill++;
    s->tab[i] = (TtAlloc){key, (uint32_t)row, TT_A_LIVE, bytes, guest};
    TtRow *r = &s->row[row];
    r->live += bytes, r->guest += guest, r->images++, r->created++;
    if (r->live > r->peak) r->peak = r->live;
    s->live += bytes, s->guest += guest, s->images++;
    if (s->live > s->peak) s->peak = s->live;
}

// Destroyed by the game: no longer live, in flight until tt_free
static inline void tt_retire(TtState *s, const void *key) {
    TtAlloc *a = tt_find(s, key);
    if (!a) { s->untracked++; return; }
    if (a->state != TT_A_LIVE) return;
    TtRow *r = &s->row[a->row];
    a->state = TT_A_RETIRED;
    r->live -= a->bytes, r->guest -= a->guest, r->images--, r->retired += a->bytes;
    s->live -= a->bytes, s->guest -= a->guest, s->images--, s->retired += a->bytes;
}

// Really freed (retired or not)
static inline void tt_free(TtState *s, const void *key) {
    TtAlloc *a = tt_find(s, key);
    if (!a) { s->untracked++; return; }
    if (a->state == TT_A_LIVE) tt_retire(s, key);
    TtRow *r = &s->row[a->row];
    r->retired -= a->bytes, r->freed++;
    s->retired -= a->bytes;
    a->state = TT_A_GONE;
}

// A shadow resolve: slices and levels decoded, bytes read back and uploaded again, ns waiting for the GPU
// (renderer_flush + vk_readback_ready: the queue's earlier work included), decoding and recording the uploads
static inline void tt_shadow(TtState *s, int row, uint64_t frame, uint64_t slices, uint64_t levels, uint64_t read,
                             uint64_t up, uint64_t wait_ns, uint64_t cpu_ns, uint64_t rec_ns) {
    TtRow *r = &s->row[row];
    r->sh_events++, r->sh_wait_ns += wait_ns, r->sh_cpu_ns += cpu_ns;
    if (wait_ns > r->sh_max_wait_ns) r->sh_max_wait_ns = wait_ns;
    s->sh_events++, s->sh_slices += slices, s->sh_levels += levels, s->sh_read += read, s->sh_up += up;
    s->sh_wait_ns += wait_ns, s->sh_cpu_ns += cpu_ns, s->sh_rec_ns += rec_ns;
    if (wait_ns > s->sh_max_wait_ns) s->sh_max_wait_ns = wait_ns;
    if (frame != s->sh_frame || s->sh_frames == 0) s->sh_frames++, s->sh_frame = frame, s->sh_frame_wait_ns = 0;
    s->sh_frame_wait_ns += wait_ns;
    if (s->sh_frame_wait_ns > s->sh_max_frame_wait_ns) s->sh_max_frame_wait_ns = s->sh_frame_wait_ns;
}

static inline const char *tt_vk_name(int32_t f, char *buf, size_t n) {  // (buf: 32 bytes)
    switch (f) {
#define N(x) case VK_FORMAT_##x: return #x;
    N(R8_UNORM) N(R8_SNORM) N(R8_UINT) N(R8_SRGB) N(R8G8_UNORM) N(R8G8_SNORM) N(R8G8_UINT) N(R8G8B8A8_UNORM)
    N(R8G8B8A8_SNORM) N(R8G8B8A8_UINT) N(R8G8B8A8_SRGB) N(B8G8R8A8_UNORM) N(B8G8R8A8_SRGB) N(A2B10G10R10_UNORM_PACK32)
    N(R16_UNORM) N(R16_UINT) N(R16_SFLOAT) N(R16G16_UNORM) N(R16G16_SFLOAT) N(R16G16B16A16_UNORM) N(R16G16B16A16_SFLOAT)
    N(R32_UINT) N(R32_SFLOAT) N(R32G32_UINT) N(R32G32_SFLOAT) N(R32G32B32A32_UINT) N(R32G32B32A32_SFLOAT) N(R16G16_UINT)
    N(R16G16B16A16_UINT) N(B10G11R11_UFLOAT_PACK32)
    N(E5B9G9R9_UFLOAT_PACK32) N(R5G6B5_UNORM_PACK16) N(A1R5G5B5_UNORM_PACK16) N(D16_UNORM) N(D32_SFLOAT)
    N(D24_UNORM_S8_UINT) N(D32_SFLOAT_S8_UINT) N(S8_UINT) N(BC1_RGB_UNORM_BLOCK) N(BC1_RGB_SRGB_BLOCK)
    N(BC1_RGBA_UNORM_BLOCK) N(BC1_RGBA_SRGB_BLOCK) N(BC2_UNORM_BLOCK) N(BC2_SRGB_BLOCK) N(BC3_UNORM_BLOCK)
    N(BC3_SRGB_BLOCK) N(BC4_UNORM_BLOCK) N(BC4_SNORM_BLOCK) N(BC5_UNORM_BLOCK) N(BC5_SNORM_BLOCK)
    N(BC6H_UFLOAT_BLOCK) N(BC6H_SFLOAT_BLOCK) N(BC7_UNORM_BLOCK) N(BC7_SRGB_BLOCK)
#undef N
    default:
        if (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) {  // (UNORM / SRGB pairs in order)
            static const char *const dim[] = {"4x4", "5x4", "5x5", "6x5", "6x6", "8x5", "8x6", "8x8", "10x5", "10x6", "10x8",
                                              "10x10", "12x10", "12x12"};
            int i = f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
            snprintf(buf, n, "ASTC_%s_%s_BLOCK", dim[i / 2], i & 1 ? "SRGB" : "UNORM");
        } else snprintf(buf, n, "vk%d", (int)f);
        return buf;
    }
}

static inline int tt_by_live(const TtRow *a, const TtRow *b) {
    uint64_t x = a->live + a->retired, y = b->live + b->retired;
    return x > y ? -1 : x < y;
}
static inline int tt_by_cpu(const TtRow *a, const TtRow *b) { return a->cpu_ns > b->cpu_ns ? -1 : a->cpu_ns < b->cpu_ns; }

// Up to n row indices where keep() holds, ordered by cmp
static inline int tt_sorted(const TtState *s, int *out, int n, bool (*keep)(const TtRow *),
                            int (*cmp)(const TtRow *, const TtRow *)) {
    int m = 0;
    for (int i = 0; i < TT_MAX_ROWS; i++) {
        if (i >= s->nrow && i != TT_MAX_ROWS - 1) continue;
        if (!keep(&s->row[i])) continue;
        if (m == n && cmp(&s->row[i], &s->row[out[n - 1]]) >= 0) continue;  // (no better than the n kept)
        int j = m < n ? m++ : n - 1;  // (appended, or in the place of the last)
        while (j > 0 && cmp(&s->row[i], &s->row[out[j - 1]]) < 0) out[j] = out[j - 1], j--;
        out[j] = i;
    }
    return m;
}
static inline bool tt_keep_live(const TtRow *r) { return r->live || r->retired || r->images; }
static inline bool tt_keep_cpu(const TtRow *r) { return r->levels != 0; }
static inline bool tt_keep_shadow(const TtRow *r) { return r->sh_events != 0; }

typedef void (*TtEmit)(void *ctx, const char *line);

static inline void tt_label(const TtRow *r, char *buf, size_t n) {
    char a[32], b[32];
    if (r->nvn == 0xFFFFFFFFu) snprintf(buf, n, "other");
    else snprintf(buf, n, "%-9s nvn %#x %s -> %s", tt_kind_names[r->kind], r->nvn, tt_vk_name(r->src, a, sizeof a),
                  tt_vk_name(r->dst, b, sizeof b));
}

// The window's tables, then a new window: residency by memory, uploads by CPU time, shadow resolves
static inline void tt_window(TtState *s, uint64_t now_ns, uint64_t frame, TtEmit emit, void *ctx) {
    char line[320], label[96];
    const double MiB = 1048576.0;
    if (!s->win_ns) { s->win_ns = now_ns, s->win_frame = frame; return; }
    double secs = (now_ns - s->win_ns) / 1e9;
    uint64_t frames = frame - s->win_frame;
    double per = frames ? 1.0 / (double)frames : 0;
    int idx[TT_TOP];
    snprintf(line, sizeof line, "[texture-trace] residency: live %.1fMiB in %llu images (guest %.1fMiB), peak %.1fMiB, "
             "retired in flight %.1fMiB; window %.2fs %llu frames",
             s->live / MiB, (unsigned long long)s->images, s->guest / MiB, s->peak / MiB, s->retired / MiB, secs,
             (unsigned long long)frames);
    emit(ctx, line);
    int n = tt_sorted(s, idx, TT_TOP, tt_keep_live, tt_by_live);
    for (int k = 0; k < n; k++) {
        const TtRow *r = &s->row[idx[k]];
        tt_label(r, label, sizeof label);
        snprintf(line, sizeof line, "[texture-trace]   live %8.2fMiB peak %8.2fMiB retired %6.2fMiB guest %7.2fMiB x%.2f "
                 "%5llu images (made %llu freed %llu) %s",
                 r->live / MiB, r->peak / MiB, r->retired / MiB, r->guest / MiB, r->guest ? (double)r->live / r->guest : 0.0,
                 (unsigned long long)r->images, (unsigned long long)r->created, (unsigned long long)r->freed, label);
        emit(ctx, line);
    }
    uint64_t lv = 0, cpu = 0;
    for (int i = 0; i < TT_MAX_ROWS; i++) lv += s->row[i].levels, cpu += s->row[i].cpu_ns;
    if (lv) {
        snprintf(line, sizeof line, "[texture-trace] uploads by CPU time: %llu levels, %.3fms (%.3fms a frame)",
                 (unsigned long long)lv, cpu / 1e6, cpu / 1e6 * per);
        emit(ctx, line);
        n = tt_sorted(s, idx, TT_TOP, tt_keep_cpu, tt_by_cpu);
        for (int k = 0; k < n; k++) {
            const TtRow *r = &s->row[idx[k]];
            tt_label(r, label, sizeof label);
            snprintf(line, sizeof line, "[texture-trace]   cpu %8.3fms max %7.3fms %6llu levels %8llu blocks in %7.2fMiB "
                     "staging %7.2fMiB %s",
                     r->cpu_ns / 1e6, r->max_ns / 1e6, (unsigned long long)r->levels, (unsigned long long)r->blocks,
                     r->in_bytes / MiB, r->staging / MiB, label);
            emit(ctx, line);
        }
    }
    s->windows++;
    if (!s->sh_events) s->quiet_windows++;
    snprintf(line, sizeof line, "[texture-trace] bc-shadow: %llu resolves in %llu of %llu frames, %llu slices %llu levels, "
             "read %.2fMiB up %.2fMiB, wait %.3fms (max %.3fms, frame max %.3fms, %.3fms a frame), decode %.3fms, record %.3fms; "
             "windows without one %llu of %llu",
             (unsigned long long)s->sh_events, (unsigned long long)s->sh_frames, (unsigned long long)frames,
             (unsigned long long)s->sh_slices, (unsigned long long)s->sh_levels, s->sh_read / MiB, s->sh_up / MiB,
             s->sh_wait_ns / 1e6, s->sh_max_wait_ns / 1e6, s->sh_max_frame_wait_ns / 1e6, s->sh_wait_ns / 1e6 * per,
             s->sh_cpu_ns / 1e6, s->sh_rec_ns / 1e6, (unsigned long long)s->quiet_windows, (unsigned long long)s->windows);
    emit(ctx, line);
    if (s->sh_events) {
        n = tt_sorted(s, idx, TT_TOP, tt_keep_shadow, tt_by_cpu);  // (any order: few)
        for (int k = 0; k < n; k++) {
            const TtRow *r = &s->row[idx[k]];
            tt_label(r, label, sizeof label);
            snprintf(line, sizeof line, "[texture-trace]   shadow %llu resolves wait %.3fms (max %.3fms) decode %.3fms %s",
                     (unsigned long long)r->sh_events, r->sh_wait_ns / 1e6, r->sh_max_wait_ns / 1e6, r->sh_cpu_ns / 1e6, label);
            emit(ctx, line);
        }
    }
    for (int i = 0; i < TT_MAX_ROWS; i++) {
        TtRow *r = &s->row[i];
        r->levels = r->blocks = r->in_bytes = r->staging = r->cpu_ns = r->max_ns = 0;
        r->sh_events = r->sh_wait_ns = r->sh_max_wait_ns = r->sh_cpu_ns = 0;
    }
    s->sh_events = s->sh_slices = s->sh_levels = s->sh_read = s->sh_up = s->sh_wait_ns = s->sh_max_wait_ns = 0;
    s->sh_cpu_ns = s->sh_rec_ns = s->sh_frames = s->sh_frame_wait_ns = s->sh_max_frame_wait_ns = 0;
    s->win_ns = now_ns, s->win_frame = frame;
}
