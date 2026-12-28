// Crash-safe single-fd indexed pack container for SPIR-V (.spv / .fp16.spv) and Maxwell .smeta v6 caches.
// SPIR-V is stored compressed (spv_codec.h + zlib, ~5x). Every record carries the tag of the translator configuration
// (translator, driver's shader flags) it was written under: shader_pack_compact drops what no recent one uses.
// Eliminates Android FUSE per-file lookup overhead across tens of thousands of loose shader cache files
// without live mmap resizing across concurrent render and compiler threads.
#ifndef VK_SHADER_PACK_H
#define VK_SHADER_PACK_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHADER_PACK_FILE_MAGIC   "BOTWSPK1"
#define SHADER_PACK_TABLE_MAGIC  "SHPKTBL1"
#define SHADER_PACK_FOOTER_MAGIC "SHPKIDX1"
#define SHADER_PACK_VERSION      2u  /* 2: compressed SPIR-V, configuration tags */
#define SHADER_PACK_REC_MAGIC    0x524B5053u  /* "SPKR" */
#define SHADER_PACK_MAX_PAYLOAD  (16u * 1024u * 1024u)

enum {
    SHADER_PACK_KIND_SPV      = 1u,
    SHADER_PACK_KIND_SMETA_V6 = 2u,
    SHADER_PACK_KIND_SPV_FP16 = 3u,
};

typedef struct {
    char magic[8];
    uint32_t version;
    uint32_t flags;
    uint64_t created_ns;
    uint8_t reserved[36];
    uint32_t header_crc;
} ShaderPackFileHdr;
_Static_assert(sizeof(ShaderPackFileHdr) == 64, "ShaderPackFileHdr must stay 64 bytes");

typedef struct {
    uint32_t magic;        /* SHADER_PACK_REC_MAGIC */
    uint32_t kind_stage;   /* bits[0..7]=kind, bits[8..15]=stage, bit 16=committed, bit 17=compressed, bits[18..31]=tag */
    uint64_t key_h1;       /* spv_hash (SPV/FP16) or meta_h1 (SMETA_V6) */
    uint64_t key_h2;       /* 0 (SPV/FP16) or meta_h2 (SMETA_V6) */
    uint64_t aux_u64;      /* SMETA_V6: spv_hash; SPV/FP16: 0 */
    uint32_t aux_u32;      /* SMETA_V6: out_mask; SPV/FP16: nwords */
    uint32_t payload_size; /* payload bytes as stored (1..16 MiB) */
    uint32_t payload_crc;  /* Castagnoli CRC32C of payload */
    uint32_t header_crc;   /* Castagnoli CRC32C of bytes [0..44) */
} ShaderPackRecHdr;
_Static_assert(sizeof(ShaderPackRecHdr) == 48, "ShaderPackRecHdr must stay 48 bytes");

typedef struct {
    uint64_t key_h1;
    uint64_t key_h2;
    uint64_t payload_off;
    uint64_t aux_u64;
    uint32_t aux_u32;
    uint32_t payload_size;
    uint32_t payload_crc;
    uint8_t kind;
    uint8_t stage;
    uint8_t occupied;
    uint8_t packed;       /* payload compressed: aux_u32 * 4 bytes once read */
    uint16_t tag;
    uint8_t used;         /* asked for since this process opened the pack (never on disk) */
    uint8_t pad[5];
} ShaderPackSlot;
_Static_assert(sizeof(ShaderPackSlot) == 56, "ShaderPackSlot must stay 56 bytes");

typedef struct {
    char magic[8];        /* SHADER_PACK_FOOTER_MAGIC ("SHPKIDX1") */
    uint32_t version;     /* SHADER_PACK_VERSION */
    uint32_t entry_count; /* number of ShaderPackSlot entries at data_end + 16 */
    uint64_t data_end;    /* aligned end of record stream (before 16 B table sentinel) */
    uint64_t table_bytes; /* entry_count * sizeof(ShaderPackSlot) */
    uint32_t table_crc;   /* CRC32C of slot array */
    uint32_t count_spv;
    uint32_t count_fp16;
    uint32_t count_smeta;
    uint8_t reserved[12];
    uint32_t footer_crc;  /* CRC32C of bytes [0..60) */
} ShaderPackFooter;
_Static_assert(sizeof(ShaderPackFooter) == 64, "ShaderPackFooter must stay 64 bytes");

typedef struct {
    uint64_t hits_spv;
    uint64_t hits_fp16;
    uint64_t hits_smeta;
    uint64_t misses;
    uint64_t stores;
    uint64_t dedup_skips;
    uint64_t crc_errors;
    uint64_t truncated_bytes;
    uint32_t count_spv;
    uint32_t count_fp16;
    uint32_t count_smeta;
    uint64_t file_bytes;
} ShaderPackStats;

typedef struct {
    uint32_t moved;       /* loose shaders now in the pack */
    uint32_t dropped;     /* malformed ones, translation metadata, unfinished files: only deleted */
    uint32_t left;        /* still there (stopped, no space) */
    uint64_t bytes_freed;
    uint64_t elapsed_ns;
} ShaderPackMigrateStats;

typedef struct {
    uint32_t kept;
    uint32_t dropped;
    uint64_t bytes_before;
    uint64_t bytes_after;
    uint64_t elapsed_ns;
    bool rewritten;       /* false: too little to gain */
} ShaderPackCompactStats;

typedef struct {
    int fd;
    uint64_t write_end;
    char path[256];
    pthread_rwlock_t swap_lock;  /* read: slots and fd belong together; written only when compaction changes the file */
    pthread_rwlock_t idx_lock;
    pthread_mutex_t write_lock;
    uint64_t space_checked_to;   /* (write_lock) free space was enough up to this file size */
    uint64_t reserve_bytes;      /* stores leave this much of the storage free */
    _Atomic uint32_t tag;        /* written into new records */
    ShaderPackSlot *slots;
    size_t cap;
    size_t count;
    _Atomic uint64_t hits_spv;
    _Atomic uint64_t hits_fp16;
    _Atomic uint64_t hits_smeta;
    _Atomic uint64_t misses;
    _Atomic uint64_t stores;
    _Atomic uint64_t dedup_skips;
    _Atomic uint64_t crc_errors;
    _Atomic uint32_t count_spv;
    _Atomic uint32_t count_fp16;
    _Atomic uint32_t count_smeta;
    uint64_t truncated_bytes;
    bool opened_via_footer;
    _Atomic bool footer_dirty;
    _Atomic bool open_ok;
} ShaderPack;

/* Standalone container API (safe to test on host/Bionic without Vulkan). */
bool shader_pack_open(ShaderPack *p, const char *path, bool create_if_missing);
void shader_pack_close(ShaderPack *p);
bool shader_pack_flush(ShaderPack *p);

bool shader_pack_has(ShaderPack *p, uint8_t kind, uint64_t key_h1, uint64_t key_h2);
bool shader_pack_peek_smeta(ShaderPack *p, uint64_t h1, uint64_t h2, uint8_t want_stage,
                            uint32_t *out_mask, uint64_t *out_spv_hash);

/* Returns malloc'd payload buffer verified by CRC32C, or NULL on miss/corruption. */
uint8_t *shader_pack_load(ShaderPack *p, uint8_t kind, uint64_t key_h1, uint64_t key_h2,
                          size_t *out_size, uint32_t *out_aux32, uint64_t *out_aux64);

/* Appends a record with write-lock deduplication (overwrite=true replaces a corrupt entry). */
bool shader_pack_store(ShaderPack *p, uint8_t kind, uint8_t stage, uint64_t key_h1, uint64_t key_h2,
                       uint32_t aux_u32, uint64_t aux_u64, const void *payload, size_t payload_size,
                       bool overwrite);

/* Tag of a translator configuration (never 0), and the one new records get. */
uint32_t shader_pack_make_tag(const char *build_id, const uint32_t *flags, size_t nflags);
void shader_pack_set_tag(ShaderPack *p, uint32_t tag);
uint32_t shader_pack_count_smeta_tag(ShaderPack *p, uint32_t tag);

/* Free bytes of the storage the pack is on (UINT64_MAX: not known). */
uint64_t shader_pack_free_bytes(ShaderPack *p);

/* Moves loose_dir's shaders (the cache before the pack) into the pack: a file is deleted only once its shader is on the
 * storage, so it can stop anywhere (*abort) and go on later. true: nothing is left there. */
bool shader_pack_migrate_loose_dir(ShaderPack *p, const char *loose_dir, const _Atomic int *abort,
                                   ShaderPackMigrateStats *out);

/* Rewrites the pack with the records of live_tags, the SPIR-V those use and what this process asked for (which takes
 * live_tags[0]). Other threads may load and store meanwhile. false: stopped or failed, the pack is as it was. */
bool shader_pack_compact(ShaderPack *p, const uint32_t *live_tags, int ntags, uint64_t min_gain, const _Atomic int *abort,
                         ShaderPackCompactStats *out);

void shader_pack_get_stats(ShaderPack *p, ShaderPackStats *out);

/* Global Vulkan runtime singleton helpers (gated by LARECOMP_SHADER_PACK=0/1). */
bool vk_shader_pack_enabled(void);
bool vk_shader_pack_init(void);
void vk_shader_pack_flush(void);
ShaderPack *vk_shader_pack_global(void);
bool vk_shader_pack_allow_loose_fallback(void);
bool vk_shader_pack_counts(int *out_spv, int *out_fp16, int *out_smeta);
const char *vk_shader_pack_loose_dir(void);
/* Loose files wait to be moved into the pack (vk_shader_pack_maintain: in the background, romfs_precompile.c).
 * LARECOMP_SHADER_PACK_KEEP_LOOSE=1: they stay, and are read when the pack hasn't the shader. */
bool vk_shader_pack_loose_pending(void);
void vk_shader_pack_maintain(const uint32_t *live_tags, int ntags, const _Atomic int *abort);

#ifdef __cplusplus
}
#endif

#endif
