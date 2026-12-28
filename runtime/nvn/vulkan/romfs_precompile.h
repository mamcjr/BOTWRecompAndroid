// Stage S13 Gate 3: Multi-core startup RomFS shader precompiler & batched flat-RSS PipeKey prewarmer.
// Scans LayeredFS archives (mods > coop/overlay > DLC > romfs.bin) in strict stage order:
//   Stage 1a: Core world shaders (Pack/Bootup_Graphics.pack + Pack/TitleBG.pack/tera_resource)
//   Stage 1b: Effect shaders (Effect/*.sesetlist, gated by LARECOMP_PRECOMPILE_EFFECTS=1)
//   Beside stage 1, where pipelines are compiled one at a time (vk_compile_lock.h): the effects' compute shaders
//   Stage 2:  Batched (64-128) PipeKey prewarm -> immediate vkDestroyPipeline + atomic checkpoints
// Supports epoch-smart <50 ms fast-skip via cache/precompile_state.bin and non-blocking UI / background detach.
// The state remembers the last few configurations (driver, mods, game version): going back to one skips too. Afterwards,
// in the background, the pack is tidied: loose files of the older cache moved in, unused configurations dropped.
#ifndef VK_ROMFS_PRECOMPILE_H
#define VK_ROMFS_PRECOMPILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PRECOMPILE_STATE_MAGIC   "BOTWPC01"
#define PRECOMPILE_STATE_VERSION 2u  /* 2: up to PRECOMPILE_STATE_MAX records, the last used first */
#define PRECOMPILE_STATE_MAX     4
#define PRECOMPILE_STATE_PATH    "cache/precompile_state.bin"

typedef enum {
    PRECOMPILE_STAGE_IDLE = 0,
    PRECOMPILE_STAGE_SCANNING = 1,
    PRECOMPILE_STAGE_CORE_SHADERS = 2,
    PRECOMPILE_STAGE_EFFECT_SHADERS = 3,
    PRECOMPILE_STAGE_PIPELINES = 4,
    PRECOMPILE_STAGE_DONE = 5,
} PrecompileStage;

typedef struct {
    char magic[8];
    uint32_t version;
    uint32_t flags;
    uint64_t romfs_fp;
    uint32_t driver_epoch;
    uint32_t shaders_done;
    uint32_t pipelines_done;
    uint32_t pack_tag;     /* the shader pack's records of this configuration */
    uint32_t pack_smeta;   /* and how many there were at least */
    uint32_t cs_epoch;     /* the driver_epoch the effects' compute shaders were compiled for (0: not yet) */
    uint32_t reserved[3];
    uint32_t crc32c;
} PrecompileState;
_Static_assert(sizeof(PrecompileState) == 64, "PrecompileState must stay 64 bytes");

typedef struct {
    PrecompileStage stage;
    uint32_t shaders_done;
    uint32_t shaders_total;
    uint32_t shaders_cached;
    uint32_t pipes_done;
    uint32_t pipes_total;
    uint32_t pipes_cached;
    uint32_t elapsed_ms;
    uint32_t peak_rss_mb;
    bool active;
    bool background;
    bool done;
} PrecompileProgress;

typedef struct {
    uint32_t vs_tf;
    uint32_t fs_tf;
    uint8_t trsw_perf;
    uint8_t pad[3];
    const char *meta_build_id;
    uint64_t gmem_base;
    uint64_t gmem_size;
    uint32_t vk_flags;
    uint32_t hdr_mode;
    uint32_t reserved_flags;
    uint32_t baked_size;
    int32_t game_version;
    uint32_t driver_epoch;
    uint32_t pack_tag;
    bool pcache_empty;
    bool pipe_cache_ctrl;
} VkPrecompileEnv;

/* ---- Standalone archive & state API (unit-testable without Vulkan) ---- */
typedef struct {
    uint8_t *code;
    uint32_t size;
    uint32_t const_off;
    uint32_t const_sz;
    uint64_t h1;
    uint64_t h2;
    uint8_t stage; /* STAGE_VERTEX or STAGE_FRAGMENT */
} RomfsCodeBlob;

typedef struct {
    uint32_t vs_idx;
    uint32_t fs_idx;
    uint64_t pair_h1;
    uint64_t pair_h2;
} RomfsShaderPair;

typedef struct {
    RomfsCodeBlob *blobs;
    uint32_t nblobs, cap_blobs;
    uint64_t *blob_kh1;
    uint32_t *blob_slot; /* 1-based */
    size_t blob_idx_cap;

    RomfsShaderPair *pairs;
    uint32_t npairs, cap_pairs;
    uint64_t *pair_kh1;
    uint32_t *pair_slot; /* 1-based */
    size_t pair_idx_cap;

    uint32_t n_bnsh;
    uint32_t n_bahs;
    uint32_t n_filtered;
    uint32_t n_dedup_skips;
} RomfsPairSet;

void romfs_pair_set_init(RomfsPairSet *s);
void romfs_pair_set_free(RomfsPairSet *s);

/* Scans raw BNSH/grsc, BAHS v9 (.sharcb), or Yaz0/SARC-wrapped shader containers into s. */
uint32_t romfs_scan_bnsh(const uint8_t *data, size_t size, RomfsPairSet *s);
uint32_t romfs_scan_bahs(const uint8_t *data, size_t size, RomfsPairSet *s);
uint32_t romfs_scan_blob(const uint8_t *data, size_t size, int max_depth, RomfsPairSet *s);

/* The compute shaders of an effect archive (a BNSH's sixth stage: they move its particles), each kept once. */
typedef struct {
    uint8_t *code;
    uint32_t size;
    uint32_t const_off;
    uint32_t local[3];
    uint32_t uses;
    uint64_t h1;
} RomfsComputeShader;
typedef struct {
    RomfsComputeShader *v;
    uint32_t n, cap;
} RomfsComputeSet;
void romfs_scan_compute(const uint8_t *data, size_t size, RomfsComputeSet *s);
void romfs_compute_set_sort(RomfsComputeSet *s);  /* the most used first */
void romfs_compute_set_free(RomfsComputeSet *s);

int precompile_state_load_all(const char *path, PrecompileState *out, int max);
bool precompile_state_load(const char *path, PrecompileState *out);  /* the last used */
/* Puts st first; the others stay (not one of the same romfs_fp), up to PRECOMPILE_STATE_MAX. */
bool precompile_state_save(const char *path, const PrecompileState *st);
/* current, then the last used configurations' other pack tags, at most max in all; the records with another tag are
 * removed. 0: they couldn't be. */
int precompile_state_live_tags(const char *path, uint32_t current, uint32_t *tags, int max);
bool precompile_state_matches(const PrecompileState *st, uint64_t romfs_fp, uint32_t driver_epoch,
                              bool pcache_empty, uint32_t uncompiled_pipes);

/* ---- Vulkan runtime coordinator API ---- */
bool vk_precompile_enabled(bool headless);
bool vk_precompile_begin(const char *root);
void vk_precompile_get_progress(PrecompileProgress *out);
void vk_precompile_detach_to_background(void);
void vk_precompile_stop_and_drain(void);
void vk_precompile_run_headless(const char *root);
void vk_exec_get_precompile_env(VkPrecompileEnv *out);  /* exec.c: the current configuration */
bool vk_exec_precompile_flags_current(uint32_t vs_tf, uint32_t fs_tf);  /* (false: a setting changed since) */

#ifdef __cplusplus
}
#endif

#endif
