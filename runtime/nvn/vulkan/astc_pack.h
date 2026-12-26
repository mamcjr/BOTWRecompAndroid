// Bounded single-fd segmented LZ4 disk cache (cache/astc_cache.pack) for CPU-transcoded BC textures.
// Uses lazy segment growth (8 segments, O(1) generation-based eviction), per-segment reader/writer locks,
// hardware Castagnoli CRC32C verification on both compressed and raw payloads, and an async background
// compression writer so the render thread never stalls on disk writes.
#ifndef VK_ASTC_PACK_H
#define VK_ASTC_PACK_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ASTC_PACK_FILE_MAGIC   "BOTWAPK1"
#define ASTC_PACK_TABLE_MAGIC  "APKTBL1"
#define ASTC_PACK_FOOTER_MAGIC "APKIDX1"
#define ASTC_PACK_SEG_MAGIC    0x47455341u  /* "ASEG" */
#define ASTC_PACK_REC_MAGIC    0x43545341u  /* "ASTC" */
#define ASTC_PACK_VERSION    1u
#define ASTC_PACK_NUM_SEGS   8u
#define ASTC_PACK_DEFAULT_MB 768u
#define ASTC_PACK_MIN_MB     128u
#define ASTC_PACK_MAX_MB     1024u
#define ASTC_PACK_MAX_RAW    (32u * 1024u * 1024u)

enum {
    ASTC_REC_FLAG_UNCOMPRESSED = 1u << 0,
};

typedef struct {
    char magic[8];
    uint32_t version;
    uint32_t num_segs;
    uint64_t seg_bytes;
    uint64_t created_ns;
    uint8_t reserved[28];
    uint32_t header_crc;
} AstcPackFileHdr;
_Static_assert(sizeof(AstcPackFileHdr) == 64, "AstcPackFileHdr must stay 64 bytes");

typedef struct {
    uint32_t magic;      /* ASTC_PACK_SEG_MAGIC */
    uint32_t seg_idx;
    uint64_t gen_id;     /* strictly monotonic > 0 */
    uint8_t reserved[44];
    uint32_t header_crc;
} AstcPackSegHdr;
_Static_assert(sizeof(AstcPackSegHdr) == 64, "AstcPackSegHdr must stay 64 bytes");

typedef struct {
    uint32_t magic;      /* ASTC_PACK_REC_MAGIC */
    uint32_t flags;      /* bit 0: uncompressed; bit 16: committed */
    uint64_t gen_id;     /* must match enclosing segment's gen_id */
    uint64_t key_hi;
    uint64_t key_lo;
    uint32_t raw_size;
    uint32_t comp_size;
    uint32_t raw_crc;    /* CRC32C of decoded output bytes */
    uint32_t comp_crc;   /* CRC32C of stored payload bytes */
    uint32_t header_crc; /* CRC32C of bytes [0..48) */
    uint32_t pad0;
} AstcPackRecHdr;
_Static_assert(sizeof(AstcPackRecHdr) == 56, "AstcPackRecHdr must stay 56 bytes");

typedef struct {
    uint64_t key_hi;
    uint64_t key_lo;
    uint64_t gen_id;
    uint64_t payload_off;
    uint32_t raw_size;
    uint32_t comp_size;
    uint32_t raw_crc;
    uint32_t comp_crc;
    uint8_t seg_idx;
    uint8_t rec_flags;
    uint8_t occupied;
    uint8_t pad;
    uint32_t pad2;
} AstcPackSlot;
_Static_assert(sizeof(AstcPackSlot) == 56, "AstcPackSlot must stay 56 bytes");

typedef struct {
    char magic[8];                              /* ASTC_PACK_FOOTER_MAGIC ("APKIDX1") */
    uint32_t version;                           /* ASTC_PACK_VERSION */
    uint32_t num_segs;                          /* ASTC_PACK_NUM_SEGS (8) */
    uint64_t seg_bytes;                         /* bytes per segment */
    uint64_t data_end;                          /* 16B-aligned end of segment data (start of 16B sentinel) */
    uint64_t table_bytes;                       /* entry_count * sizeof(AstcPackSlot) */
    uint64_t next_gen;                          /* next generation id (> max seg_gen) */
    uint64_t seg_gen[ASTC_PACK_NUM_SEGS];       /* per-segment generation id (0 = unused) */
    uint64_t seg_write_pos[ASTC_PACK_NUM_SEGS]; /* per-segment write cursor */
    uint32_t entry_count;                       /* compacted live AstcPackSlot count */
    uint32_t active_seg;                        /* active write segment [0..num_segs-1] */
    uint32_t table_crc;                         /* CRC32C of slot array */
    uint32_t flags;                             /* reserved (0) */
    uint8_t reserved[12];
    uint32_t footer_crc;                        /* CRC32C of bytes [0..204) */
} AstcPackFooter;
_Static_assert(sizeof(AstcPackFooter) == 208, "AstcPackFooter must stay 208 bytes");

typedef struct {
    uint64_t hits;
    uint64_t misses;
    uint64_t stores;
    uint64_t skipped_incompressible;
    uint64_t queue_drops;
    uint64_t crc_errors;
    uint64_t lz4_errors;
    uint64_t seg_evictions;
    uint64_t hit_raw_bytes;
    uint64_t hit_comp_bytes;
    uint64_t store_raw_bytes;
    uint64_t store_comp_bytes;
    uint64_t file_bytes;
    uint64_t cap_bytes;
    uint32_t live_entries;
} AstcPackStats;

typedef struct AstcWriteJob {
    uint64_t key_hi;
    uint64_t key_lo;
    uint32_t raw_size;
    uint8_t allow_low_ratio;
    uint8_t *raw_copy;
    struct AstcWriteJob *next;
} AstcWriteJob;

typedef struct {
    int fd;
    uint32_t num_segs;
    uint64_t seg_bytes;
    uint64_t seg_gen[ASTC_PACK_NUM_SEGS];
    uint64_t seg_write_pos[ASTC_PACK_NUM_SEGS];
    uint32_t active_seg;
    uint64_t next_gen;
    char path[256];

    pthread_rwlock_t idx_lock;
    pthread_rwlock_t seg_lock[ASTC_PACK_NUM_SEGS];
    pthread_mutex_t write_lock;
    AstcPackSlot *slots;
    size_t cap;
    size_t count;

    /* Bounded async background compressor/writer. */
    pthread_t wr_thread;
    bool wr_started;
    bool wr_stop;
    pthread_mutex_t q_lock;
    pthread_cond_t q_more;
    pthread_cond_t q_idle;
    AstcWriteJob *q_head;
    AstcWriteJob *q_tail;
    size_t q_bytes;
    size_t q_count;
    bool q_busy;

    _Atomic uint64_t hits;
    _Atomic uint64_t misses;
    _Atomic uint64_t stores;
    _Atomic uint64_t skipped_incompressible;
    _Atomic uint64_t queue_drops;
    _Atomic uint64_t crc_errors;
    _Atomic uint64_t lz4_errors;
    _Atomic uint64_t seg_evictions;
    _Atomic uint64_t hit_raw_bytes;
    _Atomic uint64_t hit_comp_bytes;
    _Atomic uint64_t store_raw_bytes;
    _Atomic uint64_t store_comp_bytes;
    uint64_t footer_data_end;
    bool footer_on_disk;
    bool opened_via_footer;
    _Atomic bool footer_dirty;
    _Atomic bool open_ok;
} AstcPack;

/* Format/size eligibility policy (pure function; unit-tested independently).
 * bc_vk_fmt is the Vulkan VK_FORMAT_BC* enum value (numeric values from vulkan_core.h). */
bool astc_pack_format_eligible(uint32_t bc_vk_fmt, uint32_t dst_vk_fmt, uint32_t wb, uint32_t hb,
                               bool bc1_large_on, bool *out_allow_low_ratio);

/* Fast deterministic 128-bit content key over source BC blocks + target format metadata. */
void astc_pack_make_key(uint32_t bc_vk_fmt, uint32_t dst_vk_fmt, uint8_t dst_mode, uint32_t wb, uint32_t hb,
                        const uint8_t *blocks, size_t in_bytes, uint64_t *out_hi, uint64_t *out_lo);

/* Standalone container API (safe to test without Vulkan). */
bool astc_pack_open(AstcPack *p, const char *path, uint64_t cap_bytes, bool start_async_writer);
void astc_pack_close(AstcPack *p);
void astc_pack_drain(AstcPack *p);
bool astc_pack_flush(AstcPack *p);

/* Zero-copy read: decompresses directly into dst_out (exact size raw_size) and verifies CRC32C. */
bool astc_pack_lookup(AstcPack *p, uint64_t key_hi, uint64_t key_lo, void *dst_out, size_t raw_size);

/* Synchronous store (used by unit tests and background writer). */
bool astc_pack_store_sync(AstcPack *p, uint64_t key_hi, uint64_t key_lo, const void *raw_data,
                          size_t raw_size, bool allow_low_ratio);

/* Non-blocking async enqueue: copies raw_data into bounded 32 MiB queue. */
bool astc_pack_enqueue(AstcPack *p, uint64_t key_hi, uint64_t key_lo, const void *raw_data,
                       size_t raw_size, bool allow_low_ratio);

/* Zero-copy ownership handoff variant for cached-RAM decode buffers (frees raw_owned on drop/done). */
bool astc_pack_can_enqueue(AstcPack *p, size_t raw_size);
bool astc_pack_enqueue_owned(AstcPack *p, uint64_t key_hi, uint64_t key_lo, uint8_t *raw_owned,
                             size_t raw_size, bool allow_low_ratio);

void astc_pack_get_stats(AstcPack *p, AstcPackStats *out);

/* Global Vulkan runtime singleton helpers (LARECOMP_ASTC_CACHE=0/1, LARECOMP_ASTC_CACHE_MB,
 * LARECOMP_ASTC_CACHE_BC1_LARGE=0/1). */
bool vk_astc_pack_enabled(void);
bool vk_astc_pack_bc1_large_enabled(void);
AstcPack *vk_astc_pack_global(void);
void vk_astc_pack_drain_and_flush(void);
void vk_astc_pack_report(const char *where);

#ifdef __cplusplus
}
#endif

#endif
