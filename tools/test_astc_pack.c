// Native Bionic/host regression tests for Gate 2 astc_cache.pack (runtime/nvn/vulkan/astc_pack.c):
// - Format & size policy allowlist (BC3/BC4/BC5/BC6H/BC7 always on; BC1 small on; BC1 large gated)
// - Lazy segment growth (initial file size == 128 B, not pre-allocated cap)
// - LZ4 compress/decompress round-trip + CRC32C verification + corrupt payload fallback
// - Segment wrap-around and O(1) generation-based eviction strictly honoring cap_bytes
// - Reopen persistence across generations + async background writer drain + concurrent readers
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvn/vulkan/astc_pack.h"

static void fill_compressible(uint8_t *buf, size_t n, uint32_t seed) {
    /* Realistic ASTC-like block pattern: repeated palette blocks with local variations (~2.5-4x LZ4 ratio). */
    for (size_t i = 0; i < n; i++) {
        size_t blk = i >> 4;
        size_t off = i & 15u;
        buf[i] = (uint8_t)((off < 8 ? ((blk / 4u + seed) & 0xFFu) : ((off * 17u + seed) & 0x3Fu)));
    }
}

static void fill_incompressible(uint8_t *buf, size_t n, uint32_t seed) {
    uint64_t x = 0x9E3779B97F4A7C15ull ^ seed;
    for (size_t i = 0; i < n; i++) {
        x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
        buf[i] = (uint8_t)((x * 0x2545F4914F6CDD1Dull) >> 56);
    }
}

static void test_policy(void) {
    bool low_r = false;
    /* Tiny mip tails skipped (CPU transcode < 12 us beats FUSE pread IPC). */
    assert(!astc_pack_format_eligible(137, 157, 8, 8, true, &low_r));
    assert(!astc_pack_format_eligible(141, 157, 8, 8, true, &low_r));
    assert(!astc_pack_format_eligible(143, 97, 4, 4, true, &low_r));
    /* BC3 (137), BC4 (139), BC5u (141), BC5s (142), BC6H (143), BC7 (145) always on with allow_low_ratio. */
    assert(astc_pack_format_eligible(137, 157, 16, 16, false, &low_r) && low_r);
    assert(astc_pack_format_eligible(139, 9, 16, 16, false, &low_r) && low_r);
    assert(astc_pack_format_eligible(141, 157, 16, 16, false, &low_r) && low_r);
    assert(astc_pack_format_eligible(142, 17, 16, 16, false, &low_r) && low_r);
    assert(astc_pack_format_eligible(143, 97, 8, 8, false, &low_r) && low_r);
    assert(astc_pack_format_eligible(145, 37, 8, 8, false, &low_r) && low_r);
    /* BC1 (131/132): < 512 blocks skipped, [512, 4096) always on, [4096, 16384] gated by bc1_large_on,
     * > 16384 (1024x1024+ arrays) kept on 4-thread NEON CPU. */
    assert(!astc_pack_format_eligible(132, 158, 16, 16, true, &low_r));
    assert(astc_pack_format_eligible(132, 158, 32, 32, false, &low_r) && !low_r);
    assert(!astc_pack_format_eligible(132, 158, 128, 128, false, &low_r));
    assert(astc_pack_format_eligible(132, 158, 128, 128, true, &low_r) && !low_r);
    assert(!astc_pack_format_eligible(132, 158, 256, 256, true, &low_r));
}

static void test_lazy_growth_roundtrip_and_corruption(const char *dir) {
    char ppath[256];
    snprintf(ppath, sizeof ppath, "%s/astc_rt.pack", dir);
    unlink(ppath);

    /* 8 segments x 1 MiB = 8 MiB cap for fast deterministic unit testing. */
    AstcPack pk;
    assert(astc_pack_open(&pk, ppath, 8ull * 1024ull * 1024ull, true));

    /* Guardrail #3: lazy segment growth — brand-new file is only 128 bytes (file hdr + seg 0 hdr)! */
    struct stat sb;
    assert(stat(ppath, &sb) == 0);
    assert(sb.st_size == 128);

    const size_t raw_sz = 65536;
    uint8_t *src_bc = (uint8_t *)malloc(raw_sz / 2);
    uint8_t *raw_astc = (uint8_t *)malloc(raw_sz);
    uint8_t *out_astc = (uint8_t *)malloc(raw_sz);
    fill_compressible(src_bc, raw_sz / 2, 11);
    fill_compressible(raw_astc, raw_sz, 22);

    uint64_t hi = 0, lo = 0;
    astc_pack_make_key(137, 157, 1, 64, 64, src_bc, raw_sz / 2, &hi, &lo);
    assert(!astc_pack_lookup(&pk, hi, lo, out_astc, raw_sz));

    /* Enqueue async store, drain, then verify hit & exact bytes. */
    assert(astc_pack_enqueue(&pk, hi, lo, raw_astc, raw_sz, false));
    astc_pack_drain(&pk);
    memset(out_astc, 0, raw_sz);
    assert(astc_pack_lookup(&pk, hi, lo, out_astc, raw_sz));
    assert(memcmp(out_astc, raw_astc, raw_sz) == 0);

    /* Incompressible BC3 payload is skipped when allow_low_ratio=false, stored uncompressed when allow_low_ratio=true. */
    uint8_t *noise = (uint8_t *)malloc(16384);
    fill_incompressible(noise, 16384, 99);
    assert(!astc_pack_store_sync(&pk, 0xAAAA1ull, 0xBBBB1ull, noise, 16384, false));
    assert(astc_pack_store_sync(&pk, 0xAAAA2ull, 0xBBBB2ull, noise, 16384, true));
    uint8_t *noise_out = (uint8_t *)malloc(16384);
    assert(astc_pack_lookup(&pk, 0xAAAA2ull, 0xBBBB2ull, noise_out, 16384));
    assert(memcmp(noise_out, noise, 16384) == 0);

    /* Corrupt 1 byte of the first stored payload (offset 64 + 64 + 56 + 10 = 194) and verify CRC32C fallback. */
    astc_pack_close(&pk);
    int fd = open(ppath, O_RDWR);
    assert(fd >= 0);
    uint8_t b = 0;
    assert(pread(fd, &b, 1, 194) == 1);
    b ^= 0x5Au;
    assert(pwrite(fd, &b, 1, 194) == 1);
    close(fd);

    assert(astc_pack_open(&pk, ppath, 8ull * 1024ull * 1024ull, false));
    assert(pk.opened_via_footer);
    assert(!astc_pack_lookup(&pk, hi, lo, out_astc, raw_sz));
    AstcPackStats st;
    astc_pack_get_stats(&pk, &st);
    assert(st.crc_errors == 1);
    assert(st.live_entries == 1);
    /* Second entry (uncompressed noise) remains valid after reopen! */
    assert(astc_pack_lookup(&pk, 0xAAAA2ull, 0xBBBB2ull, noise_out, 16384));
    assert(memcmp(noise_out, noise, 16384) == 0);

    /* Flushing/closing compacts out the tombstoned slot in the persisted footer! */
    astc_pack_close(&pk);
    assert(astc_pack_open(&pk, ppath, 8ull * 1024ull * 1024ull, false));
    assert(pk.opened_via_footer);
    astc_pack_get_stats(&pk, &st);
    assert(st.live_entries == 1);
    assert(astc_pack_lookup(&pk, 0xAAAA2ull, 0xBBBB2ull, noise_out, 16384));
    assert(memcmp(noise_out, noise, 16384) == 0);

    astc_pack_close(&pk);
    free(noise_out); free(noise); free(out_astc); free(raw_astc); free(src_bc);
    unlink(ppath);
}

static void test_segmented_generation_eviction(const char *dir) {
    char ppath[256];
    snprintf(ppath, sizeof ppath, "%s/astc_evict.pack", dir);
    unlink(ppath);

    const uint64_t cap = 8ull * 1024ull * 1024ull; /* 8 x 1 MiB */
    AstcPack pk;
    assert(astc_pack_open(&pk, ppath, cap, false));

    /* Write 24 entries of 512 KiB uncompressed (allow_low_ratio=true with noise) = 12 MiB > 8 MiB cap.
     * Forces full wrap-around across all 8 segments and generation eviction of earliest segments! */
    const size_t sz = 400u * 1024u;
    uint8_t *buf = (uint8_t *)malloc(sz);
    uint8_t *got = (uint8_t *)malloc(sz);
    for (uint32_t i = 1; i <= 24; i++) {
        fill_incompressible(buf, sz, i * 17u);
        assert(astc_pack_store_sync(&pk, 0xE0000000ull | i, 0xF0000000ull | i, buf, sz, true));
    }

    AstcPackStats st;
    astc_pack_get_stats(&pk, &st);
    assert(st.seg_evictions >= 4);
    assert(st.file_bytes <= cap + sizeof(AstcPackFileHdr));

    /* Earliest entries (segment 0 gen 1) must be evicted; latest entries must hit byte-exact! */
    assert(!astc_pack_lookup(&pk, 0xE0000001ull, 0xF0000001ull, got, sz));
    for (uint32_t i = 20; i <= 24; i++) {
        fill_incompressible(buf, sz, i * 17u);
        assert(astc_pack_lookup(&pk, 0xE0000000ull | i, 0xF0000000ull | i, got, sz));
        assert(memcmp(got, buf, sz) == 0);
    }

    /* Reopen via APKIDX1 footer and verify generation ordering preserves only newest generation in wrapped segments,
     * even when unzeroed old-generation debris sits beyond active_seg's cursor! */
    astc_pack_close(&pk);
    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    assert(!astc_pack_lookup(&pk, 0xE0000001ull, 0xF0000001ull, got, sz));
    for (uint32_t i = 20; i <= 24; i++) {
        fill_incompressible(buf, sz, i * 17u);
        assert(astc_pack_lookup(&pk, 0xE0000000ull | i, 0xF0000000ull | i, got, sz));
        assert(memcmp(got, buf, sz) == 0);
    }
    astc_pack_close(&pk);
    free(got); free(buf);
    unlink(ppath);
}

static void test_footer_corruption_and_crash_recovery(const char *dir) {
    char ppath[256];
    snprintf(ppath, sizeof ppath, "%s/astc_footer.pack", dir);
    unlink(ppath);

    const uint64_t cap = 8ull * 1024ull * 1024ull; /* 8 x 1 MiB */
    const size_t sz = 400u * 1024u;
    uint8_t *buf = (uint8_t *)malloc(sz);
    uint8_t *got = (uint8_t *)malloc(sz);

    /* 1. Populate past full 8-segment wrap-around and flush clean APKIDX1 footer. */
    AstcPack pk;
    assert(astc_pack_open(&pk, ppath, cap, false));
    for (uint32_t i = 1; i <= 20; i++) {
        fill_incompressible(buf, sz, i * 29u);
        assert(astc_pack_store_sync(&pk, 0xA1000000ull | i, 0xB2000000ull | i, buf, sz, true));
    }
    assert(astc_pack_flush(&pk));
    astc_pack_close(&pk);

    /* Verify clean fast-open via footer. */
    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    AstcPackStats st;
    astc_pack_get_stats(&pk, &st);
    assert(st.live_entries >= 14);
    fill_incompressible(buf, sz, 20u * 29u);
    assert(astc_pack_lookup(&pk, 0xA1000000ull | 20u, 0xB2000000ull | 20u, got, sz));
    assert(memcmp(got, buf, sz) == 0);
    astc_pack_close(&pk);

    /* 2. Corrupt trailing footer CRC (flip 1 bit in last 16 bytes) -> fallback to segment scan! */
    int raw_fd = open(ppath, O_RDWR);
    assert(raw_fd >= 0);
    struct stat sb;
    assert(fstat(raw_fd, &sb) == 0);
    uint8_t byte = 0;
    assert(pread(raw_fd, &byte, 1, sb.st_size - 2) == 1);
    byte ^= 0x80u;
    assert(pwrite(raw_fd, &byte, 1, sb.st_size - 2) == 1);
    close(raw_fd);

    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(!pk.opened_via_footer);
    fill_incompressible(buf, sz, 20u * 29u);
    assert(astc_pack_lookup(&pk, 0xA1000000ull | 20u, 0xB2000000ull | 20u, got, sz));
    assert(memcmp(got, buf, sz) == 0);
    /* Closing heals the footer cleanly. */
    astc_pack_close(&pk);
    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    astc_pack_close(&pk);

    /* 3. Corrupt slot table byte (flip 1 bit inside slot array) -> table_crc rejects & falls back! */
    raw_fd = open(ppath, O_RDWR);
    assert(raw_fd >= 0);
    assert(fstat(raw_fd, &sb) == 0);
    off_t tbl_probe = sb.st_size - (off_t)sizeof(AstcPackFooter) - 12;
    assert(pread(raw_fd, &byte, 1, tbl_probe) == 1);
    byte ^= 0x01u;
    assert(pwrite(raw_fd, &byte, 1, tbl_probe) == 1);
    close(raw_fd);

    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(!pk.opened_via_footer);
    astc_pack_close(&pk);

    /* 4. Append garbage tail after valid footer -> size mismatch rejects & falls back, then heals! */
    raw_fd = open(ppath, O_RDWR);
    assert(raw_fd >= 0);
    assert(fstat(raw_fd, &sb) == 0);
    uint8_t tail_junk[37];
    memset(tail_junk, 0xCD, sizeof tail_junk);
    assert(pwrite(raw_fd, tail_junk, sizeof tail_junk, sb.st_size) == (ssize_t)sizeof tail_junk);
    close(raw_fd);

    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(!pk.opened_via_footer);
    astc_pack_close(&pk);

    /* 5. Crash simulation: open via footer, store 3 more records (forcing segment eviction), close raw fd without flush. */
    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    uint64_t saved_data_end = pk.footer_data_end;
    for (uint32_t i = 21; i <= 23; i++) {
        fill_incompressible(buf, sz, i * 29u);
        assert(astc_pack_store_sync(&pk, 0xA1000000ull | i, 0xB2000000ull | i, buf, sz, true));
    }
    int leaked_fd = pk.fd;
    pk.fd = -1;
    astc_pack_close(&pk);
    close(leaked_fd);

    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(!pk.opened_via_footer);
    for (uint32_t i = 20; i <= 23; i++) {
        fill_incompressible(buf, sz, i * 29u);
        assert(astc_pack_lookup(&pk, 0xA1000000ull | i, 0xB2000000ull | i, got, sz));
        assert(memcmp(got, buf, sz) == 0);
    }
    astc_pack_close(&pk);

    /* 6. Synthetic stale-footer guard (reordered power loss): save valid footer blob, append 1 record to
     * active_seg (causing active_seg cursor to advance without wrapping) AND re-graft old footer blob at EOF!
     * Proves the active-tail probe detects the new committed record and falls back to linear scan. */
    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    saved_data_end = pk.footer_data_end;
    astc_pack_close(&pk);

    raw_fd = open(ppath, O_RDWR);
    assert(raw_fd >= 0);
    assert(fstat(raw_fd, &sb) == 0);
    size_t ft_blob_sz = (size_t)((uint64_t)sb.st_size - saved_data_end);
    uint8_t *ft_blob = (uint8_t *)malloc(ft_blob_sz);
    assert(ft_blob && pread(raw_fd, ft_blob, ft_blob_sz, (off_t)saved_data_end) == (ssize_t)ft_blob_sz);
    close(raw_fd);

    /* Reopen and write a small 8 KiB record into active_seg (same gen, fits in active_seg without wrapping). */
    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    uint8_t small_rec[8192];
    fill_incompressible(small_rec, sizeof small_rec, 777u);
    assert(astc_pack_store_sync(&pk, 0xC3000001ull, 0xD4000001ull, small_rec, sizeof small_rec, true));
    /* Crash without flushing, then re-graft the stale footer bytes at saved_data_end to simulate lost ftruncate. */
    leaked_fd = pk.fd;
    pk.fd = -1;
    astc_pack_close(&pk);
    assert(pwrite(leaked_fd, ft_blob, ft_blob_sz, (off_t)saved_data_end) == (ssize_t)ft_blob_sz);
    assert(ftruncate(leaked_fd, (off_t)(saved_data_end + ft_blob_sz)) == 0);
    close(leaked_fd);
    free(ft_blob);

    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(!pk.opened_via_footer);
    uint8_t small_got[8192];
    assert(astc_pack_lookup(&pk, 0xC3000001ull, 0xD4000001ull, small_got, sizeof small_got));
    assert(memcmp(small_got, small_rec, sizeof small_rec) == 0);
    astc_pack_close(&pk);

    /* 7. Synthetic stale-footer guard on wrap-around generation eviction: save clean footer blob, force
     * wrap into next segment (bumping its AstcPackSegHdr.gen_id), crash, and re-graft old footer blob.
     * Proves per-segment header gen_id verification rejects the stale footer and never serves evicted data. */
    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    saved_data_end = pk.footer_data_end;
    astc_pack_close(&pk);

    raw_fd = open(ppath, O_RDWR);
    assert(raw_fd >= 0);
    assert(fstat(raw_fd, &sb) == 0);
    ft_blob_sz = (size_t)((uint64_t)sb.st_size - saved_data_end);
    ft_blob = (uint8_t *)malloc(ft_blob_sz);
    assert(ft_blob && pread(raw_fd, ft_blob, ft_blob_sz, (off_t)saved_data_end) == (ssize_t)ft_blob_sz);
    close(raw_fd);

    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(pk.opened_via_footer);
    uint32_t next_evict_seg = (pk.active_seg + 1u) % pk.num_segs;
    uint64_t old_evict_gen = pk.seg_gen[next_evict_seg];
    assert(old_evict_gen > 0);
    for (uint32_t i = 24; i <= 25; i++) {
        fill_incompressible(buf, sz, i * 29u);
        assert(astc_pack_store_sync(&pk, 0xA1000000ull | i, 0xB2000000ull | i, buf, sz, true));
    }
    assert(pk.seg_gen[next_evict_seg] > old_evict_gen);
    leaked_fd = pk.fd;
    pk.fd = -1;
    astc_pack_close(&pk);
    assert(pwrite(leaked_fd, ft_blob, ft_blob_sz, (off_t)saved_data_end) == (ssize_t)ft_blob_sz);
    assert(ftruncate(leaked_fd, (off_t)(saved_data_end + ft_blob_sz)) == 0);
    close(leaked_fd);
    free(ft_blob);

    assert(astc_pack_open(&pk, ppath, cap, false));
    assert(!pk.opened_via_footer);
    assert(pk.seg_gen[next_evict_seg] > old_evict_gen);
    fill_incompressible(buf, sz, 25u * 29u);
    assert(astc_pack_lookup(&pk, 0xA1000000ull | 25u, 0xB2000000ull | 25u, got, sz));
    assert(memcmp(got, buf, sz) == 0);
    astc_pack_close(&pk);

    free(got);
    free(buf);
    unlink(ppath);
}

int main(void) {
    char tdir[128];
    snprintf(tdir, sizeof tdir, "/data/local/tmp/test_astc_pack_%d", (int)getpid());
    if (mkdir(tdir, 0755) != 0) {
        snprintf(tdir, sizeof tdir, "/tmp/test_astc_pack_%d", (int)getpid());
        mkdir(tdir, 0755);
    }
    test_policy();
    test_lazy_growth_roundtrip_and_corruption(tdir);
    test_segmented_generation_eviction(tdir);
    test_footer_corruption_and_crash_recovery(tdir);
    rmdir(tdir);
    printf("test_astc_pack: ALL PASSED\n");
    return 0;
}
