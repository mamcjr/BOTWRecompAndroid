// Canonical harvested graphics PipeKey manifest (cache/pipe_manifest.bin) for Gate 3 startup prewarming.
// Stores self-contained (vs_spv_hash, fs_spv_hash, baked PipeKey) records with per-record compiled_epoch
// so live gameplay harvests do not re-trigger the startup precompile screen on subsequent launches.
#ifndef VK_PIPE_MANIFEST_H
#define VK_PIPE_MANIFEST_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIPE_MANIFEST_MAGIC   "BOTWPM01"
#define PIPE_MANIFEST_VERSION 1u
#define PIPE_MANIFEST_MAX_CAP 16384u
#define PIPE_MANIFEST_BAKED_MAX 768u

typedef struct {
    char magic[8];
    uint32_t version;
    uint32_t baked_size;
    uint32_t count;
    uint32_t driver_epoch;
    int32_t game_version;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t driver_version;
    uint32_t vk_flags;
    uint32_t hdr_mode;
    uint32_t reserved_flags;
    uint32_t trsw_perf;
    uint8_t cache_uuid[16];
    uint32_t payload_crc;
    uint32_t header_crc;
} PipeManifestHdr;
_Static_assert(sizeof(PipeManifestHdr) == 80, "PipeManifestHdr must stay 80 bytes");

typedef struct {
    uint64_t vs_spv_hash;
    uint64_t fs_spv_hash;
    uint32_t vs_nwords;
    uint32_t fs_nwords;
    uint32_t compiled_epoch; /* 0 = needs prewarm; == active epoch -> already in vk_pipelines */
    uint32_t flags;
    uint8_t baked[PIPE_MANIFEST_BAKED_MAX]; /* exact PipeKey tail from offsetof(PipeKey, color) */
} PipeManifestRec;

typedef struct {
    int32_t game_version;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t driver_version;
    uint32_t vk_flags;
    uint32_t hdr_mode;
    uint32_t reserved_flags;
    uint32_t trsw_perf;
    uint32_t baked_size;
    uint8_t cache_uuid[16];
} PipeManifestEnv;

typedef struct {
    PipeManifestEnv env;
    uint32_t cur_epoch;
    char path[256];
    pthread_mutex_t lock;
    pthread_mutex_t save_lock;
    PipeManifestRec *recs;
    uint32_t count;
    uint32_t cap;
    uint32_t saved_count;
    uint64_t dirty_gen;
    bool dirty;
    /* Open-addressed hash set of (vs_spv_hash, fs_spv_hash, baked[0..baked_size)). */
    uint64_t *idx_hash;
    uint32_t *idx_slot; /* 1-based index into recs */
    size_t idx_cap;
    _Atomic bool open_ok;
} PipeManifest;

/* Deterministic 32-bit epoch binding driver + active render config (HDR10, ROAA, VSTRIM). */
uint32_t pipe_manifest_compute_epoch(const PipeManifestEnv *env);

bool pipe_manifest_open(PipeManifest *m, const char *path, const PipeManifestEnv *env);
void pipe_manifest_close(PipeManifest *m);
bool pipe_manifest_save(PipeManifest *m);

/* Records a pipeline observed live (or imported). Returns true if newly inserted. */
bool pipe_manifest_record(PipeManifest *m, uint64_t vs_spv_hash, uint64_t fs_spv_hash,
                          uint32_t vs_nwords, uint32_t fs_nwords, const void *baked, uint32_t baked_size,
                          uint32_t compiled_epoch);

/* Counts total records under lock. */
uint32_t pipe_manifest_count(PipeManifest *m);

/* Counts how many records need startup prewarming (all records if pcache_empty, else epoch != cur_epoch). */
uint32_t pipe_manifest_count_uncompiled(PipeManifest *m, bool pcache_empty);

/* Copies out a snapshot of uncompiled records (up to max_out) + their indices for batched compilation. */
uint32_t pipe_manifest_snapshot_uncompiled(PipeManifest *m, bool pcache_empty, PipeManifestRec *out_recs,
                                           uint32_t *out_indices, uint32_t max_out);

/* Marks compiled indices with cur_epoch after vkCreateGraphicsPipelines succeeds. */
void pipe_manifest_mark_compiled(PipeManifest *m, const uint32_t *indices, uint32_t n);

/* Global Vulkan runtime singleton helpers. */
bool vk_pipe_manifest_init(const PipeManifestEnv *env);
PipeManifest *vk_pipe_manifest_global(void);
void vk_pipe_manifest_record_live(uint64_t vs_spv_hash, uint64_t fs_spv_hash, uint32_t vs_nwords,
                                  uint32_t fs_nwords, const void *baked, uint32_t baked_size);
void vk_pipe_manifest_flush(void);

#ifdef __cplusplus
}
#endif

#endif
