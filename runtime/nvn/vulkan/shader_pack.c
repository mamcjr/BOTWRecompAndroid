// Crash-safe single-fd indexed pack container for SPIR-V and Maxwell .smeta v6 caches.
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "pack_crc32c.h"
#include "shader_cache.h"
#include "shader_meta_cache.h"
#include "shader_pack.h"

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

static bool spk_append_raw_fd(int fd, uint64_t *write_end, uint8_t kind, uint8_t stage,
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
    rh.kind_stage = (uint32_t)kind | ((uint32_t)stage << 8) | SHADER_PACK_COMMITTED;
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
        arr[n++] = p->slots[i];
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

bool shader_pack_open(ShaderPack *p, const char *path, bool create_if_missing) {
    if (!p || !path || !*path) return false;
    memset(p, 0, sizeof *p);
    p->fd = -1;
    pthread_rwlock_init(&p->idx_lock, NULL);
    pthread_mutex_init(&p->write_lock, NULL);
    snprintf(p->path, sizeof p->path, "%s", path);

    uint64_t t0 = spk_now_ns();
    (void)t0;
    int flags = O_RDWR | O_CLOEXEC | (create_if_missing ? O_CREAT : 0);
    int fd = open(path, flags, 0644);
    if (fd < 0) {
        pthread_rwlock_destroy(&p->idx_lock);
        pthread_mutex_destroy(&p->write_lock);
        return false;
    }

    struct stat sb;
    if (fstat(fd, &sb) != 0) {
        close(fd);
        pthread_rwlock_destroy(&p->idx_lock);
        pthread_mutex_destroy(&p->write_lock);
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
                pthread_rwlock_destroy(&p->idx_lock);
                pthread_mutex_destroy(&p->write_lock);
                return false;
            }
            if (ftruncate(fd, 0) != 0) {
                close(fd);
                pthread_rwlock_destroy(&p->idx_lock);
                pthread_mutex_destroy(&p->write_lock);
                return false;
            }
            p->truncated_bytes += fsz;
            fsz = 0;
            fresh = true;
        } else {
            p->file_flags = fh.flags;
        }
    }
    if (fresh) {
        if (!spk_write_file_header(fd, 0)) {
            close(fd);
            pthread_rwlock_destroy(&p->idx_lock);
            pthread_mutex_destroy(&p->write_lock);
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
            memset(&slot, 0, sizeof slot);
            slot.key_h1 = rh.key_h1;
            slot.key_h2 = rh.key_h2;
            slot.payload_off = payload_off;
            slot.aux_u64 = rh.aux_u64;
            slot.aux_u32 = rh.aux_u32;
            slot.payload_size = rh.payload_size;
            slot.payload_crc = rh.payload_crc;
            slot.kind = (uint8_t)(rh.kind_stage & 0xFFu);
            slot.stage = (uint8_t)((rh.kind_stage >> 8) & 0xFFu);
            slot.occupied = 1;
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
    SPK_LOG("[shader-pack] opened %s in %.1f ms (%s): spv=%u fp16=%u smeta=%u size=%.2f MiB flags=0x%x\n",
            path, (spk_now_ns() - t0) / 1e6, p->opened_via_footer ? "footer" : "scan",
            atomic_load_explicit(&p->count_spv, memory_order_relaxed),
            atomic_load_explicit(&p->count_fp16, memory_order_relaxed),
            atomic_load_explicit(&p->count_smeta, memory_order_relaxed),
            p->write_end / 1048576.0, p->file_flags);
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
    pthread_rwlock_destroy(&p->idx_lock);
    pthread_mutex_destroy(&p->write_lock);
}

bool shader_pack_flush(ShaderPack *p) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || p->fd < 0) return false;
    pthread_mutex_lock(&p->write_lock);
    bool ft_ok = !atomic_load_explicit(&p->footer_dirty, memory_order_acquire) || spk_write_footer_locked(p);
    int rc = fsync(p->fd);
    pthread_mutex_unlock(&p->write_lock);
    return ft_ok && rc == 0;
}

bool shader_pack_has(ShaderPack *p, uint8_t kind, uint64_t key_h1, uint64_t key_h2) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !key_h1) return false;
    pthread_rwlock_rdlock(&p->idx_lock);
    bool found = spk_find_locked(p, kind, key_h1, key_h2) != NULL;
    pthread_rwlock_unlock(&p->idx_lock);
    return found;
}

bool shader_pack_peek_smeta(ShaderPack *p, uint64_t h1, uint64_t h2, uint8_t want_stage,
                            uint32_t *out_mask, uint64_t *out_spv_hash) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || !h1 || !h2) return false;
    pthread_rwlock_rdlock(&p->idx_lock);
    const ShaderPackSlot *s = spk_find_locked(p, SHADER_PACK_KIND_SMETA_V6, h1, h2);
    bool ok = s && s->stage == want_stage && s->aux_u64 != 0;
    if (ok) {
        if (out_mask) *out_mask = s->aux_u32;
        if (out_spv_hash) *out_spv_hash = s->aux_u64;
    }
    pthread_rwlock_unlock(&p->idx_lock);
    return ok;
}

uint8_t *shader_pack_load(ShaderPack *p, uint8_t kind, uint64_t key_h1, uint64_t key_h2,
                          size_t *out_size, uint32_t *out_aux32, uint64_t *out_aux64) {
    if (out_size) *out_size = 0;
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || p->fd < 0 || !key_h1) return NULL;

    ShaderPackSlot copy;
    bool found = false;
    pthread_rwlock_rdlock(&p->idx_lock);
    const ShaderPackSlot *s = spk_find_locked(p, kind, key_h1, key_h2);
    if (s) {
        copy = *s;
        found = true;
    }
    pthread_rwlock_unlock(&p->idx_lock);

    if (!found || !copy.payload_size || copy.payload_size > SHADER_PACK_MAX_PAYLOAD) {
        atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
        return NULL;
    }

    uint8_t *buf = (uint8_t *)malloc(copy.payload_size);
    if (!buf) return NULL;

    SPK_WD_ENTER(key_h1);
    bool read_ok = spk_pread_all(p->fd, buf, copy.payload_size, copy.payload_off);
    SPK_WD_LEAVE();

    if (!read_ok || vk_pack_crc32c(buf, copy.payload_size) != copy.payload_crc) {
        free(buf);
        atomic_fetch_add_explicit(&p->crc_errors, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&p->misses, 1, memory_order_relaxed);
        /* Tombstone corrupt slot (payload_size = 0) keeping open-addressed probe chain intact
         * so the next store transparently heals this key. */
        pthread_rwlock_wrlock(&p->idx_lock);
        ShaderPackSlot *corrupt = spk_find_locked(p, kind, key_h1, key_h2);
        if (corrupt && corrupt->payload_off == copy.payload_off) {
            corrupt->payload_size = 0;
            atomic_store_explicit(&p->footer_dirty, true, memory_order_release);
        }
        pthread_rwlock_unlock(&p->idx_lock);
        return NULL;
    }

    if (out_size) *out_size = copy.payload_size;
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

bool shader_pack_store(ShaderPack *p, uint8_t kind, uint8_t stage, uint64_t key_h1, uint64_t key_h2,
                       uint32_t aux_u32, uint64_t aux_u64, const void *payload, size_t payload_size,
                       bool overwrite) {
    if (!p || !atomic_load_explicit(&p->open_ok, memory_order_acquire) || p->fd < 0 || !key_h1 || !payload || !payload_size ||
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

    pthread_mutex_lock(&p->write_lock);
    /* Guardrail #3: re-check under write_lock so racing worker threads never append duplicates. */
    if (!overwrite) {
        pthread_rwlock_rdlock(&p->idx_lock);
        bool exists = spk_find_locked(p, kind, key_h1, key_h2) != NULL;
        pthread_rwlock_unlock(&p->idx_lock);
        if (exists) {
            pthread_mutex_unlock(&p->write_lock);
            atomic_fetch_add_explicit(&p->dedup_skips, 1, memory_order_relaxed);
            return true;
        }
    }

    ShaderPackSlot slot;
    bool ok = spk_append_raw_fd(p->fd, &p->write_end, kind, stage, key_h1, key_h2,
                                aux_u32, aux_u64, payload, payload_size, &slot);
    if (ok) {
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

static uint8_t *spk_read_file(const char *path, size_t max_bytes, size_t *out_size) {
    *out_size = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || sb.st_size <= 0 || (uint64_t)sb.st_size > max_bytes) {
        close(fd);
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

bool shader_pack_import_loose_dir(const char *loose_dir, const char *pack_path, ShaderPackImportStats *out_stats) {
    ShaderPackImportStats st;
    memset(&st, 0, sizeof st);
    uint64_t t0 = spk_now_ns();
    (void)t0;
    if (!loose_dir || !*loose_dir || !pack_path || !*pack_path) return false;

    DIR *d = opendir(loose_dir);
    if (!d) return false;

    char tmp_path[320];
    if (snprintf(tmp_path, sizeof tmp_path, "%s.tmp.import", pack_path) >= (int)sizeof tmp_path) {
        closedir(d);
        return false;
    }
    int fd = open(tmp_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        closedir(d);
        return false;
    }
    if (!spk_write_file_header(fd, 0)) {
        close(fd);
        unlink(tmp_path);
        closedir(d);
        return false;
    }

    uint64_t write_end = sizeof(ShaderPackFileHdr);
    ShaderPackSlot *imp_slots = NULL;
    uint32_t imp_n = 0, imp_cap = 0;
    struct dirent *de;
    char fpath[512];
    bool io_ok = true;
    while (io_ok && (de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        size_t nl = strlen(name);
        uint64_t key_h = 0;
        ShaderPackSlot rec_slot;
        bool wrote_rec = false;

        if (nl == 20 && strcmp(name + 16, ".spv") == 0 && spk_parse_hex16(name, &key_h)) {
            if (snprintf(fpath, sizeof fpath, "%s/%s", loose_dir, name) >= (int)sizeof fpath) continue;
            size_t sz = 0;
            uint8_t *buf = spk_read_file(fpath, SHADER_PACK_MAX_PAYLOAD, &sz);
            if (buf && (sz & 3u) == 0 && vk_shader_cache_framed((const uint32_t *)buf, sz / 4)) {
                io_ok = spk_append_raw_fd(fd, &write_end, SHADER_PACK_KIND_SPV, 0, key_h, 0,
                                          (uint32_t)(sz / 4), 0, buf, sz, &rec_slot);
                if (io_ok) { st.imported_spv++; wrote_rec = true; }
            } else {
                st.skipped_invalid++;
            }
            free(buf);
        } else if (nl == 25 && strcmp(name + 16, ".fp16.spv") == 0 && spk_parse_hex16(name, &key_h)) {
            if (snprintf(fpath, sizeof fpath, "%s/%s", loose_dir, name) >= (int)sizeof fpath) continue;
            size_t sz = 0;
            uint8_t *buf = spk_read_file(fpath, SHADER_PACK_MAX_PAYLOAD, &sz);
            if (buf && (sz & 3u) == 0 && vk_shader_cache_framed((const uint32_t *)buf, sz / 4)) {
                io_ok = spk_append_raw_fd(fd, &write_end, SHADER_PACK_KIND_SPV_FP16, 0, key_h, 0,
                                          (uint32_t)(sz / 4), 0, buf, sz, &rec_slot);
                if (io_ok) { st.imported_fp16++; wrote_rec = true; }
            } else {
                st.skipped_invalid++;
            }
            free(buf);
        } else if (nl == 22 && strcmp(name + 16, ".smeta") == 0 && spk_parse_hex16(name, &key_h)) {
            if (snprintf(fpath, sizeof fpath, "%s/%s", loose_dir, name) >= (int)sizeof fpath) continue;
            size_t max_smeta = sizeof(MwMetaHdr) + 64u * sizeof(MwMetaTex);
            size_t sz = 0;
            uint8_t *buf = spk_read_file(fpath, max_smeta, &sz);
            if (!buf || sz < sizeof(MwMetaHdr)) {
                st.skipped_stale_smeta++;
                free(buf);
                continue;
            }
            MwMetaHdr hdr;
            memcpy(&hdr, buf, sizeof hdr);
            if (memcmp(hdr.magic, MW_META_MAGIC, 8) != 0 || hdr.version != MW_META_VERSION) {
                st.skipped_stale_smeta++;
                free(buf);
                continue;
            }
            if ((hdr.stage != STAGE_VERTEX && hdr.stage != STAGE_FRAGMENT) ||
                hdr.h1 != key_h || !hdr.h2 || !hdr.spv_hash || hdr.ntex > 64u ||
                sz != sizeof(MwMetaHdr) + (size_t)hdr.ntex * sizeof(MwMetaTex)) {
                st.skipped_invalid++;
                free(buf);
                continue;
            }
            const MwMetaTex *tex = hdr.ntex ? (const MwMetaTex *)(buf + sizeof(MwMetaHdr)) : NULL;
            bool tex_ok = (mw_meta_payload_hash(&hdr, tex, hdr.ntex) == hdr.payload_hash);
            for (uint32_t i = 0; tex_ok && i < hdr.ntex; i++) {
                if (tex[i].local_read_var > 32u) tex_ok = false;
            }
            if (!tex_ok) {
                st.skipped_invalid++;
                free(buf);
                continue;
            }
            io_ok = spk_append_raw_fd(fd, &write_end, SHADER_PACK_KIND_SMETA_V6, (uint8_t)hdr.stage,
                                      hdr.h1, hdr.h2, hdr.out_mask, hdr.spv_hash, buf, sz, &rec_slot);
            if (io_ok) { st.imported_smeta_v6++; wrote_rec = true; }
            free(buf);
        }
        if (wrote_rec) {
            if (imp_n == imp_cap) {
                uint32_t nc = imp_cap ? imp_cap * 2u : 4096u;
                ShaderPackSlot *ns = (ShaderPackSlot *)realloc(imp_slots, (size_t)nc * sizeof *ns);
                if (ns) { imp_slots = ns; imp_cap = nc; }
                else io_ok = false;
            }
            if (io_ok) imp_slots[imp_n++] = rec_slot;
        }
    }
    closedir(d);

    if (io_ok && imp_n > 0) {
        io_ok = spk_write_file_header(fd, SHADER_PACK_FLAG_IMPORTED_LOOSE) &&
                spk_write_footer_raw(fd, write_end, imp_slots, imp_n,
                                     st.imported_spv, st.imported_fp16, st.imported_smeta_v6);
    }
    free(imp_slots);

    if (io_ok && fsync(fd) != 0) io_ok = false;
    if (close(fd) != 0) io_ok = false;
    if (!io_ok || rename(tmp_path, pack_path) != 0) {
        unlink(tmp_path);
        return false;
    }

    st.elapsed_ns = spk_now_ns() - t0;
    st.output_bytes = write_end;
    SPK_LOG("[shader-pack] non-destructive import of %s -> %s in %.1f ms: spv=%u fp16=%u smeta_v6=%u "
            "skipped_stale_smeta=%u skipped_invalid=%u size=%.2f MiB (loose dir preserved)\n",
            loose_dir, pack_path, st.elapsed_ns / 1e6, st.imported_spv, st.imported_fp16,
            st.imported_smeta_v6, st.skipped_stale_smeta, st.skipped_invalid, st.output_bytes / 1048576.0);
    if (out_stats) *out_stats = st;
    return true;
}

uint32_t shader_pack_cleanup_loose_dir(const char *loose_dir) {
    if (!loose_dir || !*loose_dir) return 0;
    DIR *d = opendir(loose_dir);
    if (!d) return 0;
    uint32_t removed = 0;
    struct dirent *de;
    char fpath[512];
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        size_t nl = strlen(name);
        uint64_t h = 0;
        bool match = (nl == 20 && strcmp(name + 16, ".spv") == 0 && spk_parse_hex16(name, &h)) ||
                     (nl == 25 && strcmp(name + 16, ".fp16.spv") == 0 && spk_parse_hex16(name, &h)) ||
                     (nl == 22 && strcmp(name + 16, ".smeta") == 0 && spk_parse_hex16(name, &h));
        if (!match) continue;
        if (snprintf(fpath, sizeof fpath, "%s/%s", loose_dir, name) < (int)sizeof fpath && unlink(fpath) == 0)
            removed++;
    }
    closedir(d);
    SPK_LOG("[shader-pack] opt-in cleanup removed %u loose files from %s\n", removed, loose_dir);
    return removed;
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
static bool g_shader_pack_loose_dir_present;
static int g_shader_pack_fallback_mode = -1; /* 0=never, 1=auto (only if not fully imported), 2=always */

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

    struct stat pack_sb, dir_sb;
    bool pack_exists = (stat(pack_path, &pack_sb) == 0 && S_ISREG(pack_sb.st_mode) && pack_sb.st_size >= 64);
    bool loose_exists = (stat(SHADER_PACK_LOOSE_DIR, &dir_sb) == 0 && S_ISDIR(dir_sb.st_mode));
    g_shader_pack_loose_dir_present = loose_exists;

    if (!pack_exists && loose_exists) {
        const char *no_imp = getenv("LARECOMP_SHADER_PACK_NO_IMPORT");
        if (!no_imp || atoi(no_imp) == 0) {
            shader_pack_import_loose_dir(SHADER_PACK_LOOSE_DIR, pack_path, NULL);
        }
    }

    if (shader_pack_open(&g_shader_pack, pack_path, true)) {
        const char *fb = getenv("LARECOMP_SHADER_PACK_FALLBACK");
        if (fb && *fb) g_shader_pack_fallback_mode = atoi(fb);
        else g_shader_pack_fallback_mode = 1;

        const char *clean = getenv("LARECOMP_SHADER_PACK_CLEANUP");
        if (clean && atoi(clean) != 0 && loose_exists &&
            (g_shader_pack.file_flags & SHADER_PACK_FLAG_IMPORTED_LOOSE) &&
            atomic_load_explicit(&g_shader_pack.count_spv, memory_order_relaxed) > 0) {
            shader_pack_cleanup_loose_dir(SHADER_PACK_LOOSE_DIR);
            g_shader_pack_loose_dir_present = false;
        }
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
#ifdef LARECOMP_STANDALONE_TEST
    if (!g_shader_pack_loose_dir_present) {
        struct stat st;
        if (stat("cache/spirv", &st) == 0 && S_ISDIR(st.st_mode)) return true;
    }
#endif
    if (!g_shader_pack_loose_dir_present) return false;
    if (g_shader_pack_fallback_mode >= 2) return true;
    /* Once loose cache/spirv has been fully imported into shader_cache.pack, skip redundant FUSE misses
     * while preserving the untouched loose directory for instant LARECOMP_SHADER_PACK=0 rollback. */
    return (g_shader_pack.file_flags & SHADER_PACK_FLAG_IMPORTED_LOOSE) == 0;
}

bool vk_shader_pack_counts(int *out_spv, int *out_fp16, int *out_smeta) {
    if (!vk_shader_pack_enabled() || !atomic_load_explicit(&g_shader_pack.open_ok, memory_order_acquire)) return false;
    if (out_spv) *out_spv = (int)atomic_load_explicit(&g_shader_pack.count_spv, memory_order_relaxed);
    if (out_fp16) *out_fp16 = (int)atomic_load_explicit(&g_shader_pack.count_fp16, memory_order_relaxed);
    if (out_smeta) *out_smeta = (int)atomic_load_explicit(&g_shader_pack.count_smeta, memory_order_relaxed);
    return true;
}
