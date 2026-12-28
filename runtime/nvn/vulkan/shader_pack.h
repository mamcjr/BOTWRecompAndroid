// Crash-safe single-fd indexed pack container for SPIR-V (.spv / .fp16.spv) and Maxwell .smeta v6 caches.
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
#define SHADER_PACK_VERSION      1u
#define SHADER_PACK_REC_MAGIC    0x524B5053u  /* "SPKR" */
#define SHADER_PACK_MAX_PAYLOAD  (16u * 1024u * 1024u)

enum {
    SHADER_PACK_FLAG_IMPORTED_LOOSE = 1u << 0,
};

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
    uint32_t kind_stage;   /* bits[0..7]=kind, bits[8..15]=stage, bit 16=committed */
    uint64_t key_h1;       /* spv_hash (SPV/FP16) or meta_h1 (SMETA_V6) */
    uint64_t key_h2;       /* 0 (SPV/FP16) or meta_h2 (SMETA_V6) */
    uint64_t aux_u64;      /* SMETA_V6: spv_hash; SPV/FP16: 0 */
    uint32_t aux_u32;      /* SMETA_V6: out_mask; SPV/FP16: nwords */
    uint32_t payload_size; /* payload bytes (1..16 MiB) */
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
    uint8_t pad;
} ShaderPackSlot;
_Static_assert(sizeof(ShaderPackSlot) == 48, "ShaderPackSlot must stay 48 bytes");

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
    uint32_t imported_spv;
    uint32_t imported_fp16;
    uint32_t imported_smeta_v6;
    uint32_t skipped_stale_smeta;
    uint32_t skipped_invalid;
    uint64_t elapsed_ns;
    uint64_t output_bytes;
} ShaderPackImportStats;

typedef struct {
    int fd;
    uint64_t write_end;
    uint32_t file_flags;
    char path[256];
    pthread_rwlock_t idx_lock;
    pthread_mutex_t write_lock;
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

/* Non-destructive one-time importer: streams loose cache/spirv into pack_path.tmp -> fsync -> rename. */
bool shader_pack_import_loose_dir(const char *loose_dir, const char *pack_path, ShaderPackImportStats *out_stats);

/* Opt-in cold cleanup of loose .spv/.smeta files (only call when explicitly requested after verification). */
uint32_t shader_pack_cleanup_loose_dir(const char *loose_dir);

void shader_pack_get_stats(ShaderPack *p, ShaderPackStats *out);

/* Global Vulkan runtime singleton helpers (gated by LARECOMP_SHADER_PACK=0/1). */
bool vk_shader_pack_enabled(void);
bool vk_shader_pack_init(void);
void vk_shader_pack_flush(void);
ShaderPack *vk_shader_pack_global(void);
bool vk_shader_pack_allow_loose_fallback(void);
bool vk_shader_pack_counts(int *out_spv, int *out_fp16, int *out_smeta);

#ifdef __cplusplus
}
#endif

#endif
