// Canonical harvested graphics PipeKey manifest (cache/pipe_manifest.bin).
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pack_crc32c.h"
#include "pipe_manifest.h"

#if defined(__ANDROID__) && !defined(LARECOMP_STANDALONE_TEST)
#include "../../rt.h"
#define PM_LOG(...) LOG(__VA_ARGS__)
#else
#define PM_LOG(...) ((void)0)
#endif

#define PIPE_MANIFEST_DEFAULT_PATH "cache/pipe_manifest.bin"

uint32_t pipe_manifest_compute_epoch(const PipeManifestEnv *env) {
    if (!env) return 1u;
    uint32_t c = vk_pack_crc32c(env, sizeof *env);
    return c ? c : 1u;
}

static uint64_t pm_rec_hash(uint64_t vs_h, uint64_t fs_h, const void *baked, uint32_t baked_size) {
    uint32_t c1 = vk_pack_crc32c(baked, baked_size);
    uint64_t h = vs_h ^ (fs_h * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)c1 << 32) ^ baked_size;
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBull;
    h ^= h >> 31;
    return h ? h : 1ull;
}

static bool pm_index_grow_locked(PipeManifest *m, size_t min_cap) {
    size_t nc = m->idx_cap ? m->idx_cap * 2 : 4096u;
    while (nc < min_cap) nc *= 2;
    uint64_t *nh = (uint64_t *)calloc(nc, sizeof *nh);
    uint32_t *ns = (uint32_t *)calloc(nc, sizeof *ns);
    if (!nh || !ns) {
        free(nh);
        free(ns);
        return false;
    }
    size_t mask = nc - 1;
    for (uint32_t i = 0; i < m->count; i++) {
        uint64_t h = pm_rec_hash(m->recs[i].vs_spv_hash, m->recs[i].fs_spv_hash, m->recs[i].baked, m->env.baked_size);
        size_t pos = (size_t)(h & mask);
        while (ns[pos]) pos = (pos + 1) & mask;
        nh[pos] = h;
        ns[pos] = i + 1u;
    }
    free(m->idx_hash);
    free(m->idx_slot);
    m->idx_hash = nh;
    m->idx_slot = ns;
    m->idx_cap = nc;
    return true;
}

static int pm_find_locked(const PipeManifest *m, uint64_t h, uint64_t vs_h, uint64_t fs_h,
                          const void *baked, uint32_t baked_size) {
    if (!m->idx_cap || !m->idx_slot) return -1;
    size_t mask = m->idx_cap - 1;
    size_t pos = (size_t)(h & mask);
    for (size_t probe = 0; probe < m->idx_cap; probe++) {
        uint32_t sl = m->idx_slot[pos];
        if (!sl) return -1;
        if (m->idx_hash[pos] == h) {
            const PipeManifestRec *r = &m->recs[sl - 1u];
            if (r->vs_spv_hash == vs_h && r->fs_spv_hash == fs_h &&
                memcmp(r->baked, baked, baked_size) == 0)
                return (int)(sl - 1u);
        }
        pos = (pos + 1) & mask;
    }
    return -1;
}

static bool pm_append_locked(PipeManifest *m, const PipeManifestRec *r) {
    if (m->count >= PIPE_MANIFEST_MAX_CAP) return false;
    if (m->count >= m->cap) {
        uint32_t nc = m->cap ? m->cap * 2u : 1024u;
        if (nc > PIPE_MANIFEST_MAX_CAP) nc = PIPE_MANIFEST_MAX_CAP;
        PipeManifestRec *nr = (PipeManifestRec *)realloc(m->recs, (size_t)nc * sizeof *nr);
        if (!nr) return false;
        m->recs = nr;
        m->cap = nc;
    }
    if (!m->idx_cap || (m->count + 1u) * 10u >= m->idx_cap * 6u) {
        if (!pm_index_grow_locked(m, m->idx_cap ? m->idx_cap * 2u : 4096u)) return false;
    }
    uint64_t h = pm_rec_hash(r->vs_spv_hash, r->fs_spv_hash, r->baked, m->env.baked_size);
    int existing = pm_find_locked(m, h, r->vs_spv_hash, r->fs_spv_hash, r->baked, m->env.baked_size);
    if (existing >= 0) {
        if (r->compiled_epoch && m->recs[existing].compiled_epoch != r->compiled_epoch) {
            m->recs[existing].compiled_epoch = r->compiled_epoch;
            m->dirty = true;
            m->dirty_gen++;
        }
        return false;
    }
    uint32_t idx = m->count++;
    m->recs[idx] = *r;
    size_t mask = m->idx_cap - 1;
    size_t pos = (size_t)(h & mask);
    while (m->idx_slot[pos]) pos = (pos + 1) & mask;
    m->idx_hash[pos] = h;
    m->idx_slot[pos] = idx + 1u;
    return true;
}

bool pipe_manifest_open(PipeManifest *m, const char *path, const PipeManifestEnv *env) {
    if (!m || !path || !*path || !env || !env->baked_size || env->baked_size > PIPE_MANIFEST_BAKED_MAX)
        return false;
    memset(m, 0, sizeof *m);
    m->env = *env;
    m->cur_epoch = pipe_manifest_compute_epoch(env);
    snprintf(m->path, sizeof m->path, "%s", path);
    pthread_mutex_init(&m->lock, NULL);
    pthread_mutex_init(&m->save_lock, NULL);

    FILE *f = fopen(path, "rb");
    if (f) {
        PipeManifestHdr hdr;
        bool ok = fread(&hdr, sizeof hdr, 1, f) == 1 &&
                  memcmp(hdr.magic, PIPE_MANIFEST_MAGIC, 8) == 0 &&
                  hdr.version == PIPE_MANIFEST_VERSION &&
                  hdr.baked_size == env->baked_size &&
                  hdr.count <= PIPE_MANIFEST_MAX_CAP &&
                  vk_pack_crc32c(&hdr, offsetof(PipeManifestHdr, header_crc)) == hdr.header_crc &&
                  hdr.game_version == env->game_version &&
                  hdr.vk_flags == env->vk_flags;
        if (ok && hdr.count > 0) {
            /* Keep records across driver updates (re-prewarmed automatically because compiled_epoch != cur_epoch!)
             * as long as game_version + vk_flags + baked_size match. */
            bool same_driver_cfg = (hdr.driver_epoch == m->cur_epoch &&
                                    hdr.vendor_id == env->vendor_id &&
                                    hdr.device_id == env->device_id &&
                                    hdr.driver_version == env->driver_version &&
                                    hdr.hdr_mode == env->hdr_mode &&
                                    hdr.reserved_flags == env->reserved_flags &&
                                    hdr.trsw_perf == env->trsw_perf &&
                                    memcmp(hdr.cache_uuid, env->cache_uuid, 16) == 0);
            size_t rec_disk_sz = offsetof(PipeManifestRec, baked) + env->baked_size;
            size_t pay_sz = (size_t)hdr.count * rec_disk_sz;
            uint8_t *buf = (uint8_t *)malloc(pay_sz);
            if (buf && fread(buf, 1, pay_sz, f) == pay_sz &&
                vk_pack_crc32c(buf, pay_sz) == hdr.payload_crc) {
                for (uint32_t i = 0; i < hdr.count; i++) {
                    PipeManifestRec r;
                    memset(&r, 0, sizeof r);
                    memcpy(&r, buf + (size_t)i * rec_disk_sz, rec_disk_sz);
                    if (!r.vs_spv_hash || !r.fs_spv_hash) continue;
                    if (!same_driver_cfg) r.compiled_epoch = 0; /* force re-prewarm after driver/config change */
                    pm_append_locked(m, &r);
                }
                m->saved_count = m->count;
                m->dirty = !same_driver_cfg;
                if (m->dirty) m->dirty_gen++;
            }
            free(buf);
        }
        fclose(f);
    }

    atomic_store_explicit(&m->open_ok, true, memory_order_release);
    PM_LOG("[pipe-manifest] opened %s: %u records (epoch=0x%08x, uncompiled=%u)\n",
           path, m->count, m->cur_epoch, pipe_manifest_count_uncompiled(m, false));
    return true;
}

void pipe_manifest_close(PipeManifest *m) {
    if (!m) return;
    if (atomic_load_explicit(&m->open_ok, memory_order_acquire) && m->dirty) pipe_manifest_save(m);
    atomic_store_explicit(&m->open_ok, false, memory_order_release);
    free(m->recs);
    free(m->idx_hash);
    free(m->idx_slot);
    m->recs = NULL;
    m->idx_hash = NULL;
    m->idx_slot = NULL;
    m->count = m->cap = 0;
    m->idx_cap = 0;
    pthread_mutex_destroy(&m->save_lock);
    pthread_mutex_destroy(&m->lock);
}

bool pipe_manifest_save(PipeManifest *m) {
    if (!m || !atomic_load_explicit(&m->open_ok, memory_order_acquire)) return false;

    pthread_mutex_lock(&m->save_lock);
    pthread_mutex_lock(&m->lock);
    if (!m->dirty || !m->count) {
        pthread_mutex_unlock(&m->lock);
        pthread_mutex_unlock(&m->save_lock);
        return true;
    }
    uint32_t n = m->count;
    uint64_t snap_gen = m->dirty_gen;
    size_t rec_disk_sz = offsetof(PipeManifestRec, baked) + m->env.baked_size;
    size_t pay_sz = (size_t)n * rec_disk_sz;
    uint8_t *buf = (uint8_t *)malloc(pay_sz);
    if (!buf) {
        pthread_mutex_unlock(&m->lock);
        pthread_mutex_unlock(&m->save_lock);
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        memcpy(buf + (size_t)i * rec_disk_sz, &m->recs[i], rec_disk_sz);
    }
    PipeManifestHdr hdr;
    memset(&hdr, 0, sizeof hdr);
    memcpy(hdr.magic, PIPE_MANIFEST_MAGIC, 8);
    hdr.version = PIPE_MANIFEST_VERSION;
    hdr.baked_size = m->env.baked_size;
    hdr.count = n;
    hdr.driver_epoch = m->cur_epoch;
    hdr.game_version = m->env.game_version;
    hdr.vendor_id = m->env.vendor_id;
    hdr.device_id = m->env.device_id;
    hdr.driver_version = m->env.driver_version;
    hdr.vk_flags = m->env.vk_flags;
    hdr.hdr_mode = m->env.hdr_mode;
    hdr.reserved_flags = m->env.reserved_flags;
    hdr.trsw_perf = m->env.trsw_perf;
    memcpy(hdr.cache_uuid, m->env.cache_uuid, 16);
    hdr.payload_crc = vk_pack_crc32c(buf, pay_sz);
    hdr.header_crc = vk_pack_crc32c(&hdr, offsetof(PipeManifestHdr, header_crc));
    char path_copy[256];
    snprintf(path_copy, sizeof path_copy, "%s", m->path);
    pthread_mutex_unlock(&m->lock);

    static _Atomic uint64_t s_seq;
    uint64_t seq = atomic_fetch_add_explicit(&s_seq, 1, memory_order_relaxed);
    char tmp[320];
    if (snprintf(tmp, sizeof tmp, "%s.tmp.%llu", path_copy, (unsigned long long)seq) >= (int)sizeof tmp) {
        free(buf);
        pthread_mutex_unlock(&m->save_lock);
        return false;
    }

    int fd = open(tmp, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        free(buf);
        pthread_mutex_unlock(&m->save_lock);
        return false;
    }
    bool ok = true;
    const uint8_t *parts[2] = {(const uint8_t *)&hdr, buf};
    size_t lens[2] = {sizeof hdr, pay_sz};
    for (int pi = 0; pi < 2 && ok; pi++) {
        size_t rem = lens[pi];
        const uint8_t *p = parts[pi];
        while (rem) {
            ssize_t w = write(fd, p, rem);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { ok = false; break; }
            p += (size_t)w;
            rem -= (size_t)w;
        }
    }
    if (ok && fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;
    free(buf);

    if (!ok || rename(tmp, path_copy) != 0) {
        unlink(tmp);
        pthread_mutex_unlock(&m->save_lock);
        return false;
    }

    pthread_mutex_lock(&m->lock);
    m->saved_count = n;
    if (m->dirty_gen == snap_gen) m->dirty = false;
    pthread_mutex_unlock(&m->lock);
    pthread_mutex_unlock(&m->save_lock);
    PM_LOG("[pipe-manifest] saved %u records to %s (%.1f KiB)\n", n, path_copy, (sizeof hdr + pay_sz) / 1024.0);
    return true;
}

bool pipe_manifest_record(PipeManifest *m, uint64_t vs_spv_hash, uint64_t fs_spv_hash,
                          uint32_t vs_nwords, uint32_t fs_nwords, const void *baked, uint32_t baked_size,
                          uint32_t compiled_epoch) {
    if (!m || !atomic_load_explicit(&m->open_ok, memory_order_acquire) || !vs_spv_hash || !fs_spv_hash ||
        !baked || baked_size != m->env.baked_size)
        return false;
    PipeManifestRec r;
    memset(&r, 0, sizeof r);
    r.vs_spv_hash = vs_spv_hash;
    r.fs_spv_hash = fs_spv_hash;
    r.vs_nwords = vs_nwords;
    r.fs_nwords = fs_nwords;
    r.compiled_epoch = compiled_epoch;
    memcpy(r.baked, baked, baked_size);

    pthread_mutex_lock(&m->lock);
    bool added = pm_append_locked(m, &r);
    if (added) {
        m->dirty = true;
        m->dirty_gen++;
    }
    pthread_mutex_unlock(&m->lock);
    return added;
}

uint32_t pipe_manifest_count(PipeManifest *m) {
    if (!m || !atomic_load_explicit(&m->open_ok, memory_order_acquire)) return 0;
    pthread_mutex_lock(&m->lock);
    uint32_t n = m->count;
    pthread_mutex_unlock(&m->lock);
    return n;
}

uint32_t pipe_manifest_count_uncompiled(PipeManifest *m, bool pcache_empty) {
    if (!m || !atomic_load_explicit(&m->open_ok, memory_order_acquire)) return 0;
    pthread_mutex_lock(&m->lock);
    uint32_t n = 0;
    if (pcache_empty) {
        n = m->count;
    } else {
        for (uint32_t i = 0; i < m->count; i++) {
            if (m->recs[i].compiled_epoch != m->cur_epoch) n++;
        }
    }
    pthread_mutex_unlock(&m->lock);
    return n;
}

uint32_t pipe_manifest_snapshot_uncompiled(PipeManifest *m, bool pcache_empty, PipeManifestRec *out_recs,
                                           uint32_t *out_indices, uint32_t max_out) {
    if (!m || !atomic_load_explicit(&m->open_ok, memory_order_acquire) || !out_recs || !max_out) return 0;
    pthread_mutex_lock(&m->lock);
    uint32_t got = 0;
    for (uint32_t i = 0; i < m->count && got < max_out; i++) {
        if (!pcache_empty && m->recs[i].compiled_epoch == m->cur_epoch) continue;
        out_recs[got] = m->recs[i];
        if (out_indices) out_indices[got] = i;
        got++;
    }
    pthread_mutex_unlock(&m->lock);
    return got;
}

void pipe_manifest_mark_compiled(PipeManifest *m, const uint32_t *indices, uint32_t n) {
    if (!m || !atomic_load_explicit(&m->open_ok, memory_order_acquire) || !indices || !n) return;
    pthread_mutex_lock(&m->lock);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t idx = indices[i];
        if (idx < m->count && m->recs[idx].compiled_epoch != m->cur_epoch) {
            m->recs[idx].compiled_epoch = m->cur_epoch;
            m->dirty = true;
            m->dirty_gen++;
        }
    }
    pthread_mutex_unlock(&m->lock);
}

/* ------------------------------------------------------------------ global runtime singleton */
static PipeManifest g_pipe_manifest;
static pthread_mutex_t g_pm_init_lock = PTHREAD_MUTEX_INITIALIZER;

bool vk_pipe_manifest_init(const PipeManifestEnv *env) {
    if (!env) return false;
    pthread_mutex_lock(&g_pm_init_lock);
    if (atomic_load_explicit(&g_pipe_manifest.open_ok, memory_order_acquire)) {
        uint32_t want = pipe_manifest_compute_epoch(env);
        if (g_pipe_manifest.cur_epoch == want && g_pipe_manifest.env.game_version == env->game_version) {
            pthread_mutex_unlock(&g_pm_init_lock);
            return true;
        }
        pipe_manifest_close(&g_pipe_manifest);
    }
    mkdir("cache", 0755);
    const char *p_env = getenv("LARECOMP_PIPE_MANIFEST_PATH");
    const char *mpath = (p_env && *p_env) ? p_env : PIPE_MANIFEST_DEFAULT_PATH;
    bool ok = pipe_manifest_open(&g_pipe_manifest, mpath, env);
    pthread_mutex_unlock(&g_pm_init_lock);
    return ok;
}

PipeManifest *vk_pipe_manifest_global(void) {
    return atomic_load_explicit(&g_pipe_manifest.open_ok, memory_order_acquire) ? &g_pipe_manifest : NULL;
}

void vk_pipe_manifest_record_live(uint64_t vs_spv_hash, uint64_t fs_spv_hash, uint32_t vs_nwords,
                                  uint32_t fs_nwords, const void *baked, uint32_t baked_size) {
    if (!atomic_load_explicit(&g_pipe_manifest.open_ok, memory_order_acquire)) return;
    /* Guardrail #2: live-built pipelines are already in active g_vk.pcache -> stamp cur_epoch! */
    pipe_manifest_record(&g_pipe_manifest, vs_spv_hash, fs_spv_hash, vs_nwords, fs_nwords,
                         baked, baked_size, g_pipe_manifest.cur_epoch);
}

void vk_pipe_manifest_flush(void) {
    if (atomic_load_explicit(&g_pipe_manifest.open_ok, memory_order_acquire)) pipe_manifest_save(&g_pipe_manifest);
}
