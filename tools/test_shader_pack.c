// Native Bionic/host regression tests for Gate 1 shader_cache.pack (runtime/nvn/vulkan/shader_pack.c):
// - Castagnoli CRC32C hardware vs scalar bit-identity
// - .spv, .fp16.spv, and .smeta v6 (including MW_PERF_VSTRIM (VS, FS) pair keys) round-trip
// - CRC32C payload bit-flip detection, tombstoning, and transparent re-store healing
// - Torn tail crash/truncation recovery on reopen
// - Multi-threaded concurrent readers (4T) + writers (4T) with write-lock deduplication
// - Non-destructive loose cache/spirv importer filtering dead v3/v4/v5 .smeta zombies and malformed .spv
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvn/vulkan/pack_crc32c.h"
#include "nvn/vulkan/shader_cache.h"
#include "nvn/vulkan/shader_meta_cache.h"
#include "nvn/vulkan/shader_pack.h"
#ifdef __ANDROID__
#include "nvn/vulkan/watchdog.h"
WdMark vk_wd_enter(uint32_t stage, uint64_t arg) { (void)stage; (void)arg; return (WdMark){0}; }
void vk_wd_leave(WdMark m) { (void)m; }
#endif

static void make_valid_spv(uint32_t *words, size_t nwords, uint32_t seed) {
    assert(nwords >= 8);
    words[0] = 0x07230203u;
    words[1] = 0x00010600u;
    words[2] = 0x000D000Bu;
    words[3] = 64u;
    words[4] = 0u;
    for (size_t i = 5; i < nwords; i++) {
        words[i] = (1u << 16) | ((seed + (uint32_t)i) & 0xFFFFu);
    }
    assert(vk_shader_cache_framed(words, nwords));
}

static void make_dummy_si(ShaderInfo *si, int stage, uint32_t out_mask, uint32_t seed) {
    memset(si, 0, sizeof *si);
    si->stage = stage;
    si->cbuf_mask = 0x5u;
    si->cbuf_size[0] = 256u;
    si->cbuf_size[2] = 512u;
    si->ntex = 2;
    si->tex[0].handle_offset = 0x20u + seed;
    si->tex[0].type = TEXTYPE_2D;
    si->tex[0].sampled = true;
    si->tex[1].handle_offset = 0x28u;
    si->tex[1].type = TEXTYPE_2D_ARRAY;
    si->tex[1].is_array = true;
    si->tex[1].shadow = true;
    si->attr_mask = 0xFu;
    si->out_mask = out_mask;
    si->uses_gmem = (seed & 1u) != 0;
    si->num_insts = 42u + seed;
}

static void test_crc32c_parity(void) {
    uint8_t buf[1031];
    for (size_t i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)((i * 131u + 17u) & 0xFFu);
    /* Standard iSCSI CRC32C check value for "123456789" is 0xE3069283. */
    const char *check = "123456789";
    assert(vk_pack_crc32c(check, 9) == 0xE3069283u);
    assert(vk_pack_crc32c_scalar(check, 9) == 0xE3069283u);
    for (size_t len = 0; len <= sizeof buf; len += 13) {
        assert(vk_pack_crc32c(buf, len) == vk_pack_crc32c_scalar(buf, len));
    }
}

static void test_roundtrip_vstrim_and_corruption(const char *dir) {
    char ppath[256];
    snprintf(ppath, sizeof ppath, "%s/rt.pack", dir);
    unlink(ppath);

    ShaderPack pk;
    assert(shader_pack_open(&pk, ppath, true));

    uint32_t spv_vs[64], spv_fs[48], spv_fp16[48];
    make_valid_spv(spv_vs, 64, 1);
    make_valid_spv(spv_fs, 48, 2);
    make_valid_spv(spv_fp16, 48, 3);
    uint64_t vs_spv_h = 0x1111222233334444ull;
    uint64_t fs_spv_h = 0x5555666677778888ull;

    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, vs_spv_h, 0, 64, 0, spv_vs, sizeof spv_vs, false));
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, fs_spv_h, 0, 48, 0, spv_fs, sizeof spv_fs, false));
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV_FP16, 0, fs_spv_h, 0, 48, 0, spv_fp16, sizeof spv_fp16, false));

    /* Deduplication: re-storing same key skips disk append. */
    ShaderPackStats st0, st1;
    shader_pack_get_stats(&pk, &st0);
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, vs_spv_h, 0, 64, 0, spv_vs, sizeof spv_vs, false));
    shader_pack_get_stats(&pk, &st1);
    assert(st1.file_bytes == st0.file_bytes);
    assert(st1.dedup_skips == st0.dedup_skips + 1);

    /* MW_PERF_VSTRIM paired (VS, FS) .smeta v6 keys: same VS paired with two different FS masks. */
    uint64_t pair1_h1 = 0, pair1_h2 = 0, pair2_h1 = 0, pair2_h2 = 0;
    assert(mw_vstrim_pair_key(0xAAA1ull, 0xBBB1ull, 0xCCC1ull, 0xDDD1ull, &pair1_h1, &pair1_h2));
    assert(mw_vstrim_pair_key(0xAAA1ull, 0xBBB1ull, 0xCCC2ull, 0xDDD2ull, &pair2_h1, &pair2_h2));
    assert(pair1_h1 != pair2_h1 || pair1_h2 != pair2_h2);

    ShaderInfo si_vs1, si_vs2;
    make_dummy_si(&si_vs1, STAGE_VERTEX, 0x0007u, 1);
    make_dummy_si(&si_vs2, STAGE_VERTEX, 0x00FFu, 2);
    uint8_t mbuf1[sizeof(MwMetaHdr) + 64 * sizeof(MwMetaTex)];
    uint8_t mbuf2[sizeof(MwMetaHdr) + 64 * sizeof(MwMetaTex)];
    size_t msz1 = mw_meta_encode(pair1_h1, pair1_h2, STAGE_VERTEX, &si_vs1, vs_spv_h, true, 0, mbuf1, sizeof mbuf1);
    size_t msz2 = mw_meta_encode(pair2_h1, pair2_h2, STAGE_VERTEX, &si_vs2, vs_spv_h, false, 0, mbuf2, sizeof mbuf2);
    assert(msz1 > sizeof(MwMetaHdr) && msz2 > sizeof(MwMetaHdr));
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SMETA_V6, STAGE_VERTEX, pair1_h1, pair1_h2, si_vs1.out_mask, vs_spv_h, mbuf1, msz1, false));
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SMETA_V6, STAGE_VERTEX, pair2_h1, pair2_h2, si_vs2.out_mask, vs_spv_h, mbuf2, msz2, false));

    uint32_t out_mask = 0;
    uint64_t out_spv = 0;
    assert(shader_pack_peek_smeta(&pk, pair1_h1, pair1_h2, STAGE_VERTEX, &out_mask, &out_spv));
    assert(out_mask == 0x0007u && out_spv == vs_spv_h);
    assert(shader_pack_peek_smeta(&pk, pair2_h1, pair2_h2, STAGE_VERTEX, &out_mask, &out_spv));
    assert(out_mask == 0x00FFu && out_spv == vs_spv_h);
    assert(!shader_pack_peek_smeta(&pk, pair1_h1, pair1_h2, STAGE_FRAGMENT, &out_mask, &out_spv));

    /* Decode full .smeta v6 from pack and verify fields. */
    size_t got_sz = 0;
    uint8_t *raw_m = shader_pack_load(&pk, SHADER_PACK_KIND_SMETA_V6, pair1_h1, pair1_h2, &got_sz, NULL, NULL);
    assert(raw_m && got_sz == msz1);
    uint64_t dec_spv = 0;
    bool dec_vid = false;
    ShaderInfo *dec = mw_meta_decode(raw_m, got_sz, pair1_h1, pair1_h2, STAGE_VERTEX, &dec_spv, &dec_vid, NULL);
    free(raw_m);
    assert(dec && dec_spv == vs_spv_h && dec_vid && dec->out_mask == 0x0007u && dec->ntex == 2);
    free(dec->msl);
    free(dec);

    /* First verify clean reopen uses the single-read SHPKIDX1 trailing footer! */
    ShaderPackStats st_before_close;
    shader_pack_get_stats(&pk, &st_before_close);
    uint64_t clean_data_end = (st_before_close.file_bytes + 15ull) & ~15ull;
    shader_pack_close(&pk);

    assert(shader_pack_open(&pk, ppath, false));
    assert(pk.opened_via_footer);
    assert(shader_pack_peek_smeta(&pk, pair1_h1, pair1_h2, STAGE_VERTEX, &out_mask, &out_spv));
    assert(out_mask == 0x0007u && out_spv == vs_spv_h);

    /* Close and append torn/corrupt tail bytes; verify reopen falls back to linear scan and truncates cleanly. */
    shader_pack_close(&pk);
    int raw_fd = open(ppath, O_RDWR);
    assert(raw_fd >= 0);
    struct stat sb;
    assert(fstat(raw_fd, &sb) == 0);
    uint64_t clean_sz = (uint64_t)sb.st_size;
    uint8_t junk[93];
    memset(junk, 0xAB, sizeof junk);
    assert(pwrite(raw_fd, junk, sizeof junk, (off_t)clean_sz) == (ssize_t)sizeof junk);
    /* Also flip 1 byte inside the very first SPV payload (offset 64 + 48 + 16 = 128) to test CRC32C rejection! */
    uint8_t b = 0;
    assert(pread(raw_fd, &b, 1, 128) == 1);
    b ^= 0xFFu;
    assert(pwrite(raw_fd, &b, 1, 128) == 1);
    close(raw_fd);

    assert(shader_pack_open(&pk, ppath, false));
    assert(!pk.opened_via_footer);
    ShaderPackStats st2;
    shader_pack_get_stats(&pk, &st2);
    assert(st2.truncated_bytes >= sizeof junk);
    assert(st2.file_bytes == clean_data_end);

    /* Corrupt SPV must fail CRC32C and return NULL, then self-heal on re-store. */
    assert(shader_pack_load(&pk, SHADER_PACK_KIND_SPV, vs_spv_h, 0, &got_sz, NULL, NULL) == NULL);
    shader_pack_get_stats(&pk, &st2);
    assert(st2.crc_errors == 1);
    assert(!shader_pack_has(&pk, SHADER_PACK_KIND_SPV, vs_spv_h, 0));
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, vs_spv_h, 0, 64, 0, spv_vs, sizeof spv_vs, false));
    uint8_t *healed = shader_pack_load(&pk, SHADER_PACK_KIND_SPV, vs_spv_h, 0, &got_sz, NULL, NULL);
    assert(healed && got_sz == sizeof spv_vs && memcmp(healed, spv_vs, sizeof spv_vs) == 0);
    free(healed);

    /* Other records stayed intact after reopen + truncation. */
    uint8_t *fp16_got = shader_pack_load(&pk, SHADER_PACK_KIND_SPV_FP16, fs_spv_h, 0, &got_sz, NULL, NULL);
    assert(fp16_got && got_sz == sizeof spv_fp16 && memcmp(fp16_got, spv_fp16, sizeof spv_fp16) == 0);
    free(fp16_got);

    /* Simulate crash after appending a small record on top of a footer-opened pack (without flushing footer). */
    shader_pack_close(&pk);
    assert(shader_pack_open(&pk, ppath, false));
    assert(pk.opened_via_footer);
    uint32_t spv_small[8];
    make_valid_spv(spv_small, 8, 99);
    uint64_t small_h = 0x777788889999AAAAull;
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, small_h, 0, 8, 0, spv_small, sizeof spv_small, false));
    /* Crash simulation: close raw fd directly without calling shader_pack_close() (no new footer written). */
    int leaked_fd = pk.fd;
    pk.fd = -1;
    shader_pack_close(&pk);
    close(leaked_fd);

    assert(shader_pack_open(&pk, ppath, false));
    assert(!pk.opened_via_footer);
    uint8_t *small_got = shader_pack_load(&pk, SHADER_PACK_KIND_SPV, small_h, 0, &got_sz, NULL, NULL);
    assert(small_got && got_sz == sizeof spv_small && memcmp(small_got, spv_small, sizeof spv_small) == 0);
    free(small_got);
    assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV, vs_spv_h, 0));
    assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV_FP16, fs_spv_h, 0));

    shader_pack_close(&pk);
    unlink(ppath);
}

typedef struct {
    ShaderPack *pk;
    int tid;
    _Atomic int *done_writers;
} MtArg;

static void *mt_writer(void *arg) {
    MtArg *a = (MtArg *)arg;
    uint32_t words[32];
    for (int i = 0; i < 60; i++) {
        /* Intentionally overlap keys [0..29] across threads to hammer write-lock deduplication. */
        uint32_t key_id = (uint32_t)((i < 30) ? (i + 1) : (a->tid * 100 + i + 1));
        make_valid_spv(words, 32, key_id);
        uint64_t h = 0xF00D000000000000ull | key_id;
        assert(shader_pack_store(a->pk, SHADER_PACK_KIND_SPV, 0, h, 0, 32, 0, words, sizeof words, false));
    }
    atomic_fetch_add(a->done_writers, 1);
    return NULL;
}

static void *mt_reader(void *arg) {
    MtArg *a = (MtArg *)arg;
    uint32_t expect[32];
    int hits = 0;
    while (atomic_load(a->done_writers) < 4 || hits < 20) {
        for (uint32_t k = 1; k <= 30; k++) {
            uint64_t h = 0xF00D000000000000ull | k;
            size_t sz = 0;
            uint8_t *got = shader_pack_load(a->pk, SHADER_PACK_KIND_SPV, h, 0, &sz, NULL, NULL);
            if (got) {
                make_valid_spv(expect, 32, k);
                assert(sz == sizeof expect && memcmp(got, expect, sizeof expect) == 0);
                free(got);
                hits++;
            }
        }
    }
    return NULL;
}

static void test_concurrent_rw(const char *dir) {
    char ppath[256];
    snprintf(ppath, sizeof ppath, "%s/mt.pack", dir);
    unlink(ppath);
    ShaderPack pk;
    assert(shader_pack_open(&pk, ppath, true));

    pthread_t wr[4], rd[4];
    MtArg wa[4], ra[4];
    _Atomic int done_w = 0;
    for (int i = 0; i < 4; i++) {
        wa[i] = (MtArg){&pk, i + 1, &done_w};
        ra[i] = (MtArg){&pk, i + 1, &done_w};
        assert(pthread_create(&wr[i], NULL, mt_writer, &wa[i]) == 0);
        assert(pthread_create(&rd[i], NULL, mt_reader, &ra[i]) == 0);
    }
    for (int i = 0; i < 4; i++) pthread_join(wr[i], NULL);
    for (int i = 0; i < 4; i++) pthread_join(rd[i], NULL);

    ShaderPackStats st;
    shader_pack_get_stats(&pk, &st);
    /* 30 shared keys + 4 * 30 unique keys = 150 unique SPVs; >= 90 dedup skips expected! */
    assert(st.count_spv == 150);
    assert(st.stores == 150);
    assert(st.dedup_skips == 90);
    assert(st.crc_errors == 0);
    shader_pack_close(&pk);
    unlink(ppath);
}

static void test_nondestructive_importer(const char *dir) {
    char ldir[256], ppath[256], fpath[320];
    snprintf(ldir, sizeof ldir, "%s/loose", dir);
    snprintf(ppath, sizeof ppath, "%s/imported.pack", dir);
    mkdir(ldir, 0755);
    unlink(ppath);

    /* 1. Valid SPV + valid FP16 sidecar + invalid SPV */
    uint32_t spv[32];
    make_valid_spv(spv, 32, 77);
    uint64_t spv_h = 0x123456789ABCDEF0ull;
    snprintf(fpath, sizeof fpath, "%s/%016llx.spv", ldir, (unsigned long long)spv_h);
    FILE *f = fopen(fpath, "wb"); assert(f && fwrite(spv, 1, sizeof spv, f) == sizeof spv); fclose(f);

    snprintf(fpath, sizeof fpath, "%s/%016llx.fp16.spv", ldir, (unsigned long long)spv_h);
    f = fopen(fpath, "wb"); assert(f && fwrite(spv, 1, sizeof spv, f) == sizeof spv); fclose(f);

    snprintf(fpath, sizeof fpath, "%s/0000000000000bad.spv", ldir);
    f = fopen(fpath, "wb"); assert(f && fwrite("BAD!", 1, 4, f) == 4); fclose(f);

    /* 2. Valid v6 .smeta */
    ShaderInfo si;
    make_dummy_si(&si, STAGE_FRAGMENT, 0x0Fu, 5);
    assert(mw_meta_store(ldir, 0xAABBCCDD11223344ull, 0x9988776655443322ull, STAGE_FRAGMENT, &si, spv_h, false, 3));

    /* 3. Stale zombie v3, v4, v5 .smeta files (must be skipped!) */
    for (uint32_t old_v = 3; old_v <= 5; old_v++) {
        MwMetaHdr zh;
        memset(&zh, 0, sizeof zh);
        memcpy(zh.magic, MW_META_MAGIC, 8);
        zh.version = old_v;
        zh.h1 = 0xDEADBEEF00000000ull | old_v;
        snprintf(fpath, sizeof fpath, "%s/%016llx.smeta", ldir, (unsigned long long)zh.h1);
        f = fopen(fpath, "wb"); assert(f && fwrite(&zh, 1, sizeof zh, f) == sizeof zh); fclose(f);
    }

    ShaderPackImportStats ist;
    assert(shader_pack_import_loose_dir(ldir, ppath, &ist));
    assert(ist.imported_spv == 1);
    assert(ist.imported_fp16 == 1);
    assert(ist.imported_smeta_v6 == 1);
    assert(ist.skipped_stale_smeta == 3);
    assert(ist.skipped_invalid == 1);

    /* Loose directory files MUST remain untouched (non-destructive!). */
    snprintf(fpath, sizeof fpath, "%s/%016llx.spv", ldir, (unsigned long long)spv_h);
    assert(access(fpath, R_OK) == 0);

    ShaderPack pk;
    assert(shader_pack_open(&pk, ppath, false));
    assert((pk.file_flags & SHADER_PACK_FLAG_IMPORTED_LOOSE) != 0);
    assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV, spv_h, 0));
    assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV_FP16, spv_h, 0));
    uint32_t om = 0; uint64_t sh = 0;
    assert(shader_pack_peek_smeta(&pk, 0xAABBCCDD11223344ull, 0x9988776655443322ull, STAGE_FRAGMENT, &om, &sh));
    assert(om == 0x0Fu && sh == spv_h);
    shader_pack_close(&pk);

    /* Opt-in cleanup deletes all loose shader files cleanly. */
    uint32_t removed = shader_pack_cleanup_loose_dir(ldir);
    assert(removed == 7);
    rmdir(ldir);
    unlink(ppath);
}

int main(void) {
    char tdir[128];
    snprintf(tdir, sizeof tdir, "/data/local/tmp/test_shader_pack_%d", (int)getpid());
    if (mkdir(tdir, 0755) != 0) {
        snprintf(tdir, sizeof tdir, "/tmp/test_shader_pack_%d", (int)getpid());
        mkdir(tdir, 0755);
    }
    test_crc32c_parity();
    test_roundtrip_vstrim_and_corruption(tdir);
    test_concurrent_rw(tdir);
    test_nondestructive_importer(tdir);
    rmdir(tdir);
    printf("test_shader_pack: ALL PASSED\n");
    return 0;
}
