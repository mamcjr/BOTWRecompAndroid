// Native Bionic/host regression tests for Gate 1 shader_cache.pack (runtime/nvn/vulkan/shader_pack.c):
// - Castagnoli CRC32C hardware vs scalar bit-identity
// - .spv, .fp16.spv, and .smeta v6 (including MW_PERF_VSTRIM (VS, FS) pair keys) round-trip
// - CRC32C payload bit-flip detection, tombstoning, and transparent re-store healing
// - Torn tail crash/truncation recovery on reopen
// - Multi-threaded concurrent readers (4T) + writers (4T) with write-lock deduplication
// - SPIR-V codec round trip, damaged streams refused
// - Loose cache/spirv moved into the pack (stopped half way, full storage, malformed files)
// - Compaction: what stays, readers and writers meanwhile, stopped, a crash before the new file takes the place
// Host: cc -std=gnu11 -DLARECOMP_STANDALONE_TEST -DSHADER_PACK_ZLIB -Iruntime tools/test_shader_pack.c runtime/nvn/vulkan/shader_pack.c -lz -lpthread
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
#include "nvn/vulkan/spv_codec.h"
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

/* A module with real opcodes, ids and long operands (the codec's classes all come up). */
static size_t make_code_spv(uint32_t *w, uint32_t seed) {
    static const struct { uint16_t op, wc; } shape[] = {
        {17, 2}, {14, 3}, {71, 4}, {72, 5}, {19, 2}, {21, 4}, {43, 4}, {59, 4}, {54, 5}, {248, 2}, {61, 4}, {65, 6},
        {129, 5}, {133, 5}, {12, 8}, {62, 3}, {247, 3}, {250, 4}, {248, 2}, {80, 7}, {99, 4}, {249, 2}, {253, 1}, {56, 1},
    };
    uint32_t id = 1, x = seed * 2654435761u + 1;
    size_t n = 5;
    w[0] = 0x07230203u; w[1] = 0x00010600u; w[2] = 0x000D000Bu; w[4] = 0;
    for (int r = 0; r < 12; r++)
        for (size_t k = 0; k < sizeof shape / sizeof *shape; k++) {
            uint32_t wc = shape[k].wc, op = shape[k].op;
            w[n] = wc << 16 | op;
            for (uint32_t a = 1; a < wc; a++) {
                x = x * 1664525u + 1013904223u;
                w[n + a] = (a == 2 && op >= 54) ? id++ : (x >> 28) == 0 ? x : 1 + (x >> 8) % (id + 1);  /* (now and then a literal of 32 bits) */
            }
            n += wc;
        }
    w[3] = id + 1;
    assert(vk_shader_cache_framed(w, n));
    return n;
}

static void test_spv_codec(void) {
    uint32_t w[4096], back[4096];
    uint8_t *enc = malloc(spv_codec_bound(4096));
    for (uint32_t seed = 0; seed < 200; seed++) {
        size_t n = make_code_spv(w, seed), len = spv_codec_encode(w, n, enc);
        assert(len && len <= spv_codec_bound(n) && spv_codec_decode(enc, len, back, n) && !memcmp(w, back, n * 4));
        assert(!spv_codec_decode(enc, len - 1, back, n) && !spv_codec_decode(enc, len, back, n - 1));
        for (uint32_t k = 0; k < 40; k++) {  /* (damaged: any answer but a write or read outside) */
            size_t at = 20 + (seed * 131u + k * 977u) % (len - 20);
            uint8_t old = enc[at];
            enc[at] ^= (uint8_t)(1u + k);
            spv_codec_decode(enc, len, back, n);
            enc[at] = old;
        }
    }
    w[5] = 0;  /* (an instruction of no words) */
    assert(!spv_codec_encode(w, 64, enc));
    free(enc);
}

static void loose_path(char *out, size_t cap, const char *dir, uint64_t h, const char *ext) {
    snprintf(out, cap, "%s/%016llx%s", dir, (unsigned long long)h, ext);
}
static void write_file(const char *path, const void *d, size_t n) {
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(d, 1, n, f) == n);
    fclose(f);
}

static void test_migrate_loose(const char *dir) {
    char ldir[256], ppath[256], f[320];
    snprintf(ldir, sizeof ldir, "%s/loose", dir);
    snprintf(ppath, sizeof ppath, "%s/moved.pack", dir);
    mkdir(ldir, 0755);
    unlink(ppath);
    uint32_t w[4096];
    enum { N = 700 };
    for (uint32_t i = 1; i <= N; i++) {
        loose_path(f, sizeof f, ldir, 0xAB00000000000000ull | i, ".spv");
        write_file(f, w, make_code_spv(w, i) * 4);
    }
    size_t n1 = make_code_spv(w, 1);
    loose_path(f, sizeof f, ldir, 0xAB00000000000001ull, ".fp16.spv"); write_file(f, w, n1 * 4);
    loose_path(f, sizeof f, ldir, 0xBAD0000000000001ull, ".spv"); write_file(f, "BAD!", 4);
    loose_path(f, sizeof f, ldir, 0xBAD0000000000002ull, ".spv.7f00aa"); write_file(f, "half", 4);
    ShaderInfo si;
    make_dummy_si(&si, STAGE_FRAGMENT, 0x0Fu, 5);
    assert(mw_meta_store(ldir, 0xAABBCCDD11223344ull, 0x9988776655443322ull, STAGE_FRAGMENT, &si, 1, false, 3));

    ShaderPack pk;
    ShaderPackMigrateStats st;
    assert(shader_pack_open(&pk, ppath, true));
    shader_pack_set_tag(&pk, 7);

    /* Stopped before the first file, and a storage without room: nothing is lost, only the rubbish may go. */
    _Atomic int stop = 1;
    assert(!shader_pack_migrate_loose_dir(&pk, ldir, &stop, &st) && st.moved == 0 && st.dropped == 0 && st.left == N + 4);
    uint64_t reserve = pk.reserve_bytes;
    pk.reserve_bytes = UINT64_MAX / 2;
    assert(!shader_pack_migrate_loose_dir(&pk, ldir, NULL, &st) && st.moved == 0 && st.dropped == 2 && st.left == N + 2);
    loose_path(f, sizeof f, ldir, 0xAB00000000000001ull, ".spv");
    assert(access(f, R_OK) == 0);
    pk.reserve_bytes = reserve;

    /* One that the pack has already, then all of them; a file of somebody else keeps the folder. */
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, 0xAB00000000000001ull, 0, (uint32_t)n1, 0, w, n1 * 4, false));
    snprintf(f, sizeof f, "%s/notes.txt", ldir);
    write_file(f, "mine", 4);
    /* One that can't be read now stays where it is, and goes another time. */
    char nr[320];
    uint32_t left = geteuid() != 0;  /* (root reads it all the same) */
    loose_path(nr, sizeof nr, ldir, 0xAB00000000000002ull, ".spv");
    assert(chmod(nr, 0) == 0);
    assert(shader_pack_migrate_loose_dir(&pk, ldir, NULL, &st) == !left);
    assert(st.moved == N + 1 - left && st.dropped == 1 && st.left == left && st.bytes_freed > 0);
    if (left) {
        assert(access(nr, F_OK) == 0 && !shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0xAB00000000000002ull, 0));
        assert(chmod(nr, 0644) == 0 && shader_pack_migrate_loose_dir(&pk, ldir, NULL, &st) && st.moved == 1 && st.left == 0);
    }
    assert(access(f, R_OK) == 0 && unlink(f) == 0);
    loose_path(f, sizeof f, ldir, 0xAB00000000000001ull, ".spv");
    assert(access(f, R_OK) != 0);
    assert(shader_pack_migrate_loose_dir(&pk, ldir, NULL, &st) && access(ldir, R_OK) != 0);  /* (empty: the folder goes too) */
    assert(shader_pack_migrate_loose_dir(&pk, ldir, NULL, &st));                                /* (no folder: nothing to do) */

    shader_pack_close(&pk);
    assert(shader_pack_open(&pk, ppath, false));
    assert(!shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0xBAD0000000000001ull, 0));
    uint64_t raw = 0;
    for (uint32_t i = 1; i <= N; i++) {
        size_t n = make_code_spv(w, i), sz = 0;
        uint8_t *got = shader_pack_load(&pk, SHADER_PACK_KIND_SPV, 0xAB00000000000000ull | i, 0, &sz, NULL, NULL);
        assert(got && sz == n * 4 && !memcmp(got, w, sz));
        free(got);
        raw += sz;
    }
#ifdef SHADER_PACK_ZLIB
    assert(pk.write_end * 2 < raw);
#endif
    shader_pack_close(&pk);
    unlink(ppath);
}

static void put_program(ShaderPack *pk, uint32_t tag, uint32_t i) {  /* (one metadata record and the SPIR-V it names) */
    uint32_t w[4096];
    uint64_t h = (uint64_t)tag << 32 | i;
    size_t n = make_code_spv(w, i * 31u + tag);
    shader_pack_set_tag(pk, tag);
    assert(shader_pack_store(pk, SHADER_PACK_KIND_SPV, 0, h, 0, (uint32_t)n, 0, w, n * 4, false));
    ShaderInfo si;
    make_dummy_si(&si, STAGE_VERTEX, i, i);
    uint8_t m[sizeof(MwMetaHdr) + 64 * sizeof(MwMetaTex)];
    size_t mn = mw_meta_encode(h ^ 0xFFull << 56, 5, STAGE_VERTEX, &si, h, false, 0, m, sizeof m);
    assert(mn && shader_pack_store(pk, SHADER_PACK_KIND_SMETA_V6, STAGE_VERTEX, h ^ 0xFFull << 56, 5, i, h, m, mn, false));
}
static bool has_program(ShaderPack *pk, uint32_t tag, uint32_t i) {
    uint32_t w[4096], om = 0;
    uint64_t h = (uint64_t)tag << 32 | i, sh = 0;
    size_t n = make_code_spv(w, i * 31u + tag), sz = 0;
    uint8_t *got = shader_pack_load(pk, SHADER_PACK_KIND_SPV, h, 0, &sz, NULL, NULL);
    bool ok = got && sz == n * 4 && !memcmp(got, w, sz) &&
              shader_pack_peek_smeta(pk, h ^ 0xFFull << 56, 5, STAGE_VERTEX, &om, &sh) && om == i && sh == h;
    free(got);
    return ok;
}

typedef struct {
    ShaderPack *pk;
    _Atomic int stop, bad;
    _Atomic uint32_t next;
} Traffic;
static void *traffic_reader(void *arg) {
    Traffic *t = arg;
    for (uint32_t i = 1; !atomic_load(&t->stop); i = i % 200 + 1)
        if (!has_program(t->pk, 3, i)) atomic_store(&t->bad, 1);
    return NULL;
}
static void *traffic_writer(void *arg) {
    Traffic *t = arg;
    while (!atomic_load(&t->stop) && atomic_load(&t->next) < 1500) put_program(t->pk, 3, atomic_fetch_add(&t->next, 1));
    return NULL;
}

static void test_compaction(const char *dir) {
    char ppath[256], tmp[300];
    snprintf(ppath, sizeof ppath, "%s/gc.pack", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp.gc", ppath);
    unlink(ppath);
    ShaderPack pk;
    ShaderPackCompactStats st;
    assert(shader_pack_open(&pk, ppath, true));
    for (uint32_t tag = 1; tag <= 3; tag++)
        for (uint32_t i = 1; i <= 200; i++) put_program(&pk, tag, i);
    uint32_t w[4096];
    size_t n = make_code_spv(w, 9);
    shader_pack_set_tag(&pk, 1);  /* two of the runtime's own, without metadata: one is asked for later, one never */
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, 0x51ull, 0, (uint32_t)n, 0, w, n * 4, false));
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, 0x52ull, 0, (uint32_t)n, 0, w, n * 4, false));
    /* A live program naming SPIR-V an old configuration stored. */
    ShaderInfo si;
    make_dummy_si(&si, STAGE_VERTEX, 1, 1);
    uint8_t m[sizeof(MwMetaHdr) + 64 * sizeof(MwMetaTex)];
    uint64_t shared = 1ull << 32 | 77;
    size_t mn = mw_meta_encode(0x777ull, 5, STAGE_VERTEX, &si, shared, false, 0, m, sizeof m);
    shader_pack_set_tag(&pk, 3);
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SMETA_V6, STAGE_VERTEX, 0x777ull, 5, 1, shared, m, mn, false));
    assert(shader_pack_count_smeta_tag(&pk, 3) == 201 && shader_pack_count_smeta_tag(&pk, 1) == 200);
    shader_pack_close(&pk);
    assert(shader_pack_open(&pk, ppath, false) && pk.opened_via_footer);  /* (tags come back from the footer) */
    assert(shader_pack_count_smeta_tag(&pk, 3) == 201);
    shader_pack_set_tag(&pk, 3);
    assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0x51ull, 0));

    const uint32_t live[2] = {3, 2};
    uint64_t before = pk.write_end;
    _Atomic int stop = 1;
    assert(!shader_pack_compact(&pk, live, 2, 0, &stop, &st) && access(tmp, F_OK) != 0 && pk.write_end == before);  /* stopped */
    assert(shader_pack_compact(&pk, live, 2, before, NULL, &st) && !st.rewritten && pk.write_end == before);       /* no gain */

    Traffic t = {.pk = &pk, .next = 1000};
    pthread_t th[4];
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, i ? traffic_reader : traffic_writer, &t);
    assert(shader_pack_compact(&pk, live, 2, 0, NULL, &st) && st.rewritten && st.dropped >= 399);
    atomic_store(&t.stop, 1);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    assert(!atomic_load(&t.bad));

    for (int round = 0; round < 3; round++) {
        for (uint32_t i = 1; i <= 200; i++) {
            assert(has_program(&pk, 3, i) && has_program(&pk, 2, i));
            assert(!shader_pack_has(&pk, SHADER_PACK_KIND_SMETA_V6, (1ull << 32 | i) ^ 0xFFull << 56, 5));
            assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 1ull << 32 | i, 0) == (i == 77));
        }
        for (uint32_t i = 1000; i < atomic_load(&t.next); i++) assert(has_program(&pk, 3, i));
        assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0x51ull, 0) && !shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0x52ull, 0));
        if (round == 0) {  /* the new file by its footer */
            shader_pack_close(&pk);
            assert(shader_pack_open(&pk, ppath, false) && pk.opened_via_footer);
        } else if (round == 1) {  /* and record by record: a crash with a store after the footer, and one in a compaction */
            put_program(&pk, 3, 5000);
            int fd = pk.fd;
            pk.fd = -1;
            shader_pack_close(&pk);
            close(fd);
            write_file(tmp, "half a pack", 11);
            assert(shader_pack_open(&pk, ppath, false) && !pk.opened_via_footer && access(tmp, F_OK) != 0);
            assert(has_program(&pk, 3, 5000) && shader_pack_count_smeta_tag(&pk, 2) == 200);
        }
    }
    shader_pack_close(&pk);

    /* The next configuration: 3 is the one before now, 2 goes; the runtime's own shader took 3's tag when it was used. */
    assert(shader_pack_open(&pk, ppath, false));
    const uint32_t live2[2] = {4, 3};
    assert(shader_pack_compact(&pk, live2, 2, 0, NULL, &st) && st.rewritten);
    assert(has_program(&pk, 3, 1) && !has_program(&pk, 2, 1) && shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0x51ull, 0));
    shader_pack_close(&pk);

    /* Asked for in 4's session, then compacted for 5 before 5 asks for it: 4's now, it stays. */
    assert(shader_pack_open(&pk, ppath, false));
    shader_pack_set_tag(&pk, 4);
    assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0x51ull, 0));
    shader_pack_close(&pk);
    assert(shader_pack_open(&pk, ppath, false) && pk.opened_via_footer);
    const uint32_t live3[2] = {5, 4};
    assert(shader_pack_compact(&pk, live3, 2, 0, NULL, &st) && st.rewritten && st.kept == 1);
    assert(shader_pack_has(&pk, SHADER_PACK_KIND_SPV, 0x51ull, 0) && !has_program(&pk, 3, 1));
    shader_pack_close(&pk);
    unlink(ppath);
}

static void test_old_version_and_full_storage(const char *dir) {
    char ppath[256];
    snprintf(ppath, sizeof ppath, "%s/v1.pack", dir);
    ShaderPack pk;
    ShaderPackFileHdr fh = {.version = 1};
    memcpy(fh.magic, SHADER_PACK_FILE_MAGIC, 8);
    fh.header_crc = vk_pack_crc32c(&fh, offsetof(ShaderPackFileHdr, header_crc));
    uint8_t old[4096] = {0};
    memcpy(old, &fh, sizeof fh);
    write_file(ppath, old, sizeof old);
    assert(shader_pack_open(&pk, ppath, true) && pk.count == 0 && pk.write_end == sizeof fh);  /* (starts again, the old one's room is free) */
    uint32_t w[4096];
    size_t n = make_code_spv(w, 3);
    pk.reserve_bytes = UINT64_MAX / 2;
    assert(!shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, 9, 0, (uint32_t)n, 0, w, n * 4, false) && pk.write_end == sizeof fh);
    pk.reserve_bytes = 0;
    assert(shader_pack_store(&pk, SHADER_PACK_KIND_SPV, 0, 9, 0, (uint32_t)n, 0, w, n * 4, false));
    assert(shader_pack_free_bytes(&pk) != UINT64_MAX);
    const uint32_t a[3] = {1, 2, 3}, b[3] = {1, 2, 4};
    uint32_t ta = shader_pack_make_tag("abc", a, 3);
    assert(ta && ta == shader_pack_make_tag("abc", a, 3) && ta != shader_pack_make_tag("abc", b, 3) && ta != shader_pack_make_tag("abd", a, 3));
    shader_pack_close(&pk);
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
    test_spv_codec();
    test_migrate_loose(tdir);
    test_compaction(tdir);
    test_old_version_and_full_storage(tdir);
    rmdir(tdir);
    printf("test_shader_pack: ALL PASSED\n");
    return 0;
}
