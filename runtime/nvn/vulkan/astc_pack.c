// Bounded single-fd segmented LZ4 disk cache (cache/astc_cache.pack) for CPU-transcoded BC textures.
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__) || defined(__ANDROID__)
#include <sys/resource.h>
#endif
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "astc_pack.h"
#include "lz4.h"

#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#define VK_ASTC_CRC32C_HW 1
#else
#define VK_ASTC_CRC32C_HW 0
#endif

static uint32_t astc_crc32c_scalar_update(uint32_t crc, const void *data, size_t len) {
    static uint32_t tab[256];
    static _Atomic int init;
    if (!atomic_load_explicit(&init, memory_order_acquire)) {
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t c = i;
            for (int b = 0; b < 8; b++) c = (c & 1u) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
            tab[i] = c;
        }
        atomic_store_explicit(&init, 1, memory_order_release);
    }
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++) crc = tab[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

static uint32_t astc_crc32c_update(uint32_t crc, const void *data, size_t len) {
#if VK_ASTC_CRC32C_HW
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (len >= 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        crc = __crc32cd(crc, v);
        p += 8; len -= 8;
    }
    while (len >= 4) {
        uint32_t v;
        memcpy(&v, p, 4);
        crc = __crc32cw(crc, v);
        p += 4; len -= 4;
    }
    while (len--) crc = __crc32cb(crc, *p++);
    return ~crc;
#else
    return astc_crc32c_scalar_update(crc, data, len);
#endif
}

static uint32_t astc_crc32c(const void *data, size_t len) { return astc_crc32c_update(0u, data, len); }


#if defined(__ANDROID__) && !defined(LARECOMP_STANDALONE_TEST)
#include "../../platform.h"
#include "../../rt.h"
#include "watchdog.h"
#define APK_LOG(...) LOG(__VA_ARGS__)
#define APK_WD_ENTER(arg) WdMark _apk_wm = vk_wd_enter(WD_R_BC_DECODE, (uint64_t)(arg))
#define APK_WD_LEAVE() vk_wd_leave(_apk_wm)
#else
#define APK_LOG(...) ((void)0)
#define APK_WD_ENTER(arg) ((void)(arg))
#define APK_WD_LEAVE() ((void)0)
#endif

#define ASTC_PACK_DEFAULT_PATH "cache/astc_cache.pack"
#define ASTC_REC_COMMITTED     (1u << 16)
#define ASTC_QUEUE_MAX_BYTES   (32u * 1024u * 1024u)
#define ASTC_QUEUE_MAX_JOBS    64u

/* Numeric VK_FORMAT_BC* constants (vulkan_core.h) so astc_pack.c compiles cleanly without Vulkan headers. */
enum {
    APK_VK_BC1_RGB_UNORM  = 131,
    APK_VK_BC1_RGB_SRGB   = 132,
    APK_VK_BC1_RGBA_UNORM = 133,
    APK_VK_BC1_RGBA_SRGB  = 134,
    APK_VK_BC2_UNORM      = 135,
    APK_VK_BC2_SRGB       = 136,
    APK_VK_BC3_UNORM      = 137,
    APK_VK_BC3_SRGB       = 138,
    APK_VK_BC4_UNORM      = 139,
    APK_VK_BC4_SNORM      = 140,
    APK_VK_BC5_UNORM      = 141,
    APK_VK_BC5_SNORM      = 142,
    APK_VK_BC6H_UFLOAT    = 143,
    APK_VK_BC6H_SFLOAT    = 144,
    APK_VK_BC7_UNORM      = 145,
    APK_VK_BC7_SRGB       = 146,
};

static inline uint64_t apk_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline uint64_t apk_align16(uint64_t v) {
    return (v + 15ull) & ~15ull;
}

static inline uint64_t apk_seg_base(const AstcPack *p, uint32_t seg) {
    return (uint64_t)sizeof(AstcPackFileHdr) + (uint64_t)seg * p->seg_bytes;
}

static inline uint64_t apk_slot_hash(uint64_t hi, uint64_t lo) {
    uint64_t x = hi ^ (lo * 0x9E3779B97F4A7C15ull);
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static bool apk_pread_all(int fd, void *dst, size_t n, uint64_t off) {
    uint8_t *p = (uint8_t *)dst;
    while (n) {
        ssize_t r = pread(fd, p, n, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += (size_t)r;
        n -= (size_t)r;
        off += (uint64_t)r;
    }
    return true;
}

static bool apk_pwrite_all(int fd, const void *src, size_t n, uint64_t off) {
    const uint8_t *p = (const uint8_t *)src;
    while (n) {
        ssize_t w = pwrite(fd, p, n, (off_t)off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += (size_t)w;
        n -= (size_t)w;
        off += (uint64_t)w;
    }
    return true;
}

bool astc_pack_format_eligible(uint32_t bc_vk_fmt, uint32_t dst_vk_fmt, uint32_t wb, uint32_t hb,
                               bool bc1_large_on, bool *out_allow_low_ratio) {
    (void)dst_vk_fmt;
    if (out_allow_low_ratio) *out_allow_low_ratio = false;
    uint64_t nblocks = (uint64_t)wb * (uint64_t)hb;

    /* Thresholds empirically tuned on SM-X730 (Android 16 FUSE + UFS 3.1 + ARMv9.2-A NEON):
     * - Tiny mip tails (< 4 KiB ASTC) decode in < 12 us on CPU vs ~100-250 us FUSE pread IPC.
     * - BC2/BC3/BC4/BC5/BC6H/BC7 pay 2.5-8+ ms/MiB on CPU, beating even uncompressed UFS pread
     *   by 4x-15x (allow_low_ratio=true avoids rejecting detailed high-entropy textures).
     * - BC1 uses fast 4-thread NEON (~3.5 GiB/s) on 1024x1024+ arrays (> 16384 blocks), beating
     *   single-threaded FUSE pread+LZ4; caching [512..16384] blocks captures world props without
     *   regressing giant 57 MiB terrain array uploads or bloating disk footprint. */
    switch (bc_vk_fmt) {
    case APK_VK_BC1_RGB_UNORM:
    case APK_VK_BC1_RGB_SRGB:
    case APK_VK_BC1_RGBA_UNORM:
    case APK_VK_BC1_RGBA_SRGB:
        if (nblocks < 512u) return false;   /* < 8 KiB ASTC: faster on CPU than FUSE pread */
        if (nblocks < 4096u) return true;   /* single-threaded on render thread (3.4 ms/MiB CPU) */
        if (nblocks <= 16384u) return bc1_large_on; /* 256x256..512x512 world props */
        return false;                       /* > 512x512: 4T NEON bc1_to_astc beats FUSE pread */
    case APK_VK_BC2_UNORM:
    case APK_VK_BC2_SRGB:
    case APK_VK_BC3_UNORM:
    case APK_VK_BC3_SRGB:
    case APK_VK_BC4_UNORM:
    case APK_VK_BC4_SNORM:
    case APK_VK_BC5_UNORM:
    case APK_VK_BC5_SNORM:
        if (nblocks < 256u) return false;   /* < 4 KiB ASTC/EAC: faster on CPU than FUSE pread */
        if (out_allow_low_ratio) *out_allow_low_ratio = true;
        return true;
    case APK_VK_BC6H_UFLOAT:
    case APK_VK_BC6H_SFLOAT:
    case APK_VK_BC7_UNORM:
    case APK_VK_BC7_SRGB:
        if (nblocks < 64u) return false;    /* BC6H/BC7 decode is very expensive even at 32x32 */
        if (out_allow_low_ratio) *out_allow_low_ratio = true;
        return true;
    default:
        return false;
    }
}

void astc_pack_make_key(uint32_t bc_vk_fmt, uint32_t dst_vk_fmt, uint8_t dst_mode, uint32_t wb, uint32_t hb,
                        const uint8_t *blocks, size_t in_bytes, uint64_t *out_hi, uint64_t *out_lo) {
    struct {
        uint32_t bc_fmt;
        uint32_t dst_fmt;
        uint32_t wb;
        uint32_t hb;
        uint64_t in_bytes;
        uint8_t dst_mode;
        uint8_t ver;
        uint8_t pad[6];
    } meta = {bc_vk_fmt, dst_vk_fmt, wb, hb, (uint64_t)in_bytes, dst_mode, 2u, {0}};

    /* Single-pass split CRC32C covers 100% of input bytes once (2x faster than full + split). */
    uint32_t meta_crc = astc_crc32c(&meta, sizeof meta);
    size_t half = in_bytes / 2;
    uint32_t lo_crc = half ? astc_crc32c(blocks, half) : 0u;
    uint32_t hi_crc = (in_bytes > half) ? astc_crc32c(blocks + half, in_bytes - half) : 0u;

    /* Mix 64-byte edge/mid samples into an independent 64-bit stream to eliminate 32-bit collisions. */
    uint64_t aux = 0x9E3779B97F4A7C15ull ^ ((uint64_t)meta_crc << 32) ^ (uint64_t)in_bytes;
    size_t sample_offs[3] = {0, half, in_bytes > 64 ? in_bytes - 64 : 0};
    for (int s = 0; s < 3; s++) {
        size_t o = sample_offs[s];
        size_t take = in_bytes > o ? (in_bytes - o < 64 ? in_bytes - o : 64) : 0;
        for (size_t i = 0; i + 8 <= take; i += 8) {
            uint64_t w;
            memcpy(&w, blocks + o + i, 8);
            aux = (aux ^ w) * 0xBF58476D1CE4E5B9ull;
            aux ^= aux >> 29;
        }
    }

    uint64_t k_hi = ((uint64_t)lo_crc << 32) | (uint64_t)meta_crc;
    uint64_t k_lo = (((uint64_t)hi_crc << 32) | (uint64_t)(lo_crc ^ hi_crc)) ^ aux;
    k_hi = apk_slot_hash(k_hi, k_lo ^ (uint64_t)bc_vk_fmt);
    k_lo = apk_slot_hash(k_lo, k_hi ^ (uint64_t)dst_vk_fmt);
    if (!k_hi && !k_lo) k_hi = 1;
    *out_hi = k_hi;
    *out_lo = k_lo;
}

static bool apk_index_grow_locked(AstcPack *p, size_t min_cap) {
    size_t new_cap = p->cap ? p->cap * 2 : 8192u;
    while (new_cap < min_cap) new_cap *= 2;
    AstcPackSlot *ns = (AstcPackSlot *)calloc(new_cap, sizeof *ns);
    if (!ns) return false;
    size_t mask = new_cap - 1;
    size_t live = 0;
    for (size_t i = 0; i < p->cap; i++) {
        if (!p->slots[i].occupied || !p->slots[i].raw_size) continue;
        size_t pos = (size_t)(apk_slot_hash(p->slots[i].key_hi, p->slots[i].key_lo) & mask);
        while (ns[pos].occupied) pos = (pos + 1) & mask;
        ns[pos] = p->slots[i];
        live++;
    }
    free(p->slots);
    p->slots = ns;
    p->cap = new_cap;
    p->count = live;
    return true;
}

static AstcPackSlot *apk_find_locked(const AstcPack *p, uint64_t hi, uint64_t lo) {
    if (!p->slots || !p->cap) return NULL;
    size_t mask = p->cap - 1;
    size_t pos = (size_t)(apk_slot_hash(hi, lo) & mask);
    for (size_t probe = 0; probe < p->cap; probe++) {
        AstcPackSlot *s = &p->slots[pos];
        if (!s->occupied) return NULL;
        if (s->key_hi == hi && s->key_lo == lo) return s->raw_size ? s : NULL;
        pos = (pos + 1) & mask;
    }
    return NULL;
}

static bool apk_upsert_locked(AstcPack *p, const AstcPackSlot *entry) {
    if (!p->slots || (p->count + 1) * 10 >= p->cap * 6) {
        if (!apk_index_grow_locked(p, p->cap ? p->cap * 2 : 8192u)) return false;
    }
    size_t mask = p->cap - 1;
    size_t pos = (size_t)(apk_slot_hash(entry->key_hi, entry->key_lo) & mask);
    for (;;) {
        AstcPackSlot *s = &p->slots[pos];
        if (!s->occupied) {
            *s = *entry;
            s->occupied = 1;
            p->count++;
            return true;
        }
        if (s->key_hi == entry->key_hi && s->key_lo == entry->key_lo) {
            if (!s->raw_size) p->count++;
            *s = *entry;
            s->occupied = 1;
            return true;
        }
        pos = (pos + 1) & mask;
    }
}

/* Rebuilds the index dropping all slots belonging to evicted segment seg_idx (caller holds idx_lock wrlock). */
static void apk_evict_segment_slots_locked(AstcPack *p, uint32_t seg_idx) {
    if (!p->slots || !p->cap) return;
    AstcPackSlot *ns = (AstcPackSlot *)calloc(p->cap, sizeof *ns);
    if (!ns) {
        for (size_t i = 0; i < p->cap; i++) {
            if (p->slots[i].occupied && p->slots[i].seg_idx == seg_idx && p->slots[i].raw_size) {
                p->slots[i].raw_size = 0;
                if (p->count) p->count--;
            }
        }
        return;
    }
    size_t mask = p->cap - 1;
    size_t live = 0;
    for (size_t i = 0; i < p->cap; i++) {
        if (!p->slots[i].occupied || !p->slots[i].raw_size || p->slots[i].seg_idx == seg_idx) continue;
        size_t pos = (size_t)(apk_slot_hash(p->slots[i].key_hi, p->slots[i].key_lo) & mask);
        while (ns[pos].occupied) pos = (pos + 1) & mask;
        ns[pos] = p->slots[i];
        live++;
    }
    free(p->slots);
    p->slots = ns;
    p->count = live;
}

static bool apk_write_file_hdr(int fd, uint32_t num_segs, uint64_t seg_bytes) {
    AstcPackFileHdr fh;
    memset(&fh, 0, sizeof fh);
    memcpy(fh.magic, ASTC_PACK_FILE_MAGIC, 8);
    fh.version = ASTC_PACK_VERSION;
    fh.num_segs = num_segs;
    fh.seg_bytes = seg_bytes;
    fh.created_ns = apk_now_ns();
    fh.header_crc = astc_crc32c(&fh, offsetof(AstcPackFileHdr, header_crc));
    return apk_pwrite_all(fd, &fh, sizeof fh, 0);
}

static bool apk_write_seg_hdr(const AstcPack *p, uint32_t seg, uint64_t gen_id) {
    AstcPackSegHdr sh;
    memset(&sh, 0, sizeof sh);
    sh.magic = ASTC_PACK_SEG_MAGIC;
    sh.seg_idx = seg;
    sh.gen_id = gen_id;
    sh.header_crc = astc_crc32c(&sh, offsetof(AstcPackSegHdr, header_crc));
    return apk_pwrite_all(p->fd, &sh, sizeof sh, apk_seg_base(p, seg));
}

static bool apk_validate_rec(const AstcPackRecHdr *rh, uint64_t expect_gen, uint64_t rel_off, uint64_t seg_limit) {
    if (rh->magic != ASTC_PACK_REC_MAGIC) return false;
    if (!(rh->flags & ASTC_REC_COMMITTED)) return false;
    if (rh->gen_id != expect_gen) return false;
    if (!rh->raw_size || rh->raw_size > ASTC_PACK_MAX_RAW) return false;
    if (!rh->comp_size || rh->comp_size > rh->raw_size) return false;
    if (rel_off + sizeof(AstcPackRecHdr) + rh->comp_size > seg_limit) return false;
    return astc_crc32c(rh, offsetof(AstcPackRecHdr, header_crc)) == rh->header_crc;
}

static uint64_t apk_compute_data_end(const AstcPack *p) {
    uint64_t end = sizeof(AstcPackFileHdr);
    for (uint32_t s = 0; s < p->num_segs; s++) {
        if (!p->seg_gen[s]) continue;
        uint64_t seg_pos = apk_align16(p->seg_write_pos[s]);
        if (seg_pos > p->seg_bytes) seg_pos = p->seg_bytes;
        uint64_t seg_end = apk_seg_base(p, s) + seg_pos;
        if (seg_end > end) end = seg_end;
    }
    return apk_align16(end);
}

/* Caller must hold write_lock. Invalidates any persisted trailing footer before mutating segments so
 * an ungraceful crash always falls back to the segment-header scan and never reads stale wrap-around state. */
static void apk_invalidate_footer_locked(AstcPack *p) {
    if (!p || !p->footer_on_disk || p->fd < 0) return;
    static const uint8_t zeros[16] = {0};
    (void)apk_pwrite_all(p->fd, zeros, sizeof zeros, p->footer_data_end);
    (void)ftruncate(p->fd, (off_t)p->footer_data_end);
    p->footer_on_disk = false;
    atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
}

/* Caller must hold write_lock. Serializes only live compacted slots matching active segment generations
 * into a single-read trailing index footer so cold opens stay < 5 ms even at full 768 MiB. */
static bool apk_write_footer_locked(AstcPack *p) {
    if (!p || p->fd < 0) return false;
    pthread_rwlock_rdlock(&p->idx_lock);
    size_t cap = p->cap;
    uint32_t live = 0;
    for (size_t i = 0; i < cap; i++) {
        const AstcPackSlot *s = &p->slots[i];
        if (s->occupied && s->raw_size && s->seg_idx < p->num_segs &&
            p->seg_gen[s->seg_idx] != 0 && s->gen_id == p->seg_gen[s->seg_idx]) {
            live++;
        }
    }
    AstcPackSlot *arr = live ? (AstcPackSlot *)calloc((size_t)live, sizeof *arr) : NULL;
    if (live && !arr) {
        pthread_rwlock_unlock(&p->idx_lock);
        return false;
    }
    uint32_t n = 0;
    for (size_t i = 0; i < cap && n < live; i++) {
        const AstcPackSlot *s = &p->slots[i];
        if (!s->occupied || !s->raw_size || s->seg_idx >= p->num_segs ||
            !p->seg_gen[s->seg_idx] || s->gen_id != p->seg_gen[s->seg_idx])
            continue;
        arr[n] = *s;
        arr[n].pad = 0;
        arr[n].pad2 = 0;
        n++;
    }
    pthread_rwlock_unlock(&p->idx_lock);

    uint64_t data_end = apk_compute_data_end(p);
    uint8_t sentinel[16];
    memset(sentinel, 0, sizeof sentinel);
    memcpy(sentinel, ASTC_PACK_TABLE_MAGIC, 7);

    bool ok = apk_pwrite_all(p->fd, sentinel, sizeof sentinel, data_end);
    uint64_t table_off = data_end + sizeof sentinel;
    uint64_t table_bytes = (uint64_t)n * sizeof(AstcPackSlot);
    if (ok && table_bytes) {
        ok = apk_pwrite_all(p->fd, arr, (size_t)table_bytes, table_off);
    }

    AstcPackFooter ft;
    memset(&ft, 0, sizeof ft);
    memcpy(ft.magic, ASTC_PACK_FOOTER_MAGIC, 7);
    ft.version = ASTC_PACK_VERSION;
    ft.num_segs = p->num_segs;
    ft.seg_bytes = p->seg_bytes;
    ft.data_end = data_end;
    ft.table_bytes = table_bytes;
    ft.next_gen = p->next_gen;
    for (uint32_t s = 0; s < ASTC_PACK_NUM_SEGS; s++) {
        ft.seg_gen[s] = p->seg_gen[s];
        ft.seg_write_pos[s] = p->seg_gen[s] ? p->seg_write_pos[s] : 0ull;
    }
    ft.entry_count = n;
    ft.active_seg = p->active_seg;
    ft.table_crc = table_bytes ? astc_crc32c(arr, (size_t)table_bytes) : 0u;
    ft.footer_crc = astc_crc32c(&ft, offsetof(AstcPackFooter, footer_crc));
    free(arr);

    uint64_t ft_off = table_off + table_bytes;
    if (ok) ok = apk_pwrite_all(p->fd, &ft, sizeof ft, ft_off);
    if (ok && ftruncate(p->fd, (off_t)(ft_off + sizeof ft)) != 0) ok = false;
    if (ok) {
        p->footer_data_end = data_end;
        p->footer_on_disk = true;
        atomic_store_explicit(&p->footer_dirty, false, memory_order_release);
    }
    return ok;
}

static bool apk_try_load_footer(AstcPack *p, int fd, uint64_t fsz) {
    const uint64_t min_sz = sizeof(AstcPackFileHdr) + 16ull + sizeof(AstcPackFooter);
    if (fsz < min_sz) return false;

    AstcPackFooter ft;
    if (!apk_pread_all(fd, &ft, sizeof ft, fsz - sizeof ft)) return false;
    if (memcmp(ft.magic, ASTC_PACK_FOOTER_MAGIC, 8) != 0 || ft.version != ASTC_PACK_VERSION) return false;
    if (ft.num_segs != p->num_segs || ft.seg_bytes != p->seg_bytes) return false;
    if (astc_crc32c(&ft, offsetof(AstcPackFooter, footer_crc)) != ft.footer_crc) return false;
    if (ft.data_end < sizeof(AstcPackFileHdr) || ft.entry_count > 2000000u) return false;
    if (ft.table_bytes != (uint64_t)ft.entry_count * sizeof(AstcPackSlot)) return false;
    if (ft.data_end + 16ull + ft.table_bytes + sizeof(AstcPackFooter) != fsz) return false;
    if (ft.active_seg >= p->num_segs || !ft.seg_gen[ft.active_seg]) return false;

    /* Validate per-segment generation headers on disk (<= 8 tiny 64 B reads) so wrap-around evictions
     * after an ungraceful crash can never be masked by a stale EOF footer. */
    uint64_t max_gen = 0;
    for (uint32_t s = 0; s < p->num_segs; s++) {
        uint64_t base = apk_seg_base(p, s);
        if (ft.seg_gen[s] != 0) {
            if (ft.seg_write_pos[s] < sizeof(AstcPackSegHdr) || ft.seg_write_pos[s] > p->seg_bytes) return false;
            if (base + ft.seg_write_pos[s] > ft.data_end) return false;
            for (uint32_t j = 0; j < s; j++) {
                if (ft.seg_gen[j] == ft.seg_gen[s]) return false;
            }
            AstcPackSegHdr sh;
            if (!apk_pread_all(fd, &sh, sizeof sh, base)) return false;
            if (sh.magic != ASTC_PACK_SEG_MAGIC || sh.seg_idx != s || sh.gen_id != ft.seg_gen[s] ||
                astc_crc32c(&sh, offsetof(AstcPackSegHdr, header_crc)) != sh.header_crc)
                return false;
            if (ft.seg_gen[s] > max_gen) max_gen = ft.seg_gen[s];
        } else {
            if (ft.seg_write_pos[s] != 0) return false;
            if (base + sizeof(AstcPackSegHdr) <= ft.data_end) {
                AstcPackSegHdr sh;
                if (!apk_pread_all(fd, &sh, sizeof sh, base)) return false;
                if (sh.magic == ASTC_PACK_SEG_MAGIC && sh.seg_idx == s && sh.gen_id != 0 &&
                    astc_crc32c(&sh, offsetof(AstcPackSegHdr, header_crc)) == sh.header_crc)
                    return false;
            }
        }
    }
    if (!max_gen || ft.seg_gen[ft.active_seg] != max_gen || ft.next_gen != max_gen + 1ull) return false;

    /* Probe 1 record header at active_seg's cursor to detect unindexed records written before a power cut.
     * Requires both header_crc AND rec.gen_id == ft.seg_gen[active_seg], so leftover bytes from an evicted
     * older generation never cause false fallback scans. */
    {
        uint64_t abase = apk_seg_base(p, ft.active_seg);
        uint64_t arel = apk_align16(ft.seg_write_pos[ft.active_seg]);
        uint64_t alim = (abase + p->seg_bytes <= ft.data_end) ? p->seg_bytes
                        : (ft.data_end > abase ? ft.data_end - abase : 0ull);
        if (arel + sizeof(AstcPackRecHdr) <= alim) {
            AstcPackRecHdr probe;
            if (!apk_pread_all(fd, &probe, sizeof probe, abase + arel)) return false;
            if (apk_validate_rec(&probe, ft.seg_gen[ft.active_seg], arel, alim)) return false;
        }
    }

    size_t total_read = (size_t)(16ull + ft.table_bytes);
    uint8_t *buf = (uint8_t *)malloc(total_read);
    if (!buf) return false;
    bool ok = apk_pread_all(fd, buf, total_read, ft.data_end) &&
              memcmp(buf, ASTC_PACK_TABLE_MAGIC, 8) == 0;
    const AstcPackSlot *entries = (const AstcPackSlot *)(buf + 16);
    if (ok && ft.table_bytes) {
        ok = astc_crc32c(entries, (size_t)ft.table_bytes) == ft.table_crc;
    }
    if (ok && ft.entry_count) {
        size_t need_cap = 8192u;
        while ((size_t)ft.entry_count * 10u >= need_cap * 6u) need_cap *= 2u;
        if (!apk_index_grow_locked(p, need_cap)) ok = false;
    }
    for (uint32_t i = 0; ok && i < ft.entry_count; i++) {
        const AstcPackSlot *s = &entries[i];
        if (!s->occupied || s->seg_idx >= p->num_segs || !ft.seg_gen[s->seg_idx] ||
            s->gen_id != ft.seg_gen[s->seg_idx] ||
            !s->raw_size || s->raw_size > ASTC_PACK_MAX_RAW ||
            !s->comp_size || s->comp_size > s->raw_size) {
            ok = false;
            break;
        }
        uint64_t base = apk_seg_base(p, s->seg_idx);
        uint64_t seg_end = base + ft.seg_write_pos[s->seg_idx];
        uint64_t min_off = base + sizeof(AstcPackSegHdr) + sizeof(AstcPackRecHdr);
        if (s->payload_off < min_off || s->payload_off > seg_end ||
            (uint64_t)s->comp_size > seg_end - s->payload_off) {
            ok = false;
            break;
        }
        if (!apk_upsert_locked(p, s)) ok = false;
    }
    free(buf);

    if (!ok) {
        free(p->slots);
        p->slots = NULL;
        p->cap = 0;
        p->count = 0;
        return false;
    }

    for (uint32_t s = 0; s < p->num_segs; s++) {
        p->seg_gen[s] = ft.seg_gen[s];
        p->seg_write_pos[s] = ft.seg_write_pos[s];
    }
    p->active_seg = ft.active_seg;
    p->next_gen = ft.next_gen;
    p->footer_data_end = ft.data_end;
    p->footer_on_disk = true;
    p->opened_via_footer = true;
    atomic_store_explicit(&p->footer_dirty, false, memory_order_release);
    return true;
}

/* Reusable thread-local scratch buffers (cached RAM) so LZ4 match reads and CRC32C
 * never read back from uncached write-combined Vulkan staging rings. */
static __thread uint8_t *tls_read_buf;
static __thread size_t tls_read_cap;
static __thread uint8_t *tls_raw_buf;
static __thread size_t tls_raw_cap;

static uint8_t *apk_read_scratch(size_t need) {
    if (need > tls_read_cap) {
        size_t cap = need < 65536u ? 65536u : need;
        uint8_t *nb = (uint8_t *)realloc(tls_read_buf, cap);
        if (!nb) return NULL;
        tls_read_buf = nb;
        tls_read_cap = cap;
    }
    return tls_read_buf;
}

static uint8_t *apk_raw_scratch(size_t need) {
    if (need > tls_raw_cap) {
        size_t cap = need < 65536u ? 65536u : need;
        uint8_t *nb = (uint8_t *)realloc(tls_raw_buf, cap);
        if (!nb) return NULL;
        tls_raw_buf = nb;
        tls_raw_cap = cap;
    }
    return tls_raw_buf;
}

static void *apk_writer_main(void *arg) {
    AstcPack *p = (AstcPack *)arg;
#if defined(__ANDROID__) && !defined(LARECOMP_STANDALONE_TEST)
    pthread_setname_np(pthread_self(), "astc-pack-wr");
    setpriority(PRIO_PROCESS, 0, 10);
#if defined(__ANDROID__) && defined(__ELF__)
    { extern bool plat_worker_thread_pin(void) __attribute__((weak)); if (plat_worker_thread_pin) plat_worker_thread_pin(); }
#endif
#endif
    for (;;) {
        pthread_mutex_lock(&p->q_lock);
        while (!p->q_head && !p->wr_stop) pthread_cond_wait(&p->q_more, &p->q_lock);
        if (!p->q_head && p->wr_stop) {
            pthread_mutex_unlock(&p->q_lock);
            break;
        }
        AstcWriteJob *j = p->q_head;
        p->q_head = j->next;
        if (!p->q_head) p->q_tail = NULL;
        p->q_bytes = p->q_bytes >= j->raw_size ? p->q_bytes - j->raw_size : 0;
        if (p->q_count) p->q_count--;
        p->q_busy = true;
        pthread_mutex_unlock(&p->q_lock);

        astc_pack_store_sync(p, j->key_hi, j->key_lo, j->raw_copy, j->raw_size, j->allow_low_ratio != 0);
        free(j->raw_copy);
        free(j);

        pthread_mutex_lock(&p->q_lock);
        p->q_busy = false;
        if (!p->q_head) pthread_cond_broadcast(&p->q_idle);
        pthread_mutex_unlock(&p->q_lock);
    }
    return NULL;
}

bool astc_pack_open(AstcPack *p, const char *path, uint64_t cap_bytes, bool start_async_writer) {
    if (!p || !path || !*path) return false;
    memset(p, 0, sizeof *p);
    p->fd = -1;
    pthread_rwlock_init(&p->idx_lock, NULL);
    for (uint32_t i = 0; i < ASTC_PACK_NUM_SEGS; i++) pthread_rwlock_init(&p->seg_lock[i], NULL);
    pthread_mutex_init(&p->write_lock, NULL);
    pthread_mutex_init(&p->q_lock, NULL);
    pthread_cond_init(&p->q_more, NULL);
    pthread_cond_init(&p->q_idle, NULL);
    snprintf(p->path, sizeof p->path, "%s", path);

    uint64_t seg_bytes = (cap_bytes / ASTC_PACK_NUM_SEGS) & ~4095ull;
    if (seg_bytes < 1024ull * 1024ull) seg_bytes = 1024ull * 1024ull;

    uint64_t t0 = apk_now_ns();
    (void)t0;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;

    struct stat sb;
    if (fstat(fd, &sb) != 0) {
        close(fd);
        return false;
    }
    uint64_t fsz = sb.st_size > 0 ? (uint64_t)sb.st_size : 0ull;
    bool fresh = (fsz == 0);
    if (!fresh) {
        AstcPackFileHdr fh;
        if (fsz < sizeof fh || !apk_pread_all(fd, &fh, sizeof fh, 0) ||
            memcmp(fh.magic, ASTC_PACK_FILE_MAGIC, 8) != 0 ||
            fh.version != ASTC_PACK_VERSION ||
            fh.num_segs != ASTC_PACK_NUM_SEGS ||
            fh.seg_bytes != seg_bytes ||
            astc_crc32c(&fh, offsetof(AstcPackFileHdr, header_crc)) != fh.header_crc) {
            if (ftruncate(fd, 0) != 0) {
                close(fd);
                return false;
            }
            fsz = 0;
            fresh = true;
        }
    }

    p->fd = fd;
    p->num_segs = ASTC_PACK_NUM_SEGS;
    p->seg_bytes = seg_bytes;

    if (fresh) {
        /* Guardrail #3: lazy segment growth — write only 64 B file header + 64 B segment 0 header! */
        if (!apk_write_file_hdr(fd, p->num_segs, p->seg_bytes) || !apk_write_seg_hdr(p, 0, 1)) {
            astc_pack_close(p);
            return false;
        }
        p->seg_gen[0] = 1;
        p->seg_write_pos[0] = sizeof(AstcPackSegHdr);
        p->active_seg = 0;
        p->next_gen = 2;
        atomic_store_explicit(&p->footer_dirty, false, memory_order_release);
    } else if (apk_try_load_footer(p, fd, fsz)) {
        /* Fast single-read index footer succeeded; seg_gen/seg_write_pos/slots restored. */
    } else {
        uint64_t best_gen = 0;
        uint32_t best_seg = 0;
        /* Sort valid segments by gen_id ascending so newer generations win on duplicate keys. */
        uint32_t order[ASTC_PACK_NUM_SEGS];
        uint32_t nvalid = 0;
        for (uint32_t s = 0; s < p->num_segs; s++) {
            uint64_t base = apk_seg_base(p, s);
            if (base + sizeof(AstcPackSegHdr) > fsz) continue;
            AstcPackSegHdr sh;
            if (!apk_pread_all(fd, &sh, sizeof sh, base)) continue;
            if (sh.magic != ASTC_PACK_SEG_MAGIC || sh.seg_idx != s || !sh.gen_id ||
                astc_crc32c(&sh, offsetof(AstcPackSegHdr, header_crc)) != sh.header_crc)
                continue;
            p->seg_gen[s] = sh.gen_id;
            p->seg_write_pos[s] = sizeof(AstcPackSegHdr);
            order[nvalid++] = s;
            if (sh.gen_id > best_gen) {
                best_gen = sh.gen_id;
                best_seg = s;
            }
        }
        /* Insertion sort order[] by seg_gen ascending. */
        for (uint32_t i = 1; i < nvalid; i++) {
            uint32_t x = order[i];
            uint32_t j = i;
            while (j > 0 && p->seg_gen[order[j - 1]] > p->seg_gen[x]) {
                order[j] = order[j - 1];
                j--;
            }
            order[j] = x;
        }
        for (uint32_t oi = 0; oi < nvalid; oi++) {
            uint32_t s = order[oi];
            uint64_t base = apk_seg_base(p, s);
            uint64_t seg_lim = (base + p->seg_bytes <= fsz) ? p->seg_bytes : (fsz - base);
            uint64_t rel = sizeof(AstcPackSegHdr);
            while (rel + sizeof(AstcPackRecHdr) <= seg_lim) {
                AstcPackRecHdr rh;
                if (!apk_pread_all(fd, &rh, sizeof rh, base + rel)) break;
                if (!apk_validate_rec(&rh, p->seg_gen[s], rel, seg_lim)) break;
                AstcPackSlot slot;
                memset(&slot, 0, sizeof slot);
                slot.key_hi = rh.key_hi;
                slot.key_lo = rh.key_lo;
                slot.gen_id = rh.gen_id;
                slot.payload_off = base + rel + sizeof(AstcPackRecHdr);
                slot.raw_size = rh.raw_size;
                slot.comp_size = rh.comp_size;
                slot.raw_crc = rh.raw_crc;
                slot.comp_crc = rh.comp_crc;
                slot.seg_idx = (uint8_t)s;
                slot.rec_flags = (uint8_t)(rh.flags & 0xFFu);
                slot.occupied = 1;
                if (!apk_upsert_locked(p, &slot)) {
                    astc_pack_close(p);
                    return false;
                }
                rel = apk_align16(rel + sizeof(AstcPackRecHdr) + rh.comp_size);
                if (rel > seg_lim) rel = seg_lim;
            }
            p->seg_write_pos[s] = rel;
        }
        if (best_gen == 0) {
            if (!apk_write_seg_hdr(p, 0, 1)) {
                astc_pack_close(p);
                return false;
            }
            p->seg_gen[0] = 1;
            p->seg_write_pos[0] = sizeof(AstcPackSegHdr);
            p->active_seg = 0;
            p->next_gen = 2;
        } else {
            p->active_seg = best_seg;
            p->next_gen = best_gen + 1;
        }
        atomic_store_explicit(&p->footer_dirty, p->count > 0, memory_order_release);
    }

    atomic_store_explicit(&p->open_ok, true, memory_order_release);
    if (start_async_writer) {
        if (pthread_create(&p->wr_thread, NULL, apk_writer_main, p) == 0) p->wr_started = true;
    }
    APK_LOG("[astc-pack] opened %s in %.1f ms (%s): entries=%zu active_seg=%u gen=%llu cap=%.0f MiB file=%.2f MiB\n",
            path, (apk_now_ns() - t0) / 1e6, p->opened_via_footer ? "footer" : "scan",
            p->count, p->active_seg, (unsigned long long)(p->next_gen - 1),
            (p->num_segs * p->seg_bytes) / 1048576.0, fsz / 1048576.0);
    return true;
}

void astc_pack_drain(AstcPack *p) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !p->wr_started) return;
    pthread_mutex_lock(&p->q_lock);
    while (p->q_head || p->q_busy) pthread_cond_wait(&p->q_idle, &p->q_lock);
    pthread_mutex_unlock(&p->q_lock);
}

bool astc_pack_flush(AstcPack *p) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || p->fd < 0) return false;
    astc_pack_drain(p);
    pthread_mutex_lock(&p->write_lock);
    bool ft_ok = !atomic_load_explicit(&p->footer_dirty, memory_order_acquire) || apk_write_footer_locked(p);
    int rc = fsync(p->fd);
    pthread_mutex_unlock(&p->write_lock);
    return ft_ok && rc == 0;
}

void astc_pack_close(AstcPack *p) {
    if (!p) return;
    bool was_open = atomic_exchange_explicit(&p->open_ok, false, memory_order_acq_rel);
    if (p->wr_started) {
        pthread_mutex_lock(&p->q_lock);
        p->wr_stop = true;
        pthread_cond_broadcast(&p->q_more);
        pthread_mutex_unlock(&p->q_lock);
        pthread_join(p->wr_thread, NULL);
        p->wr_started = false;
    }
    while (p->q_head) {
        AstcWriteJob *j = p->q_head;
        p->q_head = j->next;
        free(j->raw_copy);
        free(j);
    }
    p->q_tail = NULL;
    if (p->fd >= 0) {
        if (was_open && atomic_load_explicit(&p->footer_dirty, memory_order_acquire)) {
            pthread_mutex_lock(&p->write_lock);
            apk_write_footer_locked(p);
            pthread_mutex_unlock(&p->write_lock);
        }
        fsync(p->fd);
        close(p->fd);
        p->fd = -1;
    }
    free(p->slots);
    p->slots = NULL;
    p->cap = 0;
    p->count = 0;
    pthread_cond_destroy(&p->q_idle);
    pthread_cond_destroy(&p->q_more);
    pthread_mutex_destroy(&p->q_lock);
    pthread_mutex_destroy(&p->write_lock);
    for (uint32_t i = 0; i < ASTC_PACK_NUM_SEGS; i++) pthread_rwlock_destroy(&p->seg_lock[i]);
    pthread_rwlock_destroy(&p->idx_lock);
}

bool astc_pack_lookup(AstcPack *p, uint64_t key_hi, uint64_t key_lo, void *dst_out, size_t raw_size) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || p->fd < 0 || !dst_out || !raw_size || raw_size > ASTC_PACK_MAX_RAW) return false;

    APK_WD_ENTER(key_hi);
    AstcPackSlot copy;
    bool found = false;
    pthread_rwlock_rdlock(&p->idx_lock);
    const AstcPackSlot *s = apk_find_locked(p, key_hi, key_lo);
    if (s && s->raw_size == raw_size && s->seg_idx < p->num_segs) {
        copy = *s;
        found = true;
    }
    pthread_rwlock_unlock(&p->idx_lock);

    if (!found) {
        APK_WD_LEAVE();
        atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
        return false;
    }

    uint8_t *cbuf = apk_read_scratch(copy.comp_size);
    if (!cbuf) {
        APK_WD_LEAVE();
        return false;
    }

    /* Hold per-segment rdlock during pread so wrap-around eviction never overwrites bytes under us. */
    pthread_rwlock_rdlock(&p->seg_lock[copy.seg_idx]);
    if (p->seg_gen[copy.seg_idx] != copy.gen_id) {
        pthread_rwlock_unlock(&p->seg_lock[copy.seg_idx]);
        APK_WD_LEAVE();
        atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
        return false;
    }
    bool read_ok = apk_pread_all(p->fd, cbuf, copy.comp_size, copy.payload_off);
    pthread_rwlock_unlock(&p->seg_lock[copy.seg_idx]);
    APK_WD_LEAVE();

    if (!read_ok || astc_crc32c(cbuf, copy.comp_size) != copy.comp_crc) {
        atomic_fetch_add_explicit(&p->crc_errors, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
        pthread_rwlock_wrlock(&p->idx_lock);
        AstcPackSlot *bad = apk_find_locked(p, key_hi, key_lo);
        if (bad && bad->payload_off == copy.payload_off && bad->gen_id == copy.gen_id) {
            bad->raw_size = 0;
            if (p->count) p->count--;
            atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
        }
        pthread_rwlock_unlock(&p->idx_lock);
        return false;
    }

    if (copy.rec_flags & ASTC_REC_FLAG_UNCOMPRESSED) {
        if (copy.comp_size != raw_size || copy.comp_crc != copy.raw_crc) {
            atomic_fetch_add_explicit(&p->crc_errors, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
            return false;
        }
        memcpy(dst_out, cbuf, raw_size);
    } else {
        uint8_t *rbuf = apk_raw_scratch(raw_size);
        if (!rbuf) return false;
        int dec = LZ4_decompress_safe((const char *)cbuf, (char *)rbuf, (int)copy.comp_size, (int)raw_size);
        if (dec != (int)raw_size) {
            atomic_fetch_add_explicit(&p->lz4_errors, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
            return false;
        }
        /* comp_crc already proved 100% disk/FUSE integrity before decompression; avoid a second full-buffer CRC pass. */
        memcpy(dst_out, rbuf, raw_size);
    }

    atomic_fetch_add_explicit(&p->hits, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&p->hit_raw_bytes, raw_size, memory_order_relaxed);
    atomic_fetch_add_explicit(&p->hit_comp_bytes, copy.comp_size, memory_order_relaxed);
    return true;
}

bool astc_pack_store_sync(AstcPack *p, uint64_t key_hi, uint64_t key_lo, const void *raw_data,
                          size_t raw_size, bool allow_low_ratio) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || p->fd < 0 || !raw_data || !raw_size || raw_size > ASTC_PACK_MAX_RAW) return false;
    if (sizeof(AstcPackSegHdr) + sizeof(AstcPackRecHdr) + raw_size > p->seg_bytes) return false;

    /* Fast pre-check before spending CPU on LZ4 compression. */
    pthread_rwlock_rdlock(&p->idx_lock);
    bool exists = apk_find_locked(p, key_hi, key_lo) != NULL;
    pthread_rwlock_unlock(&p->idx_lock);
    if (exists) return true;

    int max_comp = LZ4_compressBound((int)raw_size);
    if (max_comp <= 0) return false;
    uint8_t *comp_buf = (uint8_t *)malloc((size_t)max_comp);
    if (!comp_buf) return false;

    int csz = LZ4_compress_default((const char *)raw_data, (char *)comp_buf, (int)raw_size, max_comp);
    const void *store_ptr = comp_buf;
    size_t store_sz = (csz > 0) ? (size_t)csz : raw_size;
    uint32_t rec_flags = ASTC_REC_COMMITTED;

    if (csz <= 0 || (size_t)csz >= raw_size) {
        if (!allow_low_ratio) {
            free(comp_buf);
            atomic_fetch_add_explicit(&p->skipped_incompressible, 1, memory_order_relaxed);
            return false;
        }
        store_ptr = raw_data;
        store_sz = raw_size;
        rec_flags |= ASTC_REC_FLAG_UNCOMPRESSED;
    } else if (!allow_low_ratio && (uint64_t)store_sz * 100ull >= (uint64_t)raw_size * 85ull) {
        /* Skip poorly compressible BC1/BC3/BC4 payloads that waste UFS bandwidth/space. */
        free(comp_buf);
        atomic_fetch_add_explicit(&p->skipped_incompressible, 1, memory_order_relaxed);
        return false;
    }

    uint32_t raw_crc = astc_crc32c(raw_data, raw_size);
    uint32_t comp_crc = astc_crc32c(store_ptr, store_sz);

    pthread_mutex_lock(&p->write_lock);
    /* Re-check under write_lock for deduplication. */
    pthread_rwlock_rdlock(&p->idx_lock);
    exists = apk_find_locked(p, key_hi, key_lo) != NULL;
    pthread_rwlock_unlock(&p->idx_lock);
    if (exists) {
        pthread_mutex_unlock(&p->write_lock);
        free(comp_buf);
        return true;
    }

    apk_invalidate_footer_locked(p);

    uint32_t seg = p->active_seg;
    uint64_t rec_rel = apk_align16(p->seg_write_pos[seg]);
    uint64_t rec_end = apk_align16(rec_rel + sizeof(AstcPackRecHdr) + store_sz);
    if (rec_end > p->seg_bytes) {
        /* Advance lazily into the next segment; if it held an older generation, evict it O(1). */
        uint32_t next_seg = (seg + 1u) % p->num_segs;
        bool had_data = p->seg_gen[next_seg] != 0;
        uint64_t new_gen = p->next_gen++;

        pthread_rwlock_wrlock(&p->seg_lock[next_seg]);
        bool hdr_ok = apk_write_seg_hdr(p, next_seg, new_gen);
        if (hdr_ok) {
            if (had_data) {
                pthread_rwlock_wrlock(&p->idx_lock);
                apk_evict_segment_slots_locked(p, next_seg);
                pthread_rwlock_unlock(&p->idx_lock);
                atomic_fetch_add_explicit(&p->seg_evictions, 1, memory_order_relaxed);
            }
            p->seg_gen[next_seg] = new_gen;
            p->seg_write_pos[next_seg] = sizeof(AstcPackSegHdr);
            p->active_seg = next_seg;
            atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
        }
        pthread_rwlock_unlock(&p->seg_lock[next_seg]);
        if (!hdr_ok) {
            pthread_mutex_unlock(&p->write_lock);
            free(comp_buf);
            return false;
        }
        seg = next_seg;
        rec_rel = sizeof(AstcPackSegHdr);
        rec_end = apk_align16(rec_rel + sizeof(AstcPackRecHdr) + store_sz);
    }

    uint64_t base = apk_seg_base(p, seg);
    uint64_t payload_off = base + rec_rel + sizeof(AstcPackRecHdr);
    AstcPackRecHdr rh;
    memset(&rh, 0, sizeof rh);
    rh.magic = ASTC_PACK_REC_MAGIC;
    rh.flags = rec_flags;
    rh.gen_id = p->seg_gen[seg];
    rh.key_hi = key_hi;
    rh.key_lo = key_lo;
    rh.raw_size = (uint32_t)raw_size;
    rh.comp_size = (uint32_t)store_sz;
    rh.raw_crc = raw_crc;
    rh.comp_crc = comp_crc;
    rh.header_crc = astc_crc32c(&rh, offsetof(AstcPackRecHdr, header_crc));

    bool ok = apk_pwrite_all(p->fd, store_ptr, store_sz, payload_off) &&
              apk_pwrite_all(p->fd, &rh, sizeof rh, base + rec_rel);
    if (ok) {
        p->seg_write_pos[seg] = rec_end;
        atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
        AstcPackSlot slot;
        memset(&slot, 0, sizeof slot);
        slot.key_hi = key_hi;
        slot.key_lo = key_lo;
        slot.gen_id = rh.gen_id;
        slot.payload_off = payload_off;
        slot.raw_size = rh.raw_size;
        slot.comp_size = rh.comp_size;
        slot.raw_crc = raw_crc;
        slot.comp_crc = comp_crc;
        slot.seg_idx = (uint8_t)seg;
        slot.rec_flags = (uint8_t)(rec_flags & 0xFFu);
        slot.occupied = 1;
        pthread_rwlock_wrlock(&p->idx_lock);
        ok = apk_upsert_locked(p, &slot);
        pthread_rwlock_unlock(&p->idx_lock);
        if (ok) {
            atomic_fetch_add_explicit(&p->stores, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&p->store_raw_bytes, raw_size, memory_order_relaxed);
            atomic_fetch_add_explicit(&p->store_comp_bytes, store_sz, memory_order_relaxed);
        }
    }
    pthread_mutex_unlock(&p->write_lock);
    free(comp_buf);
    return ok;
}

bool astc_pack_can_enqueue(AstcPack *p, size_t raw_size) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !raw_size || raw_size > ASTC_PACK_MAX_RAW || !p->wr_started) return false;
    pthread_mutex_lock(&p->q_lock);
    bool ok = !p->wr_stop && p->q_count < ASTC_QUEUE_MAX_JOBS && p->q_bytes + raw_size <= ASTC_QUEUE_MAX_BYTES;
    pthread_mutex_unlock(&p->q_lock);
    return ok;
}

bool astc_pack_enqueue_owned(AstcPack *p, uint64_t key_hi, uint64_t key_lo, uint8_t *raw_owned,
                             size_t raw_size, bool allow_low_ratio) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !raw_owned || !raw_size || raw_size > ASTC_PACK_MAX_RAW) {
        free(raw_owned);
        return false;
    }
    if (!p->wr_started) {
        bool ok = astc_pack_store_sync(p, key_hi, key_lo, raw_owned, raw_size, allow_low_ratio);
        free(raw_owned);
        return ok;
    }

    pthread_mutex_lock(&p->q_lock);
    if (p->wr_stop || p->q_count >= ASTC_QUEUE_MAX_JOBS || p->q_bytes + raw_size > ASTC_QUEUE_MAX_BYTES) {
        pthread_mutex_unlock(&p->q_lock);
        free(raw_owned);
        atomic_fetch_add_explicit(&p->queue_drops, 1, memory_order_relaxed);
        return false;
    }
    for (const AstcWriteJob *it = p->q_head; it; it = it->next) {
        if (it->key_hi == key_hi && it->key_lo == key_lo) {
            pthread_mutex_unlock(&p->q_lock);
            free(raw_owned);
            return true;
        }
    }
    AstcWriteJob *j = (AstcWriteJob *)malloc(sizeof *j);
    if (!j) {
        pthread_mutex_unlock(&p->q_lock);
        free(raw_owned);
        atomic_fetch_add_explicit(&p->queue_drops, 1, memory_order_relaxed);
        return false;
    }
    j->key_hi = key_hi;
    j->key_lo = key_lo;
    j->raw_size = (uint32_t)raw_size;
    j->allow_low_ratio = allow_low_ratio ? 1u : 0u;
    j->raw_copy = raw_owned;
    j->next = NULL;
    if (p->q_tail) p->q_tail->next = j;
    else p->q_head = j;
    p->q_tail = j;
    p->q_bytes += raw_size;
    p->q_count++;
    pthread_cond_signal(&p->q_more);
    pthread_mutex_unlock(&p->q_lock);
    return true;
}

bool astc_pack_enqueue(AstcPack *p, uint64_t key_hi, uint64_t key_lo, const void *raw_data,
                       size_t raw_size, bool allow_low_ratio) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !raw_data || !raw_size || raw_size > ASTC_PACK_MAX_RAW) return false;
    if (!p->wr_started) return astc_pack_store_sync(p, key_hi, key_lo, raw_data, raw_size, allow_low_ratio);
    if (!astc_pack_can_enqueue(p, raw_size)) {
        atomic_fetch_add_explicit(&p->queue_drops, 1, memory_order_relaxed);
        return false;
    }
    uint8_t *copy = (uint8_t *)malloc(raw_size);
    if (!copy) {
        atomic_fetch_add_explicit(&p->queue_drops, 1, memory_order_relaxed);
        return false;
    }
    memcpy(copy, raw_data, raw_size);
    return astc_pack_enqueue_owned(p, key_hi, key_lo, copy, raw_size, allow_low_ratio);
}

void astc_pack_get_stats(AstcPack *p, AstcPackStats *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire)) return;
    out->hits = atomic_load_explicit(&p->hits, memory_order_relaxed);
    out->misses = atomic_load_explicit(&p->misses, memory_order_relaxed);
    out->stores = atomic_load_explicit(&p->stores, memory_order_relaxed);
    out->skipped_incompressible = atomic_load_explicit(&p->skipped_incompressible, memory_order_relaxed);
    out->queue_drops = atomic_load_explicit(&p->queue_drops, memory_order_relaxed);
    out->crc_errors = atomic_load_explicit(&p->crc_errors, memory_order_relaxed);
    out->lz4_errors = atomic_load_explicit(&p->lz4_errors, memory_order_relaxed);
    out->seg_evictions = atomic_load_explicit(&p->seg_evictions, memory_order_relaxed);
    out->hit_raw_bytes = atomic_load_explicit(&p->hit_raw_bytes, memory_order_relaxed);
    out->hit_comp_bytes = atomic_load_explicit(&p->hit_comp_bytes, memory_order_relaxed);
    out->store_raw_bytes = atomic_load_explicit(&p->store_raw_bytes, memory_order_relaxed);
    out->store_comp_bytes = atomic_load_explicit(&p->store_comp_bytes, memory_order_relaxed);
    out->cap_bytes = (uint64_t)p->num_segs * p->seg_bytes;
    struct stat sb;
    if (p->fd >= 0 && fstat(p->fd, &sb) == 0 && sb.st_size > 0) out->file_bytes = (uint64_t)sb.st_size;
    pthread_rwlock_rdlock(&p->idx_lock);
    out->live_entries = (uint32_t)p->count;
    pthread_rwlock_unlock(&p->idx_lock);
}

/* ------------------------------------------------------------------ global Vulkan runtime singleton */
static AstcPack g_astc_pack;
static pthread_once_t g_astc_pack_once = PTHREAD_ONCE_INIT;
static _Atomic int g_astc_env = -1;
static _Atomic int g_astc_bc1_large_env = -1;

bool vk_astc_pack_enabled(void) {
    int v = atomic_load_explicit(&g_astc_env, memory_order_relaxed);
    if (v < 0) {
        const char *e = getenv("LARECOMP_ASTC_CACHE");
#ifdef __ANDROID__
        v = (!e || atoi(e) != 0) ? 1 : 0;
#else
        v = (e && atoi(e) != 0) ? 1 : 0;
#endif
        atomic_store_explicit(&g_astc_env, v, memory_order_relaxed);
    }
    return v != 0;
}

bool vk_astc_pack_bc1_large_enabled(void) {
    int v = atomic_load_explicit(&g_astc_bc1_large_env, memory_order_relaxed);
    if (v < 0) {
        const char *e = getenv("LARECOMP_ASTC_CACHE_BC1_LARGE");
        /* Empirically locked ON by default for SM-X730 UFS 3.1 (caches medium 256x256..512x512 BC1). */
        v = (!e || atoi(e) != 0) ? 1 : 0;
        atomic_store_explicit(&g_astc_bc1_large_env, v, memory_order_relaxed);
    }
    return v != 0;
}

static void vk_astc_pack_init_once(void) {
    if (!vk_astc_pack_enabled()) return;
    mkdir("cache", 0755);
    uint64_t mb = ASTC_PACK_DEFAULT_MB;
    const char *e = getenv("LARECOMP_ASTC_CACHE_MB");
    if (e && *e) {
        long v = strtol(e, NULL, 10);
        if (v < (long)ASTC_PACK_MIN_MB) v = (long)ASTC_PACK_MIN_MB;
        if (v > (long)ASTC_PACK_MAX_MB) v = (long)ASTC_PACK_MAX_MB;
        mb = (uint64_t)v;
    }
    const char *p_env = getenv("LARECOMP_ASTC_CACHE_PATH");
    const char *pack_path = (p_env && *p_env) ? p_env : ASTC_PACK_DEFAULT_PATH;
    astc_pack_open(&g_astc_pack, pack_path, mb * 1024ull * 1024ull, true);
}

AstcPack *vk_astc_pack_global(void) {
    if (!vk_astc_pack_enabled()) return NULL;
    pthread_once(&g_astc_pack_once, vk_astc_pack_init_once);
    return atomic_load_explicit(&g_astc_pack.open_ok, memory_order_acquire) ? &g_astc_pack : NULL;
}

void vk_astc_pack_drain_and_flush(void) {
    if (atomic_load_explicit(&g_astc_pack.open_ok, memory_order_acquire)) astc_pack_flush(&g_astc_pack);
}

void vk_astc_pack_report(const char *where) {
    (void)where;
    if (!atomic_load_explicit(&g_astc_pack.open_ok, memory_order_acquire)) return;
    AstcPackStats st;
    astc_pack_get_stats(&g_astc_pack, &st);
    if (!st.hits && !st.misses && !st.stores) return;
    APK_LOG("[astc-pack] (%s): entries=%u hits=%llu misses=%llu stores=%llu skip_incomp=%llu drops=%llu "
            "evicts=%llu crc_err=%llu lz4_err=%llu hit_ratio=%.2fx file=%.2f/%.0f MiB bc1_large=%d\n",
            where ? where : "?", st.live_entries, (unsigned long long)st.hits, (unsigned long long)st.misses,
            (unsigned long long)st.stores, (unsigned long long)st.skipped_incompressible,
            (unsigned long long)st.queue_drops, (unsigned long long)st.seg_evictions,
            (unsigned long long)st.crc_errors, (unsigned long long)st.lz4_errors,
            st.hit_comp_bytes ? (double)st.hit_raw_bytes / (double)st.hit_comp_bytes : 0.0,
            st.file_bytes / 1048576.0, st.cap_bytes / 1048576.0, vk_astc_pack_bc1_large_enabled() ? 1 : 0);
}
