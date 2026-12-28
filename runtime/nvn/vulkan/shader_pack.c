// Crash-safe single-fd indexed pack container for SPIR-V and Maxwell .smeta v6 caches.
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/statvfs.h>
#endif
#include <time.h>
#include <unistd.h>

#if defined(__ANDROID__) || defined(SHADER_PACK_ZLIB)
#include <zlib.h>
#define SPK_CODEC 1
#else
#define SPK_CODEC 0
#endif

#include "pack_crc32c.h"
#include "shader_cache.h"
#include "shader_meta_cache.h"
#include "shader_pack.h"
#include "spv_codec.h"

#if defined(__ANDROID__) && !defined(LARECOMP_STANDALONE_TEST)
#include "../../rt.h"
#include "watchdog.h"
#define SPK_LOG(...) LOG(__VA_ARGS__)
#define SPK_WD_ENTER(arg) WdMark _spk_wm = vk_wd_enter(WD_R_PACK_IO, (uint64_t)(arg))
#define SPK_WD_LEAVE() vk_wd_leave(_spk_wm)
#else
#define SPK_LOG(...) ((void)0)
#define SPK_WD_ENTER(arg) ((void)(arg))
#define SPK_WD_LEAVE() ((void)0)
#endif

#define SHADER_PACK_DEFAULT_PATH "cache/shader_cache.pack"
#define SHADER_PACK_LOOSE_DIR    "cache/spirv"
#define SHADER_PACK_COMMITTED    (1u << 16)
#define SHADER_PACK_COMPRESSED   (1u << 17)
#define SHADER_PACK_TAG_SHIFT    18
#define SHADER_PACK_TAG_MASK     0x3FFFu
#define SHADER_PACK_RESERVE      (64ull << 20)

static inline uint64_t spk_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline uint64_t spk_align16(uint64_t v) {
    return (v + 15ull) & ~15ull;
}

static inline uint64_t spk_slot_hash(uint8_t kind, uint64_t h1, uint64_t h2) {
    uint64_t x = h1 ^ (h2 * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)kind * 0xBF58476D1CE4E5B9ull);
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static bool spk_pread_all(int fd, void *dst, size_t n, uint64_t off) {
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

static bool spk_pwrite_all(int fd, const void *src, size_t n, uint64_t off) {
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

static bool spk_index_grow_locked(ShaderPack *p, size_t min_cap) {
    size_t new_cap = p->cap ? p->cap * 2 : 16384u;
    while (new_cap < min_cap) new_cap *= 2;
    ShaderPackSlot *ns = (ShaderPackSlot *)calloc(new_cap, sizeof *ns);
    if (!ns) return false;
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < p->cap; i++) {
        if (!p->slots[i].occupied) continue;
        size_t pos = (size_t)(spk_slot_hash(p->slots[i].kind, p->slots[i].key_h1, p->slots[i].key_h2) & mask);
        while (ns[pos].occupied) pos = (pos + 1) & mask;
        ns[pos] = p->slots[i];
    }
    free(p->slots);
    p->slots = ns;
    p->cap = new_cap;
    return true;
}

/* Caller must hold idx_lock (rdlock or wrlock). */
static ShaderPackSlot *spk_find_locked(const ShaderPack *p, uint8_t kind, uint64_t h1, uint64_t h2) {
    if (!p->slots || !p->cap) return NULL;
    size_t mask = p->cap - 1;
    size_t pos = (size_t)(spk_slot_hash(kind, h1, h2) & mask);
    for (size_t probe = 0; probe < p->cap; probe++) {
        ShaderPackSlot *s = &p->slots[pos];
        if (!s->occupied) return NULL;
        if (s->kind == kind && s->key_h1 == h1 && s->key_h2 == h2) {
            return s->payload_size ? s : NULL;
        }
        pos = (pos + 1) & mask;
    }
    return NULL;
}

/* Caller must hold idx_lock (wrlock). Returns true if newly inserted (false if updated existing). */
static bool spk_upsert_locked(ShaderPack *p, const ShaderPackSlot *entry, bool *was_new) {
    if (was_new) *was_new = false;
    if (!p->slots || (p->count + 1) * 10 >= p->cap * 6) {
        if (!spk_index_grow_locked(p, p->cap ? p->cap * 2 : 16384u)) return false;
    }
    size_t mask = p->cap - 1;
    size_t pos = (size_t)(spk_slot_hash(entry->kind, entry->key_h1, entry->key_h2) & mask);
    for (;;) {
        ShaderPackSlot *s = &p->slots[pos];
        if (!s->occupied) {
            *s = *entry;
            s->occupied = 1;
            p->count++;
            if (entry->kind == SHADER_PACK_KIND_SPV)
                atomic_fetch_add_explicit(&p->count_spv, 1, memory_order_relaxed);
            else if (entry->kind == SHADER_PACK_KIND_SPV_FP16)
                atomic_fetch_add_explicit(&p->count_fp16, 1, memory_order_relaxed);
            else if (entry->kind == SHADER_PACK_KIND_SMETA_V6)
                atomic_fetch_add_explicit(&p->count_smeta, 1, memory_order_relaxed);
            if (was_new) *was_new = true;
            return true;
        }
        if (s->kind == entry->kind && s->key_h1 == entry->key_h1 && s->key_h2 == entry->key_h2) {
            *s = *entry;
            s->occupied = 1;
            return true;
        }
        pos = (pos + 1) & mask;
    }
}

static bool spk_write_file_header(int fd, uint32_t flags) {
    ShaderPackFileHdr fh;
    memset(&fh, 0, sizeof fh);
    memcpy(fh.magic, SHADER_PACK_FILE_MAGIC, 8);
    fh.version = SHADER_PACK_VERSION;
    fh.flags = flags;
    fh.created_ns = spk_now_ns();
    fh.header_crc = vk_pack_crc32c(&fh, offsetof(ShaderPackFileHdr, header_crc));
    return spk_pwrite_all(fd, &fh, sizeof fh, 0);
}

static bool spk_validate_rec_hdr(const ShaderPackRecHdr *rh, uint64_t rec_off, uint64_t file_size) {
    if (rh->magic != SHADER_PACK_REC_MAGIC) return false;
    if (!(rh->kind_stage & SHADER_PACK_COMMITTED)) return false;
    uint8_t kind = (uint8_t)(rh->kind_stage & 0xFFu);
    if (kind < SHADER_PACK_KIND_SPV || kind > SHADER_PACK_KIND_SPV_FP16) return false;
    if (!rh->payload_size || rh->payload_size > SHADER_PACK_MAX_PAYLOAD) return false;
    if (rec_off + sizeof(ShaderPackRecHdr) + rh->payload_size > file_size) return false;
    uint32_t expect = vk_pack_crc32c(rh, offsetof(ShaderPackRecHdr, header_crc));
    return expect == rh->header_crc;
}

static bool spk_is_spv(uint8_t kind) { return kind == SHADER_PACK_KIND_SPV || kind == SHADER_PACK_KIND_SPV_FP16; }

/* The record's stored form of nwords of SPIR-V (malloc'd), or NULL: store the words themselves. */
static uint8_t *spk_compress(const void *payload, size_t size, size_t *out_size) {
#if SPK_CODEC
    size_t n = size / 4;
    uint8_t *tmp = (uint8_t *)malloc(spv_codec_bound(n)), *out = NULL;
    size_t tn = tmp ? spv_codec_encode((const uint32_t *)payload, n, tmp) : 0;
    uLongf on = tn ? compressBound((uLong)tn) : 0;
    if (on) out = (uint8_t *)malloc(on);
    if (out && (compress2(out, &on, tmp, (uLong)tn, 1) != Z_OK || on >= size)) { free(out); out = NULL; }
    free(tmp);
    *out_size = out ? (size_t)on : 0;
    return out;
#else
    (void)payload; (void)size;
    *out_size = 0;
    return NULL;
#endif
}

/* The words back (malloc'd), NULL: damaged. */
static uint8_t *spk_decompress(const uint8_t *payload, size_t size, uint32_t nwords) {
#if SPK_CODEC
    if (!nwords || nwords > SHADER_PACK_MAX_PAYLOAD / 4) return NULL;
    uLongf tn = (uLongf)spv_codec_bound(nwords);
    uint8_t *tmp = (uint8_t *)malloc(tn), *out = (uint8_t *)malloc((size_t)nwords * 4);
    bool ok = tmp && out && uncompress(tmp, &tn, payload, (uLong)size) == Z_OK &&
              spv_codec_decode(tmp, (size_t)tn, (uint32_t *)out, nwords);
    free(tmp);
    if (!ok) { free(out); return NULL; }
    return out;
#else
    (void)payload; (void)size; (void)nwords;
    return NULL;
#endif
}

static uint32_t spk_kind_stage(uint8_t kind, uint8_t stage, bool packed, uint32_t tag) {
    return (uint32_t)kind | ((uint32_t)stage << 8) | SHADER_PACK_COMMITTED | (packed ? SHADER_PACK_COMPRESSED : 0u) |
           (tag & SHADER_PACK_TAG_MASK) << SHADER_PACK_TAG_SHIFT;
}

static bool spk_append_raw_fd(int fd, uint64_t *write_end, uint8_t kind, uint8_t stage, bool packed, uint32_t tag,
                              uint64_t key_h1, uint64_t key_h2, uint32_t aux_u32, uint64_t aux_u64,
                              const void *payload, size_t payload_size, ShaderPackSlot *out_slot) {
    if (!payload || !payload_size || payload_size > SHADER_PACK_MAX_PAYLOAD) return false;
    uint64_t rec_off = spk_align16(*write_end);
    uint64_t payload_off = rec_off + sizeof(ShaderPackRecHdr);
    uint64_t padded_end = spk_align16(payload_off + payload_size);
    size_t pad_len = (size_t)(padded_end - (payload_off + payload_size));

    ShaderPackRecHdr rh;
    memset(&rh, 0, sizeof rh);
    rh.magic = SHADER_PACK_REC_MAGIC;
    rh.kind_stage = spk_kind_stage(kind, stage, packed, tag);
    rh.key_h1 = key_h1;
    rh.key_h2 = key_h2;
    rh.aux_u64 = aux_u64;
    rh.aux_u32 = aux_u32;
    rh.payload_size = (uint32_t)payload_size;
    rh.payload_crc = vk_pack_crc32c(payload, payload_size);
    rh.header_crc = vk_pack_crc32c(&rh, offsetof(ShaderPackRecHdr, header_crc));

    /* Write payload (+ alignment padding) BEFORE committing the record header so a mid-write crash
     * leaves no valid header at rec_off and cleanly truncates on next open. */
    if (!spk_pwrite_all(fd, payload, payload_size, payload_off)) return false;
    if (pad_len) {
        static const uint8_t zeros[16] = {0};
        if (!spk_pwrite_all(fd, zeros, pad_len, payload_off + payload_size)) return false;
    }
    if (!spk_pwrite_all(fd, &rh, sizeof rh, rec_off)) return false;

    *write_end = padded_end;
    if (out_slot) {
        memset(out_slot, 0, sizeof *out_slot);
        out_slot->key_h1 = key_h1;
        out_slot->key_h2 = key_h2;
        out_slot->payload_off = payload_off;
        out_slot->aux_u64 = aux_u64;
        out_slot->aux_u32 = aux_u32;
        out_slot->payload_size = (uint32_t)payload_size;
        out_slot->payload_crc = rh.payload_crc;
        out_slot->kind = kind;
        out_slot->stage = stage;
        out_slot->occupied = 1;
        out_slot->packed = packed;
        out_slot->tag = (uint16_t)(tag & SHADER_PACK_TAG_MASK);
    }
    return true;
}

static bool spk_write_footer_raw(int fd, uint64_t write_end, const ShaderPackSlot *entries, uint32_t count,
                                 uint32_t n_spv, uint32_t n_fp16, uint32_t n_smeta) {
    uint64_t data_end = spk_align16(write_end);
    if (data_end > write_end) {
        static const uint8_t zeros[16] = {0};
        if (!spk_pwrite_all(fd, zeros, (size_t)(data_end - write_end), write_end)) return false;
    }
    uint8_t sentinel[16];
    memset(sentinel, 0, sizeof sentinel);
    memcpy(sentinel, SHADER_PACK_TABLE_MAGIC, 8);
    if (!spk_pwrite_all(fd, sentinel, sizeof sentinel, data_end)) return false;

    uint64_t table_off = data_end + sizeof sentinel;
    uint64_t table_bytes = (uint64_t)count * sizeof(ShaderPackSlot);
    if (table_bytes && !spk_pwrite_all(fd, entries, (size_t)table_bytes, table_off)) return false;

    ShaderPackFooter ft;
    memset(&ft, 0, sizeof ft);
    memcpy(ft.magic, SHADER_PACK_FOOTER_MAGIC, 8);
    ft.version = SHADER_PACK_VERSION;
    ft.entry_count = count;
    ft.data_end = data_end;
    ft.table_bytes = table_bytes;
    ft.table_crc = table_bytes ? vk_pack_crc32c(entries, (size_t)table_bytes) : 0u;
    ft.count_spv = n_spv;
    ft.count_fp16 = n_fp16;
    ft.count_smeta = n_smeta;
    ft.footer_crc = vk_pack_crc32c(&ft, offsetof(ShaderPackFooter, footer_crc));

    uint64_t ft_off = table_off + table_bytes;
    if (!spk_pwrite_all(fd, &ft, sizeof ft, ft_off)) return false;
    if (ftruncate(fd, (off_t)(ft_off + sizeof ft)) != 0) return false;
    return true;
}

/* Caller must hold write_lock. Writes a single-read trailing index footer so next cold open avoids
 * thousands of scattered pread() seeks while keeping linear crash recovery 100% intact. */
static bool spk_write_footer_locked(ShaderPack *p) {
    if (!p || p->fd < 0) return false;
    pthread_rwlock_rdlock(&p->idx_lock);
    size_t cap = p->cap;
    uint32_t live = 0;
    for (size_t i = 0; i < cap; i++) {
        if (p->slots[i].occupied && p->slots[i].payload_size) live++;
    }
    ShaderPackSlot *arr = live ? (ShaderPackSlot *)malloc((size_t)live * sizeof *arr) : NULL;
    if (live && !arr) {
        pthread_rwlock_unlock(&p->idx_lock);
        return false;
    }
    uint32_t n = 0, n_spv = 0, n_fp16 = 0, n_smeta = 0;
    for (size_t i = 0; i < cap && n < live; i++) {
        if (!p->slots[i].occupied || !p->slots[i].payload_size) continue;
        arr[n] = p->slots[i];
        arr[n++].used = 0;
        if (p->slots[i].kind == SHADER_PACK_KIND_SPV) n_spv++;
        else if (p->slots[i].kind == SHADER_PACK_KIND_SPV_FP16) n_fp16++;
        else if (p->slots[i].kind == SHADER_PACK_KIND_SMETA_V6) n_smeta++;
    }
    pthread_rwlock_unlock(&p->idx_lock);

    bool ok = spk_write_footer_raw(p->fd, p->write_end, arr, n, n_spv, n_fp16, n_smeta);
    free(arr);
    if (ok) {
        p->write_end = spk_align16(p->write_end);
        atomic_store_explicit(&p->footer_dirty, false, memory_order_release);
    }
    return ok;
}

static bool spk_try_load_footer(ShaderPack *p, int fd, uint64_t fsz, uint64_t *out_valid_end) {
    const uint64_t min_sz = sizeof(ShaderPackFileHdr) + 16ull + sizeof(ShaderPackFooter);
    if (fsz < min_sz) return false;
    ShaderPackFooter ft;
    if (!spk_pread_all(fd, &ft, sizeof ft, fsz - sizeof ft)) return false;
    if (memcmp(ft.magic, SHADER_PACK_FOOTER_MAGIC, 8) != 0 || ft.version != SHADER_PACK_VERSION) return false;
    if (vk_pack_crc32c(&ft, offsetof(ShaderPackFooter, footer_crc)) != ft.footer_crc) return false;
    if (ft.data_end < sizeof(ShaderPackFileHdr) || ft.entry_count > 2000000u) return false;
    if (ft.table_bytes != (uint64_t)ft.entry_count * sizeof(ShaderPackSlot)) return false;
    if (ft.data_end + 16ull + ft.table_bytes + sizeof(ShaderPackFooter) != fsz) return false;

    size_t total_read = (size_t)(16ull + ft.table_bytes);
    uint8_t *buf = (uint8_t *)malloc(total_read);
    if (!buf) return false;
    bool ok = spk_pread_all(fd, buf, total_read, ft.data_end) &&
              memcmp(buf, SHADER_PACK_TABLE_MAGIC, 8) == 0;
    const ShaderPackSlot *entries = (const ShaderPackSlot *)(buf + 16);
    if (ok && ft.table_bytes) {
        ok = vk_pack_crc32c(entries, (size_t)ft.table_bytes) == ft.table_crc;
    }
    if (ok) {
        size_t need_cap = 16384u;
        while ((size_t)ft.entry_count * 10u >= need_cap * 6u) need_cap *= 2u;
        if (!spk_index_grow_locked(p, need_cap)) ok = false;
    }
    for (uint32_t i = 0; ok && i < ft.entry_count; i++) {
        const ShaderPackSlot *s = &entries[i];
        if (!s->occupied || !s->payload_size || s->payload_size > SHADER_PACK_MAX_PAYLOAD ||
            s->payload_off < sizeof(ShaderPackFileHdr) + sizeof(ShaderPackRecHdr) ||
            s->payload_off + s->payload_size > ft.data_end ||
            s->kind < SHADER_PACK_KIND_SPV || s->kind > SHADER_PACK_KIND_SPV_FP16) {
            ok = false;
            break;
        }
        if (!spk_upsert_locked(p, s, NULL)) ok = false;
    }
    free(buf);
    if (!ok) {
        free(p->slots);
        p->slots = NULL;
        p->cap = 0;
        p->count = 0;
        atomic_store_explicit(&p->count_spv, 0, memory_order_relaxed);
        atomic_store_explicit(&p->count_fp16, 0, memory_order_relaxed);
        atomic_store_explicit(&p->count_smeta, 0, memory_order_relaxed);
        return false;
    }
    *out_valid_end = ft.data_end;
    p->opened_via_footer = true;
    atomic_store_explicit(&p->footer_dirty, false, memory_order_release);
    return true;
}

static void spk_destroy_locks(ShaderPack *p) {
    pthread_rwlock_destroy(&p->swap_lock);
    pthread_rwlock_destroy(&p->idx_lock);
    pthread_mutex_destroy(&p->write_lock);
}

static void spk_slot_from_rec(ShaderPackSlot *slot, const ShaderPackRecHdr *rh, uint64_t payload_off) {
    memset(slot, 0, sizeof *slot);
    slot->key_h1 = rh->key_h1;
    slot->key_h2 = rh->key_h2;
    slot->payload_off = payload_off;
    slot->aux_u64 = rh->aux_u64;
    slot->aux_u32 = rh->aux_u32;
    slot->payload_size = rh->payload_size;
    slot->payload_crc = rh->payload_crc;
    slot->kind = (uint8_t)(rh->kind_stage & 0xFFu);
    slot->stage = (uint8_t)((rh->kind_stage >> 8) & 0xFFu);
    slot->occupied = 1;
    slot->packed = (rh->kind_stage & SHADER_PACK_COMPRESSED) != 0;
    slot->tag = (uint16_t)(rh->kind_stage >> SHADER_PACK_TAG_SHIFT);
}

bool shader_pack_open(ShaderPack *p, const char *path, bool create_if_missing) {
    if (!p || !path || !*path) return false;
    memset(p, 0, sizeof *p);
    p->fd = -1;
    pthread_rwlock_init(&p->swap_lock, NULL);
    pthread_rwlock_init(&p->idx_lock, NULL);
    pthread_mutex_init(&p->write_lock, NULL);
    p->reserve_bytes = SHADER_PACK_RESERVE;
    snprintf(p->path, sizeof p->path, "%s", path);
    char stale[320];  /* (a compaction the process didn't live to finish) */
    if (snprintf(stale, sizeof stale, "%s.tmp.gc", path) < (int)sizeof stale) unlink(stale);

    uint64_t t0 = spk_now_ns();
    (void)t0;
    int flags = O_RDWR | O_CLOEXEC | (create_if_missing ? O_CREAT : 0);
    int fd = open(path, flags, 0644);
    if (fd < 0) {
        spk_destroy_locks(p);
        return false;
    }

    struct stat sb;
    if (fstat(fd, &sb) != 0) {
        close(fd);
        spk_destroy_locks(p);
        return false;
    }
    uint64_t fsz = sb.st_size > 0 ? (uint64_t)sb.st_size : 0ull;
    bool fresh = (fsz == 0);
    if (!fresh) {
        ShaderPackFileHdr fh;
        if (fsz < sizeof fh || !spk_pread_all(fd, &fh, sizeof fh, 0) ||
            memcmp(fh.magic, SHADER_PACK_FILE_MAGIC, 8) != 0 ||
            fh.version != SHADER_PACK_VERSION ||
            vk_pack_crc32c(&fh, offsetof(ShaderPackFileHdr, header_crc)) != fh.header_crc) {
            if (!create_if_missing) {
                close(fd);
                spk_destroy_locks(p);
                return false;
            }
            if (ftruncate(fd, 0) != 0) {
                close(fd);
                spk_destroy_locks(p);
                return false;
            }
            p->truncated_bytes += fsz;
            fsz = 0;
            fresh = true;
        }
    }
    if (fresh) {
        if (!spk_write_file_header(fd, 0)) {
            close(fd);
            spk_destroy_locks(p);
            return false;
        }
        fsz = sizeof(ShaderPackFileHdr);
    }

    p->fd = fd;
    uint64_t valid_end = sizeof(ShaderPackFileHdr);
    if (!fresh && spk_try_load_footer(p, fd, fsz, &valid_end)) {
        /* Fast single-read index footer succeeded; write_end sits right before the 16B sentinel. */
    } else {
        uint64_t off = sizeof(ShaderPackFileHdr);
        valid_end = off;
        while (off + sizeof(ShaderPackRecHdr) <= fsz) {
            ShaderPackRecHdr rh;
            if (!spk_pread_all(fd, &rh, sizeof rh, off)) break;
            if (!spk_validate_rec_hdr(&rh, off, fsz)) break;
            uint64_t payload_off = off + sizeof(ShaderPackRecHdr);
            uint64_t next_off = spk_align16(payload_off + rh.payload_size);
            ShaderPackSlot slot;
            spk_slot_from_rec(&slot, &rh, payload_off);
            if (!spk_upsert_locked(p, &slot, NULL)) {
                shader_pack_close(p);
                return false;
            }
            valid_end = next_off <= fsz ? next_off : (payload_off + rh.payload_size);
            off = next_off;
        }

        if (valid_end < fsz) {
            p->truncated_bytes += (fsz - valid_end);
            if (ftruncate(fd, (off_t)valid_end) == 0) {
                SPK_LOG("[shader-pack] truncated torn tail: %llu -> %llu bytes\n",
                        (unsigned long long)fsz, (unsigned long long)valid_end);
            }
        }
        atomic_store_explicit(&p->footer_dirty, p->count > 0, memory_order_release);
    }
    p->write_end = valid_end;
    atomic_store_explicit(&p->open_ok, true, memory_order_release);
    SPK_LOG("[shader-pack] opened %s in %.1f ms (%s): spv=%u fp16=%u smeta=%u size=%.2f MiB\n",
            path, (spk_now_ns() - t0) / 1e6, p->opened_via_footer ? "footer" : "scan",
            atomic_load_explicit(&p->count_spv, memory_order_relaxed),
            atomic_load_explicit(&p->count_fp16, memory_order_relaxed),
            atomic_load_explicit(&p->count_smeta, memory_order_relaxed),
            p->write_end / 1048576.0);
    return true;
}

void shader_pack_close(ShaderPack *p) {
    if (!p) return;
    bool was_open = atomic_exchange_explicit(&p->open_ok, false, memory_order_acq_rel);
    if (p->fd >= 0) {
        if (was_open && atomic_load_explicit(&p->footer_dirty, memory_order_acquire)) {
            pthread_mutex_lock(&p->write_lock);
            spk_write_footer_locked(p);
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
    spk_destroy_locks(p);
}

bool shader_pack_flush(ShaderPack *p) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire)) return false;
    pthread_mutex_lock(&p->write_lock);
    bool ft_ok = !atomic_load_explicit(&p->footer_dirty, memory_order_acquire) || spk_write_footer_locked(p);
    int rc = fsync(p->fd);
    pthread_mutex_unlock(&p->write_lock);
    return ft_ok && rc == 0;
}

/* (idx_lock held for reading by several threads.) SPIR-V belongs to the last configuration that asked for it: the compute
 * and the runtime's own shaders have no metadata to name them, only their tag keeps them (shader_pack_compact). */
static void spk_mark_used(ShaderPack *p, ShaderPackSlot *s) {
    if (__atomic_load_n(&s->used, __ATOMIC_RELAXED)) return;
    uint32_t tag = atomic_load_explicit(&p->tag, memory_order_relaxed);
    if (tag && spk_is_spv(s->kind) && __atomic_load_n(&s->tag, __ATOMIC_RELAXED) != tag) {
        __atomic_store_n(&s->tag, tag, __ATOMIC_RELAXED);
        atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
    }
    __atomic_store_n(&s->used, 1, __ATOMIC_RELAXED);
}

bool shader_pack_has(ShaderPack *p, uint8_t kind, uint64_t key_h1, uint64_t key_h2) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !key_h1) return false;
    pthread_rwlock_rdlock(&p->idx_lock);
    ShaderPackSlot *s = spk_find_locked(p, kind, key_h1, key_h2);
    if (s) spk_mark_used(p, s);
    pthread_rwlock_unlock(&p->idx_lock);
    return s != NULL;
}

bool shader_pack_peek_smeta(ShaderPack *p, uint64_t h1, uint64_t h2, uint8_t want_stage,
                            uint32_t *out_mask, uint64_t *out_spv_hash) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !h1 || !h2) return false;
    pthread_rwlock_rdlock(&p->idx_lock);
    ShaderPackSlot *s = spk_find_locked(p, SHADER_PACK_KIND_SMETA_V6, h1, h2);
    bool ok = s && s->stage == want_stage && s->aux_u64 != 0;
    if (ok) {
        spk_mark_used(p, s);
        if (out_mask) *out_mask = s->aux_u32;
        if (out_spv_hash) *out_spv_hash = s->aux_u64;
    }
    pthread_rwlock_unlock(&p->idx_lock);
    return ok;
}

uint8_t *shader_pack_load(ShaderPack *p, uint8_t kind, uint64_t key_h1, uint64_t key_h2,
                          size_t *out_size, uint32_t *out_aux32, uint64_t *out_aux64) {
    if (out_size) *out_size = 0;
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !key_h1) return NULL;

    ShaderPackSlot copy;
    bool found = false;
    pthread_rwlock_rdlock(&p->swap_lock);
    pthread_rwlock_rdlock(&p->idx_lock);
    ShaderPackSlot *s = spk_find_locked(p, kind, key_h1, key_h2);
    if (s) {
        spk_mark_used(p, s);
        copy = *s;
        found = true;
    }
    pthread_rwlock_unlock(&p->idx_lock);

    if (!found || !copy.payload_size || copy.payload_size > SHADER_PACK_MAX_PAYLOAD) {
        pthread_rwlock_unlock(&p->swap_lock);
        atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
        return NULL;
    }

    uint8_t *buf = (uint8_t *)malloc(copy.payload_size);
    if (!buf) {
        pthread_rwlock_unlock(&p->swap_lock);
        return NULL;
    }

    SPK_WD_ENTER(key_h1);
    bool read_ok = spk_pread_all(p->fd, buf, copy.payload_size, copy.payload_off);
    SPK_WD_LEAVE();
    pthread_rwlock_unlock(&p->swap_lock);

    if (read_ok) read_ok = vk_pack_crc32c(buf, copy.payload_size) == copy.payload_crc;
    size_t got = copy.payload_size;
    if (read_ok && copy.packed) {
        uint8_t *words = spk_decompress(buf, copy.payload_size, copy.aux_u32);
        read_ok = words != NULL;
        got = (size_t)copy.aux_u32 * 4;
        if (words) {
            free(buf);
            buf = words;
        }
    }
    if (!read_ok) {
        free(buf);
        atomic_fetch_add_explicit(&p->crc_errors, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
        /* Tombstone corrupt slot (payload_size = 0) keeping open-addressed probe chain intact
         * so the next store transparently heals this key. */
        pthread_rwlock_wrlock(&p->idx_lock);
        ShaderPackSlot *corrupt = spk_find_locked(p, kind, key_h1, key_h2);
        if (corrupt && corrupt->payload_off == copy.payload_off && corrupt->payload_crc == copy.payload_crc) {
            corrupt->payload_size = 0;
            atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
        }
        pthread_rwlock_unlock(&p->idx_lock);
        return NULL;
    }

    if (out_size) *out_size = got;
    if (out_aux32) *out_aux32 = copy.aux_u32;
    if (out_aux64) *out_aux64 = copy.aux_u64;
    if (kind == SHADER_PACK_KIND_SPV)
        atomic_fetch_add_explicit(&p->hits_spv, 1, memory_order_relaxed);
    else if (kind == SHADER_PACK_KIND_SPV_FP16)
        atomic_fetch_add_explicit(&p->hits_fp16, 1, memory_order_relaxed);
    else if (kind == SHADER_PACK_KIND_SMETA_V6)
        atomic_fetch_add_explicit(&p->hits_smeta, 1, memory_order_relaxed);
    return buf;
}

static uint64_t spk_free_bytes(int fd) {
#ifndef _WIN32
    struct statvfs v;
    if (fd >= 0 && fstatvfs(fd, &v) == 0) return (uint64_t)v.f_bavail * (uint64_t)(v.f_frsize ? v.f_frsize : v.f_bsize);
#else
    (void)fd;
#endif
    return UINT64_MAX;
}

uint64_t shader_pack_free_bytes(ShaderPack *p) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire)) return UINT64_MAX;
    pthread_rwlock_rdlock(&p->swap_lock);
    uint64_t n = spk_free_bytes(p->fd);
    pthread_rwlock_unlock(&p->swap_lock);
    return n;
}

/* Caller must hold write_lock. Room for need more bytes with reserve_bytes left over (asked again every 8 MiB). */
static bool spk_space_ok_locked(ShaderPack *p, uint64_t need) {
    if (p->write_end + need <= p->space_checked_to) return true;
    const uint64_t step = 8ull << 20;
    uint64_t avail = spk_free_bytes(p->fd);
    if (avail < p->reserve_bytes + need) {
        static _Atomic bool said;
        if (!atomic_exchange_explicit(&said, true, memory_order_relaxed))
            SPK_LOG("[shader-pack] storage nearly full (%llu MiB free): shaders are not saved\n", (unsigned long long)(avail >> 20));
        return false;
    }
    uint64_t room = avail - p->reserve_bytes;
    p->space_checked_to = p->write_end + (room < step + need ? need : step + need);
    return true;
}

uint32_t shader_pack_make_tag(const char *build_id, const uint32_t *flags, size_t nflags) {
    uint32_t c = vk_pack_crc32c(build_id ? build_id : "", build_id ? strlen(build_id) : 0);
    uint64_t h = (((uint64_t)c << 32) | vk_pack_crc32c(flags, nflags * sizeof *flags)) * 0x9E3779B97F4A7C15ull;
    uint32_t t = (uint32_t)(h >> 40) & SHADER_PACK_TAG_MASK;
    return t ? t : 1u;
}

void shader_pack_set_tag(ShaderPack *p, uint32_t tag) {
    if (p) atomic_store_explicit(&p->tag, tag & SHADER_PACK_TAG_MASK, memory_order_relaxed);
}

uint32_t shader_pack_count_smeta_tag(ShaderPack *p, uint32_t tag) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire)) return 0;
    uint32_t n = 0;
    pthread_rwlock_rdlock(&p->idx_lock);
    for (size_t i = 0; i < p->cap; i++) {
        const ShaderPackSlot *s = &p->slots[i];
        if (s->occupied && s->payload_size && s->kind == SHADER_PACK_KIND_SMETA_V6 && s->tag == tag) n++;
    }
    pthread_rwlock_unlock(&p->idx_lock);
    return n;
}

bool shader_pack_store(ShaderPack *p, uint8_t kind, uint8_t stage, uint64_t key_h1, uint64_t key_h2,
                       uint32_t aux_u32, uint64_t aux_u64, const void *payload, size_t payload_size,
                       bool overwrite) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !key_h1 || !payload || !payload_size ||
        payload_size > SHADER_PACK_MAX_PAYLOAD)
        return false;

    if (!overwrite) {
        pthread_rwlock_rdlock(&p->idx_lock);
        bool exists = spk_find_locked(p, kind, key_h1, key_h2) != NULL;
        pthread_rwlock_unlock(&p->idx_lock);
        if (exists) {
            atomic_fetch_add_explicit(&p->dedup_skips, 1, memory_order_relaxed);
            return true;
        }
    }

    size_t csize = 0;  /* (compressed here, outside the lock: the precompiler's workers all store) */
    bool words = spk_is_spv(kind) && !(payload_size & 3u) && aux_u32 == payload_size / 4;
    uint8_t *cbuf = words ? spk_compress(payload, payload_size, &csize) : NULL;

    pthread_mutex_lock(&p->write_lock);
    /* Guardrail #3: re-check under write_lock so racing worker threads never append duplicates. */
    if (!overwrite) {
        pthread_rwlock_rdlock(&p->idx_lock);
        bool exists = spk_find_locked(p, kind, key_h1, key_h2) != NULL;
        pthread_rwlock_unlock(&p->idx_lock);
        if (exists) {
            pthread_mutex_unlock(&p->write_lock);
            free(cbuf);
            atomic_fetch_add_explicit(&p->dedup_skips, 1, memory_order_relaxed);
            return true;
        }
    }

    ShaderPackSlot slot;
    uint32_t tag = atomic_load_explicit(&p->tag, memory_order_relaxed);
    bool ok = spk_space_ok_locked(p, cbuf ? csize : payload_size) &&
              spk_append_raw_fd(p->fd, &p->write_end, kind, stage, cbuf != NULL, tag, key_h1, key_h2,
                                aux_u32, aux_u64, cbuf ? cbuf : payload, cbuf ? csize : payload_size, &slot);
    free(cbuf);
    if (ok) {
        slot.used = 1;
        atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
        pthread_rwlock_wrlock(&p->idx_lock);
        ok = spk_upsert_locked(p, &slot, NULL);
        pthread_rwlock_unlock(&p->idx_lock);
        if (ok) atomic_fetch_add_explicit(&p->stores, 1, memory_order_relaxed);
    }
    pthread_mutex_unlock(&p->write_lock);
    return ok;
}

static bool spk_parse_hex16(const char *s, uint64_t *out) {
    uint64_t v = 0;
    for (int i = 0; i < 16; i++) {
        unsigned char c = (unsigned char)s[i];
        uint64_t d;
        if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
        else return false;
        v = (v << 4) | d;
    }
    *out = v;
    return v != 0;
}

/* NULL: *bad says whether the file itself is no good (empty, too large) or it only couldn't be read now. */
static uint8_t *spk_read_file(const char *path, size_t max_bytes, size_t *out_size, bool *bad) {
    *out_size = 0;
    *bad = false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat sb;
    if (fstat(fd, &sb) != 0) {
        close(fd);
        return NULL;
    }
    if (sb.st_size <= 0 || (uint64_t)sb.st_size > max_bytes) {
        close(fd);
        *bad = true;
        return NULL;
    }
    size_t sz = (size_t)sb.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) {
        close(fd);
        return NULL;
    }
    bool ok = spk_pread_all(fd, buf, sz, 0);
    close(fd);
    if (!ok) {
        free(buf);
        return NULL;
    }
    *out_size = sz;
    return buf;
}

static bool spk_aborted(const _Atomic int *abort) {
    return abort && atomic_load_explicit(abort, memory_order_acquire);
}

static void spk_pause_us(long us) {
    struct timespec ts = {us / 1000000, (us % 1000000) * 1000};
    nanosleep(&ts, NULL);
}

enum { LOOSE_SPV = 0, LOOSE_FP16 = 1, LOOSE_JUNK = 2, LOOSE_LEFT = 3 };  /* (junk: metadata of an older layout, unfinished files; left: not read now) */
typedef struct {
    char name[40];
    uint8_t what;
} LooseFile;

/* Only names this runtime wrote: <16 hex digits>.spv / .fp16.spv / .smeta, each with .<anything> while being written. */
static bool spk_loose_name(const char *name, uint64_t *h, uint8_t *what) {
    if (strlen(name) < 20 || strlen(name) >= sizeof ((LooseFile *)0)->name || !spk_parse_hex16(name, h)) return false;
    const char *ext = name + 16;
    if (strcmp(ext, ".spv") == 0) *what = LOOSE_SPV;
    else if (strcmp(ext, ".fp16.spv") == 0) *what = LOOSE_FP16;
    else if (strncmp(ext, ".spv.", 5) == 0 || strncmp(ext, ".smeta", 6) == 0) *what = LOOSE_JUNK;
    else return false;
    return true;
}

static bool spk_unlink_in(const char *dir, const char *name) {
    char path[512];
    return snprintf(path, sizeof path, "%s/%s", dir, name) < (int)sizeof path && unlink(path) == 0;
}

bool shader_pack_migrate_loose_dir(ShaderPack *p, const char *loose_dir, const _Atomic int *abort,
                                   ShaderPackMigrateStats *out) {
    ShaderPackMigrateStats st;
    memset(&st, 0, sizeof st);
    if (out) *out = st;
    if (!p || !loose_dir || !*loose_dir || !atomic_load_explicit(&p->open_ok, memory_order_acquire)) return false;
    uint64_t t0 = spk_now_ns();

    /* The names first: deleting while reading a folder can skip entries. */
    DIR *d = opendir(loose_dir);
    if (!d) return errno == ENOENT;
    LooseFile *files = NULL;
    size_t n = 0, cap = 0;
    bool listed = true, others = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        uint64_t h;
        uint8_t what;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (!spk_loose_name(de->d_name, &h, &what)) { others = true; continue; }
        if (n == cap) {
            size_t nc = cap ? cap * 2 : 4096;
            LooseFile *nf = (LooseFile *)realloc(files, nc * sizeof *nf);
            if (!nf) { listed = false; break; }
            files = nf;
            cap = nc;
        }
        snprintf(files[n].name, sizeof files[n].name, "%s", de->d_name);
        files[n++].what = what;
    }
    closedir(d);
    for (size_t i = 0, k = 0; i < n; i++)  /* (what is only deleted goes first: room for the rest on a full storage) */
        if (files[i].what == LOOSE_JUNK) {
            LooseFile f = files[k];
            files[k++] = files[i];
            files[i] = f;
        }

    enum { BATCH = 256 };
    size_t done = 0;
    bool ok = true;
    while (ok && done < n && !spk_aborted(abort)) {
        size_t end = done + BATCH < n ? done + BATCH : n, stored = 0;
        size_t at = done;
        for (; at < end && !spk_aborted(abort); at++) {
            if (files[at].what == LOOSE_JUNK) continue;
            uint64_t h = 0;
            spk_parse_hex16(files[at].name, &h);
            uint8_t kind = files[at].what == LOOSE_SPV ? SHADER_PACK_KIND_SPV : SHADER_PACK_KIND_SPV_FP16;
            pthread_rwlock_rdlock(&p->idx_lock);
            bool have = spk_find_locked(p, kind, h, 0) != NULL;
            pthread_rwlock_unlock(&p->idx_lock);
            if (have) { stored++; continue; }
            char path[512];
            size_t sz = 0;
            if (snprintf(path, sizeof path, "%s/%s", loose_dir, files[at].name) >= (int)sizeof path) { ok = false; break; }
            bool bad = false;
            uint8_t *buf = spk_read_file(path, SHADER_PACK_MAX_PAYLOAD, &sz, &bad);
            if (buf && !(sz & 3u) && vk_shader_cache_framed((const uint32_t *)buf, sz / 4)) {
                if (shader_pack_store(p, kind, 0, h, 0, (uint32_t)(sz / 4), 0, buf, sz, false)) stored++;
                else ok = false;  /* (no space: the file stays) */
            } else {
                files[at].what = buf || bad ? LOOSE_JUNK : LOOSE_LEFT;
            }
            free(buf);
            if (!ok) break;
        }
        /* On the storage before the first of them goes. */
        /* (no lock for p->fd: only compaction changes it, on this same thread) */
        if (stored && fsync(p->fd) != 0) { ok = false; break; }
        for (size_t i = done; i < at; i++) {
            if (files[i].what == LOOSE_LEFT) { st.left++; continue; }
            char path[512];
            struct stat sb;
            bool sized = snprintf(path, sizeof path, "%s/%s", loose_dir, files[i].name) < (int)sizeof path && stat(path, &sb) == 0;
            if (!spk_unlink_in(loose_dir, files[i].name)) continue;
            if (sized) st.bytes_freed += (uint64_t)sb.st_blocks * 512u;
            if (files[i].what == LOOSE_JUNK) st.dropped++;
            else st.moved++;
        }
        done = at;
        spk_pause_us(4000);  /* (the game may be running) */
    }
    free(files);
    st.left += (uint32_t)(n - done);
    bool all = ok && listed && st.left == 0;
    if (all && !others) rmdir(loose_dir);
    st.elapsed_ns = spk_now_ns() - t0;
    if (n)
        SPK_LOG("[shader-pack] %s: %u shaders moved into the pack, %u old files deleted, %u left, %.1f MiB freed in %.1f s\n",
                loose_dir, st.moved, st.dropped, st.left, st.bytes_freed / 1048576.0, st.elapsed_ns / 1e9);
    if (out) *out = st;
    return all;
}

/* ---- compaction ---- */
typedef struct {
    uint64_t *key;  /* 0: free */
    size_t cap;
} HashSet;

static bool hs_init(HashSet *s, size_t n) {
    s->cap = 1024;
    while (s->cap < n * 2) s->cap *= 2;
    s->key = (uint64_t *)calloc(s->cap, sizeof *s->key);
    return s->key != NULL;
}
static bool hs_add(HashSet *s, uint64_t k) {  /* false: already there */
    if (!k) return false;
    for (size_t i = (size_t)(k * 0x9E3779B97F4A7C15ull >> 17) & (s->cap - 1);; i = (i + 1) & (s->cap - 1)) {
        if (s->key[i] == k) return false;
        if (!s->key[i]) { s->key[i] = k; return true; }
    }
}
static bool hs_has(const HashSet *s, uint64_t k) {
    for (size_t i = (size_t)(k * 0x9E3779B97F4A7C15ull >> 17) & (s->cap - 1); s->key[i]; i = (i + 1) & (s->cap - 1))
        if (s->key[i] == k) return true;
    return false;
}

static int spk_by_offset(const void *a, const void *b) {
    uint64_t x = ((const ShaderPackSlot *)a)->payload_off, y = ((const ShaderPackSlot *)b)->payload_off;
    return x < y ? -1 : x > y;
}

static bool spk_tag_live(uint32_t tag, const uint32_t *live, int n) {
    for (int i = 0; i < n; i++)
        if (live[i] == tag) return true;
    return false;
}

/* Live slots of the index with their payload at from or later (malloc'd, by offset), *n of them. Lock: idx_lock. */
static ShaderPackSlot *spk_snapshot_locked(const ShaderPack *p, uint64_t from, size_t *n) {
    size_t k = 0;
    for (size_t i = 0; i < p->cap; i++)
        if (p->slots[i].occupied && p->slots[i].payload_size && p->slots[i].payload_off >= from) k++;
    ShaderPackSlot *a = (ShaderPackSlot *)malloc((k + 1) * sizeof *a);
    *n = 0;
    if (!a) return NULL;
    for (size_t i = 0; i < p->cap; i++)
        if (p->slots[i].occupied && p->slots[i].payload_size && p->slots[i].payload_off >= from) a[(*n)++] = p->slots[i];
    qsort(a, *n, sizeof *a, spk_by_offset);
    return a;
}

/* Appends slot's record to fd and gives slot its new place there. A damaged payload is left out: *n unchanged. */
static bool spk_copy_record(int from, int to, uint64_t *end, const ShaderPackSlot *s, uint32_t tag, ShaderPackSlot *arr, uint32_t *n) {
    uint8_t *buf = (uint8_t *)malloc(s->payload_size);
    if (!buf) return false;
    bool ok = true;
    if (spk_pread_all(from, buf, s->payload_size, s->payload_off) && vk_pack_crc32c(buf, s->payload_size) == s->payload_crc) {
        ok = spk_append_raw_fd(to, end, s->kind, s->stage, s->packed != 0, tag, s->key_h1, s->key_h2, s->aux_u32,
                               s->aux_u64, buf, s->payload_size, &arr[*n]);
        if (ok) arr[(*n)++].used = s->used;
    }
    free(buf);
    return ok;
}

bool shader_pack_compact(ShaderPack *p, const uint32_t *live, int nlive, uint64_t min_gain, const _Atomic int *abort,
                         ShaderPackCompactStats *out) {
    ShaderPackCompactStats st;
    memset(&st, 0, sizeof st);
    if (out) *out = st;
    if (!p || !live || nlive <= 0 || !atomic_load_explicit(&p->open_ok, memory_order_acquire)) return false;
    uint64_t t0 = spk_now_ns();

    pthread_mutex_lock(&p->write_lock);
    pthread_rwlock_rdlock(&p->idx_lock);
    uint64_t snap_end = p->write_end;
    size_t n = 0;
    ShaderPackSlot *snap = spk_snapshot_locked(p, 0, &n);
    pthread_rwlock_unlock(&p->idx_lock);
    pthread_mutex_unlock(&p->write_lock);
    HashSet refs = {0};
    if (!snap || !hs_init(&refs, n)) { free(snap); return false; }

    /* Metadata of a live configuration, and the SPIR-V it names; SPIR-V without metadata (compute, the runtime's own
     * shaders, the input attachment variants) by its own tag, or because this process asked for it. */
    for (size_t i = 0; i < n; i++)
        if (snap[i].kind == SHADER_PACK_KIND_SMETA_V6 && (snap[i].used || spk_tag_live(snap[i].tag, live, nlive)))
            hs_add(&refs, snap[i].aux_u64);
    uint64_t need = sizeof(ShaderPackFileHdr);
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        bool keep = snap[i].used || spk_tag_live(snap[i].tag, live, nlive) ||
                    (spk_is_spv(snap[i].kind) && hs_has(&refs, snap[i].key_h1));
        if (!keep) continue;
        need += spk_align16(sizeof(ShaderPackRecHdr) + snap[i].payload_size);
        snap[kept++] = snap[i];
    }
    free(refs.key);
    st.kept = (uint32_t)kept;
    st.dropped = (uint32_t)(n - kept);
    st.bytes_before = snap_end;
    st.bytes_after = need;
    if (need + min_gain > snap_end) {
        free(snap);
        if (out) *out = st;
        return true;
    }

    char tmp[320];
    int fd = snprintf(tmp, sizeof tmp, "%s.tmp.gc", p->path) < (int)sizeof tmp && shader_pack_free_bytes(p) > need + p->reserve_bytes
                 ? open(tmp, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
    ShaderPackSlot *arr = (ShaderPackSlot *)calloc(kept + 1, sizeof *arr), *late = NULL;
    uint64_t end = sizeof(ShaderPackFileHdr);
    uint32_t m = 0;
    bool ok = fd >= 0 && arr && spk_write_file_header(fd, 0);
    for (size_t i = 0; ok && i < kept; i++) {
        if (spk_aborted(abort)) { ok = false; break; }
        /* (only compaction changes p->fd, one at a time: no lock to read it) */
        ok = spk_copy_record(p->fd, fd, &end, &snap[i], snap[i].used ? live[0] : snap[i].tag, arr, &m);
        if ((i & 63) == 63) spk_pause_us(1000);
    }
    free(snap);
    if (ok && fsync(fd) != 0) ok = false;

    /* What was stored meanwhile, then the new file takes the old one's place. */
    if (ok) {
        pthread_mutex_lock(&p->write_lock);
        size_t nlate = 0;
        pthread_rwlock_rdlock(&p->idx_lock);
        late = spk_snapshot_locked(p, snap_end, &nlate);
        pthread_rwlock_unlock(&p->idx_lock);
        ShaderPackSlot *na = late ? (ShaderPackSlot *)realloc(arr, (m + nlate + 1) * sizeof *arr) : NULL;
        ok = na != NULL;
        if (na) arr = na;
        for (size_t i = 0; ok && i < nlate; i++) ok = spk_copy_record(p->fd, fd, &end, &late[i], late[i].tag, arr, &m);
        ShaderPack nw;  /* (its index only) */
        memset(&nw, 0, sizeof nw);
        for (uint32_t i = 0; ok && i < m; i++) ok = spk_upsert_locked(&nw, &arr[i], NULL);
        for (uint32_t i = 0; ok && i < m; i++) arr[i].used = 0;
        ok = ok && spk_write_footer_raw(fd, end, arr, m, atomic_load(&nw.count_spv), atomic_load(&nw.count_fp16),
                                        atomic_load(&nw.count_smeta)) &&
             fsync(fd) == 0 && rename(tmp, p->path) == 0;
        int old_fd = -1;
        if (ok) {
            pthread_rwlock_wrlock(&p->swap_lock);
            pthread_rwlock_wrlock(&p->idx_lock);
            old_fd = p->fd;
            free(p->slots);
            p->fd = fd;
            p->slots = nw.slots;
            p->cap = nw.cap;
            p->count = nw.count;
            p->write_end = end;
            p->space_checked_to = 0;
            atomic_store(&p->count_spv, atomic_load(&nw.count_spv));
            atomic_store(&p->count_fp16, atomic_load(&nw.count_fp16));
            atomic_store(&p->count_smeta, atomic_load(&nw.count_smeta));
            atomic_store_explicit(&p->footer_dirty, false, memory_order_release);
            pthread_rwlock_unlock(&p->idx_lock);
            pthread_rwlock_unlock(&p->swap_lock);
        } else {
            free(nw.slots);
        }
        pthread_mutex_unlock(&p->write_lock);
        if (old_fd >= 0) close(old_fd);  /* (the old file's space is freed here: not while the others wait) */
    }
    free(arr);
    free(late);
    if (!ok) {
        if (fd >= 0) {
            close(fd);
            unlink(tmp);
        }
        SPK_LOG("[shader-pack] not compacted (%s)\n", spk_aborted(abort) ? "stopped" : "no space or an I/O error");
        return false;
    }
    st.rewritten = true;
    st.bytes_after = end;
    st.elapsed_ns = spk_now_ns() - t0;
    SPK_LOG("[shader-pack] compacted: %u records kept, %u dropped, %.1f -> %.1f MiB in %.1f s\n", st.kept, st.dropped,
            st.bytes_before / 1048576.0, st.bytes_after / 1048576.0, st.elapsed_ns / 1e9);
    if (out) *out = st;
    return true;
}

void shader_pack_get_stats(ShaderPack *p, ShaderPackStats *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire)) return;
    out->hits_spv = atomic_load_explicit(&p->hits_spv, memory_order_relaxed);
    out->hits_fp16 = atomic_load_explicit(&p->hits_fp16, memory_order_relaxed);
    out->hits_smeta = atomic_load_explicit(&p->hits_smeta, memory_order_relaxed);
    out->misses = atomic_load_explicit(&p->misses, memory_order_relaxed);
    out->stores = atomic_load_explicit(&p->stores, memory_order_relaxed);
    out->dedup_skips = atomic_load_explicit(&p->dedup_skips, memory_order_relaxed);
    out->crc_errors = atomic_load_explicit(&p->crc_errors, memory_order_relaxed);
    out->truncated_bytes = p->truncated_bytes;
    out->count_spv = atomic_load_explicit(&p->count_spv, memory_order_relaxed);
    out->count_fp16 = atomic_load_explicit(&p->count_fp16, memory_order_relaxed);
    out->count_smeta = atomic_load_explicit(&p->count_smeta, memory_order_relaxed);
    pthread_mutex_lock(&p->write_lock);
    out->file_bytes = p->write_end;
    pthread_mutex_unlock(&p->write_lock);
}

/* ------------------------------------------------------------------ global runtime singleton */
static ShaderPack g_shader_pack;
static pthread_once_t g_shader_pack_once = PTHREAD_ONCE_INIT;
static _Atomic int g_shader_pack_env = -1;
static _Atomic bool g_shader_pack_loose_pending;  /* cache/spirv has files the pack may not have */
static int g_shader_pack_fallback_mode = -1; /* 0=never, 1=auto (while there are loose files), 2=always */

bool vk_shader_pack_enabled(void) {
    int v = atomic_load_explicit(&g_shader_pack_env, memory_order_relaxed);
    if (v < 0) {
        if (getenv("LARECOMP_VK_NO_SPIRV_CACHE") != NULL) {
            v = 0;
        } else {
            const char *e = getenv("LARECOMP_SHADER_PACK");
#ifdef __ANDROID__
            v = (!e || atoi(e) != 0) ? 1 : 0;
#else
            v = (e && atoi(e) != 0) ? 1 : 0;
#endif
        }
        atomic_store_explicit(&g_shader_pack_env, v, memory_order_relaxed);
    }
    return v != 0;
}

static void vk_shader_pack_init_once(void) {
    if (!vk_shader_pack_enabled()) return;
    mkdir("cache", 0755);

    const char *p_env = getenv("LARECOMP_SHADER_PACK_PATH");
    const char *pack_path = (p_env && *p_env) ? p_env : SHADER_PACK_DEFAULT_PATH;

    struct stat dir_sb;
    const char *loose = vk_shader_pack_loose_dir();
    atomic_store_explicit(&g_shader_pack_loose_pending, stat(loose, &dir_sb) == 0 && S_ISDIR(dir_sb.st_mode), memory_order_release);

    if (shader_pack_open(&g_shader_pack, pack_path, true)) {
        const char *fb = getenv("LARECOMP_SHADER_PACK_FALLBACK");
        g_shader_pack_fallback_mode = fb && *fb ? atoi(fb) : 1;
    }
}

bool vk_shader_pack_init(void) {
    if (!vk_shader_pack_enabled()) return false;
    pthread_once(&g_shader_pack_once, vk_shader_pack_init_once);
    return atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire);
}

void vk_shader_pack_flush(void) {
    if (atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire)) shader_pack_flush(&g_shader_pack);
}

ShaderPack *vk_shader_pack_global(void) {
    if (!vk_shader_pack_init()) return NULL;
    return atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire) ? &g_shader_pack : NULL;
}

bool vk_shader_pack_allow_loose_fallback(void) {
    if (!atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire)) return true;
    if (g_shader_pack_fallback_mode <= 0) return false;
    if (g_shader_pack_fallback_mode >= 2) return true;
    return atomic_load_explicit(&g_shader_pack_loose_pending, memory_order_acquire);
}

const char *vk_shader_pack_loose_dir(void) {
    const char *e = getenv("LARECOMP_SPIRV_DIR");  /* (tests: another folder than the player's) */
    return e && *e ? e : SHADER_PACK_LOOSE_DIR;
}

bool vk_shader_pack_loose_pending(void) {
    const char *keep = getenv("LARECOMP_SHADER_PACK_KEEP_LOOSE");
    if (keep && atoi(keep) != 0) return false;
    return atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire) &&
           atomic_load_explicit(&g_shader_pack_loose_pending, memory_order_acquire);
}

void vk_shader_pack_maintain(const uint32_t *live_tags, int ntags, const _Atomic int *abort) {
    if (!atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire)) return;
    if (vk_shader_pack_loose_pending() &&
        shader_pack_migrate_loose_dir(&g_shader_pack, vk_shader_pack_loose_dir(), abort, NULL))
        atomic_store_explicit(&g_shader_pack_loose_pending, false, memory_order_release);
    if (live_tags && ntags > 0) {
        /* Worth a rewrite from 1/8 of the file on, 16 MiB at least. */
        ShaderPackStats st;
        shader_pack_get_stats(&g_shader_pack, &st);
        uint64_t gain = st.file_bytes / 8;
        shader_pack_compact(&g_shader_pack, live_tags, ntags, gain < (16ull << 20) ? 16ull << 20 : gain, abort, NULL);
    }
}

bool vk_shader_pack_counts(int *out_spv, int *out_fp16, int *out_smeta) {
    if (!vk_shader_pack_enabled() || !atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire)) return false;
    if (out_spv) *out_spv = (int)atomic_load_explicit(&g_shader_pack.count_spv, memory_order_relaxed);
    if (out_fp16) *out_fp16 = (int)atomic_load_explicit(&g_shader_pack.count_fp16, memory_order_relaxed);
    if (out_smeta) *out_smeta = (int)atomic_load_explicit(&g_shader_pack.count_smeta, memory_order_relaxed);
    return true;
}
