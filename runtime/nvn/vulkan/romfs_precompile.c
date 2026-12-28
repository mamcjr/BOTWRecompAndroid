// Stage S13 Gate 3: Multi-core startup RomFS shader precompiler & batched flat-RSS PipeKey prewarmer.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__) || defined(__ANDROID__)
#include <sched.h>
#include <sys/resource.h>
#endif

#include "../../botw_formats.h"
#include "../maxwell/shader.h"
#include "pack_crc32c.h"
#include "romfs_precompile.h"

#if defined(__ANDROID__) && !defined(LARECOMP_STANDALONE_TEST)
#include <SDL3/SDL.h>
#include "../../mods.h"
#include "../../paths.h"
#include "../../romfs_build.h"
#include "../../rt.h"
#include "../../settings.h"
#include "pipe_manifest.h"
#include "shader_meta_cache.h"
#include "shader_pack.h"
#include "shaders.h"
#include "vk.h"
#if defined(__has_include)
#if __has_include("benchmark_commit.h")
#include "benchmark_commit.h"
#endif
#endif
#ifndef MW_PREPARE_ID
#define MW_PREPARE_ID "unknown"
#endif
#define PC_LOG(...) LOG(__VA_ARGS__)
#define PC_RUNTIME 1
#else
#define PC_LOG(...) ((void)0)
#define PC_RUNTIME 0
#endif

/* [prepare-id begin] Which shaders the game's files have (benchmark_commit.cmake hashes it, MW_PREPARE_ID): after a change
 * here the players' files are looked through again, and what is new is prepared. */
static inline uint16_t rd_le16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}
static inline uint32_t rd_le32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
static inline int32_t rd_le32s(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, 4);
    return v;
}
static inline uint64_t rd_le64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static uint64_t pc_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void pc_hash128(const void *data, size_t len, uint32_t tag1, uint32_t tag2,
                       uint64_t *out_h1, uint64_t *out_h2) {
    uint32_t c1 = vk_pack_crc32c_update(0xA5A55A5Au ^ tag1, data, len);
    const uint8_t *b = (const uint8_t *)data;
    uint64_t a = 0xcbf29ce484222325ull ^ ((uint64_t)tag1 << 32) ^ (uint64_t)len;
    uint64_t c = 0x9E3779B97F4A7C15ull ^ ((uint64_t)tag2 << 32) ^ (uint64_t)c1;
    size_t n = len;
    for (; n >= 8; n -= 8, b += 8) {
        uint64_t w;
        memcpy(&w, b, 8);
        a = (a ^ w) * 0x9E3779B97F4A7C15ull;
        a ^= a >> 29;
        c = (c + w) * 0xBF58476D1CE4E5B9ull;
        c ^= c >> 31;
    }
    for (; n; n--, b++) {
        a = (a ^ *b) * 0x100000001B3ull;
        c = (c ^ ((uint64_t)(*b) * 0x9E3779B9ull)) * 0x94D049BB133111EBull;
    }
    a ^= ((uint64_t)c1 << 17) ^ (a >> 33);
    c ^= ((uint64_t)tag2 << 21) ^ (c >> 29);
    *out_h1 = a ? a : 1ull;
    *out_h2 = c ? c : 1ull;
}

/* ================================================================== RomfsPairSet */

void romfs_pair_set_init(RomfsPairSet *s) {
    if (s) memset(s, 0, sizeof *s);
}

void romfs_pair_set_free(RomfsPairSet *s) {
    if (!s) return;
    for (uint32_t i = 0; i < s->nblobs; i++) free(s->blobs[i].code);
    free(s->blobs);
    free(s->blob_kh1);
    free(s->blob_slot);
    free(s->pairs);
    free(s->pair_kh1);
    free(s->pair_slot);
    memset(s, 0, sizeof *s);
}

static bool blob_idx_grow(RomfsPairSet *s, size_t min_cap) {
    size_t nc = s->blob_idx_cap ? s->blob_idx_cap * 2 : 2048u;
    while (nc < min_cap) nc *= 2;
    uint64_t *nh = (uint64_t *)calloc(nc, sizeof *nh);
    uint32_t *ns = (uint32_t *)calloc(nc, sizeof *ns);
    if (!nh || !ns) { free(nh); free(ns); return false; }
    size_t mask = nc - 1;
    for (uint32_t i = 0; i < s->nblobs; i++) {
        size_t pos = (size_t)(s->blobs[i].h1 & mask);
        while (ns[pos]) pos = (pos + 1) & mask;
        nh[pos] = s->blobs[i].h1;
        ns[pos] = i + 1u;
    }
    free(s->blob_kh1);
    free(s->blob_slot);
    s->blob_kh1 = nh;
    s->blob_slot = ns;
    s->blob_idx_cap = nc;
    return true;
}

static bool pair_idx_grow(RomfsPairSet *s, size_t min_cap) {
    size_t nc = s->pair_idx_cap ? s->pair_idx_cap * 2 : 4096u;
    while (nc < min_cap) nc *= 2;
    uint64_t *nh = (uint64_t *)calloc(nc, sizeof *nh);
    uint32_t *ns = (uint32_t *)calloc(nc, sizeof *ns);
    if (!nh || !ns) { free(nh); free(ns); return false; }
    size_t mask = nc - 1;
    for (uint32_t i = 0; i < s->npairs; i++) {
        size_t pos = (size_t)(s->pairs[i].pair_h1 & mask);
        while (ns[pos]) pos = (pos + 1) & mask;
        nh[pos] = s->pairs[i].pair_h1;
        ns[pos] = i + 1u;
    }
    free(s->pair_kh1);
    free(s->pair_slot);
    s->pair_kh1 = nh;
    s->pair_slot = ns;
    s->pair_idx_cap = nc;
    return true;
}

static int romfs_intern_blob(RomfsPairSet *s, const uint8_t *code, uint32_t size,
                             uint32_t const_off, uint32_t const_sz, uint8_t stage) {
    if (!s || !code || size < 0x88u) return -1;
    uint32_t cmax = (const_off > 0x80u && const_off <= size) ? const_off : size;
    if (const_off == 0) const_sz = 0;
    else if ((uint64_t)const_off + const_sz > size) const_sz = (const_off < size) ? (size - const_off) : 0;

    if (!maxwell_precheck_supported(code, cmax, stage)) {
        s->n_filtered++;
        return -1;
    }
    uint64_t h1 = 0, h2 = 0;
    pc_hash128(code, size, (uint32_t)stage ^ (const_off << 8), const_sz, &h1, &h2);
    if (!s->blob_idx_cap || (s->nblobs + 1u) * 10u >= s->blob_idx_cap * 6u) {
        if (!blob_idx_grow(s, s->blob_idx_cap ? s->blob_idx_cap * 2 : 2048u)) return -1;
    }
    size_t mask = s->blob_idx_cap - 1;
    size_t pos = (size_t)(h1 & mask);
    while (s->blob_slot[pos]) {
        if (s->blob_kh1[pos] == h1) {
            uint32_t idx = s->blob_slot[pos] - 1u;
            const RomfsCodeBlob *b = &s->blobs[idx];
            if (b->h2 == h2 && b->stage == stage && b->size == size &&
                b->const_off == const_off && b->const_sz == const_sz &&
                memcmp(b->code, code, size) == 0)
                return (int)idx;
        }
        pos = (pos + 1) & mask;
    }
    if (s->nblobs >= s->cap_blobs) {
        uint32_t nc = s->cap_blobs ? s->cap_blobs * 2u : 512u;
        RomfsCodeBlob *nb = (RomfsCodeBlob *)realloc(s->blobs, (size_t)nc * sizeof *nb);
        if (!nb) return -1;
        s->blobs = nb;
        s->cap_blobs = nc;
    }
    uint8_t *copy = (uint8_t *)malloc(size);
    if (!copy) return -1;
    memcpy(copy, code, size);
    uint32_t idx = s->nblobs++;
    s->blobs[idx] = (RomfsCodeBlob){
        .code = copy, .size = size, .const_off = const_off, .const_sz = const_sz,
        .h1 = h1, .h2 = h2, .stage = stage,
    };
    s->blob_kh1[pos] = h1;
    s->blob_slot[pos] = idx + 1u;
    return (int)idx;
}

static bool romfs_add_pair(RomfsPairSet *s, uint32_t vs_idx, uint32_t fs_idx) {
    if (!s || vs_idx >= s->nblobs || fs_idx >= s->nblobs) return false;
    const RomfsCodeBlob *vb = &s->blobs[vs_idx];
    const RomfsCodeBlob *fb = &s->blobs[fs_idx];
    uint64_t ph1 = vb->h1 ^ (fb->h1 * 0x9E3779B97F4A7C15ull);
    uint64_t ph2 = vb->h2 ^ (fb->h2 * 0xBF58476D1CE4E5B9ull);
    ph1 ^= ph1 >> 31;
    ph2 ^= ph2 >> 29;
    if (!ph1) ph1 = 1ull;
    if (!ph2) ph2 = 1ull;

    if (!s->pair_idx_cap || (s->npairs + 1u) * 10u >= s->pair_idx_cap * 6u) {
        if (!pair_idx_grow(s, s->pair_idx_cap ? s->pair_idx_cap * 2 : 4096u)) return false;
    }
    size_t mask = s->pair_idx_cap - 1;
    size_t pos = (size_t)(ph1 & mask);
    while (s->pair_slot[pos]) {
        if (s->pair_kh1[pos] == ph1) {
            const RomfsShaderPair *p = &s->pairs[s->pair_slot[pos] - 1u];
            if (p->vs_idx == vs_idx && p->fs_idx == fs_idx) {
                s->n_dedup_skips++;
                return false;
            }
        }
        pos = (pos + 1) & mask;
    }
    if (s->npairs >= s->cap_pairs) {
        uint32_t nc = s->cap_pairs ? s->cap_pairs * 2u : 1024u;
        RomfsShaderPair *np = (RomfsShaderPair *)realloc(s->pairs, (size_t)nc * sizeof *np);
        if (!np) return false;
        s->pairs = np;
        s->cap_pairs = nc;
    }
    uint32_t idx = s->npairs++;
    s->pairs[idx] = (RomfsShaderPair){.vs_idx = vs_idx, .fs_idx = fs_idx, .pair_h1 = ph1, .pair_h2 = ph2};
    s->pair_kh1[pos] = ph1;
    s->pair_slot[pos] = idx + 1u;
    return true;
}

/* ================================================================== BNSH & BAHS Parsers */

static void parse_nvn_control_const(const uint8_t *ctrl, size_t avail, uint32_t *out_off, uint32_t *out_sz) {
    *out_off = 0;
    *out_sz = 0;
    if (!ctrl || avail < 0x704u) return;
    if (rd_le32(ctrl) != 0x98761234u) return;
    *out_sz = rd_le32(ctrl + 0x6FCu);
    *out_off = rd_le32(ctrl + 0x700u);
}

uint32_t romfs_scan_bnsh(const uint8_t *data, size_t size, RomfsPairSet *s) {
    if (!data || !s || size < 0xA0u) return 0;
    uint32_t added = 0;
    for (size_t pos = 0; pos + 0xA0u <= size; pos += 4u) {
        if (data[pos] != 'B' || data[pos + 1] != 'N' || data[pos + 2] != 'S' || data[pos + 3] != 'H')
            continue;
        size_t b = pos;
        if (b + 0xA0u > size) break;
        if (memcmp(data + b + 0x60u, "grsc", 4) != 0) continue;
        s->n_bnsh++;
        size_t g = b + 0x60u;
        uint32_t n_var = rd_le32(data + g + 0x1Cu);
        uint64_t var_off = rd_le64(data + g + 0x20u);
        if (n_var == 0 || n_var > 250000u || var_off > size - b) continue;

        for (uint32_t v = 0; v < n_var; v++) {
            uint64_t rem = (uint64_t)(size - b);
            uint64_t v_off = (uint64_t)v * 0x40ull;
            if (var_off > rem || v_off > rem - var_off) break;
            uint64_t vo_rel = var_off + v_off;
            if (0x40ull > rem - vo_rel) break;
            uint64_t bin_rel = rd_le64(data + b + vo_rel + 0x10u);
            if (!bin_rel || bin_rel > rem || 0x40ull > rem - bin_rel) continue;
            size_t po = b + (size_t)bin_rel;
            /* Stage pointers at po+0x08: 0=VS, 1=TCS, 2=TES, 3=GS, 4=FS, 5=CS. */
            uint64_t vs_srel = rd_le64(data + po + 0x08u);
            uint64_t fs_srel = rd_le64(data + po + 0x08u + 4u * 8u);
            if (!vs_srel || !fs_srel) continue;
            if (vs_srel > rem || 0x20ull > rem - vs_srel || fs_srel > rem || 0x20ull > rem - fs_srel) continue;

            size_t vso = b + (size_t)vs_srel;
            size_t fso = b + (size_t)fs_srel;
            uint64_t v_ctrl_rel = rd_le64(data + vso + 0x08u);
            uint64_t v_code_rel = rd_le64(data + vso + 0x10u);
            uint32_t v_code_sz  = rd_le32(data + vso + 0x18u);
            uint32_t v_ctrl_sz  = rd_le32(data + vso + 0x1Cu);

            uint64_t f_ctrl_rel = rd_le64(data + fso + 0x08u);
            uint64_t f_code_rel = rd_le64(data + fso + 0x10u);
            uint32_t f_code_sz  = rd_le32(data + fso + 0x18u);
            uint32_t f_ctrl_sz  = rd_le32(data + fso + 0x1Cu);

            if (!v_code_rel || v_code_sz < 0x88u || v_code_rel > rem || (uint64_t)v_code_sz > rem - v_code_rel) continue;
            if (!f_code_rel || f_code_sz < 0x88u || f_code_rel > rem || (uint64_t)f_code_sz > rem - f_code_rel) continue;

            uint32_t vc_off = 0, vc_sz = 0, fc_off = 0, fc_sz = 0;
            if (v_ctrl_rel && v_ctrl_rel < size - b) {
                size_t avail = (size - b) - (size_t)v_ctrl_rel;
                if (v_ctrl_sz && v_ctrl_sz < avail) avail = v_ctrl_sz;
                parse_nvn_control_const(data + b + v_ctrl_rel, avail, &vc_off, &vc_sz);
            }
            if (f_ctrl_rel && f_ctrl_rel < size - b) {
                size_t avail = (size - b) - (size_t)f_ctrl_rel;
                if (f_ctrl_sz && f_ctrl_sz < avail) avail = f_ctrl_sz;
                parse_nvn_control_const(data + b + f_ctrl_rel, avail, &fc_off, &fc_sz);
            }
            int vi = romfs_intern_blob(s, data + b + v_code_rel, v_code_sz, vc_off, vc_sz, STAGE_VERTEX);
            int fi = (vi >= 0) ? romfs_intern_blob(s, data + b + f_code_rel, f_code_sz, fc_off, fc_sz, STAGE_FRAGMENT) : -1;
            if (vi >= 0 && fi >= 0 && romfs_add_pair(s, (uint32_t)vi, (uint32_t)fi)) added++;
        }
    }
    return added;
}

uint32_t romfs_scan_bahs(const uint8_t *data, size_t size, RomfsPairSet *s) {
    if (!data || !s || size < 0x160u || memcmp(data, "BAHS", 4) != 0) return 0;
    uint32_t ver = rd_le32(data + 4);
    uint32_t ho = rd_le32(data + 0x14u);
    uint32_t code_sz_tot = rd_le32(data + 0x18u);
    uint32_t code_base = rd_le32(data + 0x1Cu);
    if (ver < 8u || ver > 12u) return 0;
    if ((uint64_t)ho + 0x158ull > size || (uint64_t)code_base >= size) return 0;
    if ((uint64_t)code_base + code_sz_tot > size) code_sz_tot = (uint32_t)(size - code_base);
    s->n_bahs++;

    uint32_t tbl_sz = rd_le32(data + ho + 0x150u);
    uint32_t ec = rd_le32(data + ho + 0x154u);
    if (!ec || ec > 65536u || !tbl_sz) return 0;

    /* Pre-collect sorted 0x100-aligned code start offsets inside code section to bound each shader cleanly. */
    uint32_t p = ho + 0x158u;
    uint32_t tbl_end = ((uint64_t)ho + 0x150u + tbl_sz <= size) ? (ho + 0x150u + tbl_sz) : (uint32_t)size;
    int pending_vs = -1;
    uint32_t added = 0;

    for (uint32_t i = 0; i < ec && p + 0x20u <= tbl_end; i++) {
        uint32_t esz = rd_le32(data + p + 0x00u);
        uint32_t stg = rd_le32(data + p + 0x04u);
        uint32_t crel = rd_le32(data + p + 0x10u);
        uint32_t ctrlsz = rd_le32(data + p + 0x18u);
        int32_t ctrlrel = rd_le32s(data + p + 0x1Cu);
        if (esz < 0x20u || p + esz > tbl_end) break;

        if (stg == 0u || stg == 1u) {
            uint64_t kpos = (uint64_t)code_base + crel;
            int64_t cpos = (int64_t)p + 0x10 + (int64_t)ctrlrel;
            uint32_t coff = 0, csz = 0;
            if (cpos >= 0 && (uint64_t)cpos + 0x704ull <= size) {
                size_t avail = size - (size_t)cpos;
                if (ctrlsz && ctrlsz < avail) avail = ctrlsz;
                parse_nvn_control_const(data + cpos, avail, &coff, &csz);
            }
            if (kpos + 0x88ull <= (uint64_t)code_base + code_sz_tot) {
                /* Bound code slice to const_off+const_sz if present, or up to next 0x12345678 / 64 KiB. */
                uint32_t max_avail = (uint32_t)((uint64_t)code_base + code_sz_tot - kpos);
                uint32_t slice_sz = max_avail > 0x20000u ? 0x20000u : max_avail;
                if (coff > 0x80u && (uint64_t)coff + csz <= max_avail) {
                    uint32_t need = coff + csz;
                    if (need < slice_sz) slice_sz = need;
                } else {
                    for (uint32_t scan = 0x100u; scan + 4u <= slice_sz; scan += 0x100u) {
                        if (rd_le32(data + kpos + scan) == 0x12345678u) {
                            slice_sz = scan;
                            break;
                        }
                    }
                }
                int bi = romfs_intern_blob(s, data + kpos, slice_sz, coff, csz,
                                           stg == 0u ? STAGE_VERTEX : STAGE_FRAGMENT);
                if (stg == 0u) {
                    pending_vs = bi;
                } else {
                    if (pending_vs >= 0 && bi >= 0 && romfs_add_pair(s, (uint32_t)pending_vs, (uint32_t)bi))
                        added++;
                    pending_vs = -1;
                }
            } else {
                pending_vs = -1;
            }
        } else {
            pending_vs = -1;
        }
        p += esz;
    }
    return added;
}

static bool has_suffix_ci(const char *s, const char *suf) {
    size_t sl = strlen(s), fl = strlen(suf);
    if (sl < fl) return false;
    const char *p = s + (sl - fl);
    for (size_t i = 0; i < fl; i++) {
        char a = p[i], b = suf[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
    }
    return true;
}

uint32_t romfs_scan_blob(const uint8_t *data, size_t size, int max_depth, RomfsPairSet *s) {
    if (!data || !s || size < 16u || max_depth < 0) return 0;
    uint8_t *dec = NULL;
    if (memcmp(data, "Yaz0", 4) == 0) {
        size_t dn = 0;
        dec = yaz0_decompress(data, size, &dn);
        if (!dec || dn < 16u) { free(dec); return 0; }
        data = dec;
        size = dn;
    }
    uint32_t added = 0;
    if (memcmp(data, "SARC", 4) == 0 && max_depth > 0) {
        SarcArchive arc;
        if (sarc_read(data, size, false, &arc)) {
            for (int i = 0; i < arc.count; i++) {
                const char *nm = arc.files[i].name ? arc.files[i].name : "";
                if (has_suffix_ci(nm, ".sbfsha") || has_suffix_ci(nm, ".bfsha") ||
                    has_suffix_ci(nm, ".sharcb") || has_suffix_ci(nm, ".ssarc") ||
                    has_suffix_ci(nm, ".sarc") || has_suffix_ci(nm, ".pack") ||
                    has_suffix_ci(nm, ".sesetlist") ||
                    (arc.files[i].size >= 4 &&
                     (memcmp(arc.files[i].data, "FSHA", 4) == 0 ||
                      memcmp(arc.files[i].data, "BNSH", 4) == 0 ||
                      memcmp(arc.files[i].data, "BAHS", 4) == 0 ||
                      memcmp(arc.files[i].data, "VFXB", 4) == 0))) {
                    added += romfs_scan_blob(arc.files[i].data, arc.files[i].size, max_depth - 1, s);
                }
            }
            sarc_free(&arc);
        }
    } else if (memcmp(data, "BAHS", 4) == 0) {
        added += romfs_scan_bahs(data, size, s);
    } else {
        added += romfs_scan_bnsh(data, size, s);
    }
    free(dec);
    return added;
}

/* [prepare-id end] */

/* ================================================================== The effects' compute shaders */

void romfs_scan_compute(const uint8_t *data, size_t size, RomfsComputeSet *s) {
    if (!data || !s || size < 16u) return;
    uint8_t *dec = NULL;
    if (memcmp(data, "Yaz0", 4) == 0) {
        size_t dn = 0;
        dec = yaz0_decompress(data, size, &dn);
        if (!dec) return;
        data = dec;
        size = dn;
    }
    for (size_t b = 0; b + 0xA0u <= size; b += 4u) {
        if (memcmp(data + b, "BNSH", 4) != 0 || memcmp(data + b + 0x60u, "grsc", 4) != 0) continue;
        uint64_t rem = size - b;
        uint32_t n_var = rd_le32(data + b + 0x7Cu);
        uint64_t var_off = rd_le64(data + b + 0x80u);
        if (n_var > 250000u || var_off > rem) continue;
        for (uint32_t v = 0; v < n_var && ((uint64_t)v + 1u) * 0x40u <= rem - var_off; v++) {
            uint64_t bin = rd_le64(data + b + var_off + (uint64_t)v * 0x40u + 0x10u);
            if (!bin || bin > rem || rem - bin < 0x40u) continue;
            uint64_t st = rd_le64(data + b + bin + 0x08u + 5u * 8u);  /* (the stages: romfs_scan_bnsh) */
            if (!st || st > rem || rem - st < 0x20u) continue;
            uint64_t ctrl = rd_le64(data + b + st + 0x08u), code = rd_le64(data + b + st + 0x10u);
            uint32_t csz = rd_le32(data + b + st + 0x18u);
            if (!ctrl || ctrl > rem || rem - ctrl < 0x754u || rd_le32(data + b + ctrl) != 0x98761234u) continue;
            if (!code || code > rem || rem - code < csz) continue;
            RomfsComputeShader c = {.size = csz, .const_off = rd_le32(data + b + ctrl + 0x700u), .uses = 1};
            if (c.const_off <= 0x80u || c.const_off > csz) continue;
            for (int i = 0; i < 3; i++) {
                c.local[i] = rd_le32(data + b + ctrl + 0x748u + 4u * (uint32_t)i);
                if (!c.local[i]) c.local[i] = 1;  /* (as exec.c compute_program_ex) */
            }
            const uint8_t *src = data + b + code;
            uint64_t h2;
            pc_hash128(src, csz, c.const_off, 0, &c.h1, &h2);
            uint32_t i = 0;
            while (i < s->n && !(s->v[i].h1 == c.h1 && s->v[i].size == csz && s->v[i].const_off == c.const_off &&
                                 !memcmp(s->v[i].local, c.local, sizeof c.local) && !memcmp(s->v[i].code, src, csz))) i++;
            if (i < s->n) { s->v[i].uses++; continue; }
            if (s->n == s->cap) {
                uint32_t nc = s->cap ? s->cap * 2u : 64u;
                RomfsComputeShader *nv = (RomfsComputeShader *)realloc(s->v, (size_t)nc * sizeof *nv);
                if (!nv) break;
                s->v = nv;
                s->cap = nc;
            }
            c.code = (uint8_t *)malloc(csz);
            if (!c.code) break;
            memcpy(c.code, src, csz);
            s->v[s->n++] = c;
        }
    }
    free(dec);
}

static int compute_by_uses(const void *a, const void *b) {
    const RomfsComputeShader *x = (const RomfsComputeShader *)a, *y = (const RomfsComputeShader *)b;
    if (x->uses != y->uses) return x->uses > y->uses ? -1 : 1;
    return x->h1 < y->h1 ? -1 : x->h1 > y->h1;
}
void romfs_compute_set_sort(RomfsComputeSet *s) {
    if (s->n) qsort(s->v, s->n, sizeof *s->v, compute_by_uses);
}
void romfs_compute_set_free(RomfsComputeSet *s) {
    for (uint32_t i = 0; i < s->n; i++) free(s->v[i].code);
    free(s->v);
    memset(s, 0, sizeof *s);
}

/* ================================================================== PrecompileState (<50 ms fast-skip) */

int precompile_state_load_all(const char *path, PrecompileState *out, int max) {
    if (!path || !*path || !out || max <= 0) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int n = 0;
    PrecompileState st;
    while (n < max && fread(&st, sizeof st, 1, f) == 1) {
        if (memcmp(st.magic, PRECOMPILE_STATE_MAGIC, 8) != 0 || st.version != PRECOMPILE_STATE_VERSION ||
            vk_pack_crc32c(&st, offsetof(PrecompileState, crc32c)) != st.crc32c)
            break;
        out[n++] = st;
    }
    fclose(f);
    return n;
}

bool precompile_state_load(const char *path, PrecompileState *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    return precompile_state_load_all(path, out, 1) == 1;
}

static bool precompile_state_write(const char *path, PrecompileState *st, int n) {
    for (int i = 0; i < n; i++) {
        memcpy(st[i].magic, PRECOMPILE_STATE_MAGIC, 8);
        st[i].version = PRECOMPILE_STATE_VERSION;
        st[i].crc32c = vk_pack_crc32c(&st[i], offsetof(PrecompileState, crc32c));
    }
    char tmp[320];
    if (snprintf(tmp, sizeof tmp, "%s.tmp.%u", path, (unsigned)getpid()) >= (int)sizeof tmp)
        return false;
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(st, sizeof *st, (size_t)n, f) == (size_t)n && fflush(f) == 0;
#ifndef _WIN32
    if (ok && fsync(fileno(f)) != 0) ok = false;
#endif
    if (fclose(f) != 0) ok = false;
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        return false;
    }
    return true;
}

bool precompile_state_save(const char *path, const PrecompileState *st_in) {
    if (!path || !*path || !st_in) return false;
    PrecompileState all[PRECOMPILE_STATE_MAX + 1], old[PRECOMPILE_STATE_MAX];
    int nold = precompile_state_load_all(path, old, PRECOMPILE_STATE_MAX), n = 1;
    all[0] = *st_in;
    for (int i = 0; i < nold && n < PRECOMPILE_STATE_MAX; i++)
        if (old[i].romfs_fp != st_in->romfs_fp) all[n++] = old[i];
    return precompile_state_write(path, all, n);
}

int precompile_state_live_tags(const char *path, uint32_t current, uint32_t *tags, int max) {
    if (!current || max <= 0) return 0;
    PrecompileState st[PRECOMPILE_STATE_MAX];
    int n = precompile_state_load_all(path, st, PRECOMPILE_STATE_MAX), nt = 0, kept = 0;
    tags[nt++] = current;
    for (int i = 0; i < n; i++) {
        int t = 0;
        while (t < nt && tags[t] != st[i].pack_tag) t++;
        if (t == nt) {
            if (nt == max || !st[i].pack_tag) continue;
            tags[nt++] = st[i].pack_tag;
        }
        st[kept++] = st[i];
    }
    if (kept < n && !precompile_state_write(path, st, kept)) return 0;  /* (it would promise shaders about to go) */
    return nt;
}

bool precompile_state_matches(const PrecompileState *st, uint64_t romfs_fp, uint32_t driver_epoch,
                              bool pcache_empty, uint32_t uncompiled_pipes) {
    if (!st || !romfs_fp || !driver_epoch) return false;
    if (st->romfs_fp != romfs_fp) return false;
    if (st->driver_epoch != driver_epoch) return false;
    if (pcache_empty || uncompiled_pipes > 0) return false;
    return true;
}

/* ================================================================== Runtime Coordinator (Android) */

#if PC_RUNTIME

extern void vk_exec_prepare_maxwell_globals(void);
extern uint32_t vk_exec_precompile_pipe_batch(const PipeManifestRec *recs, uint32_t n,
                                              uint32_t *out_ok_mask, uint32_t *out_failed);
extern bool vk_pipeline_cache_save_checked(size_t *out_written);
extern bool vk_compile_lock_on(void);
extern const char *fs_aoc_image(void);
extern const char *g_romfs_link;

static uint32_t pc_read_rss_mb(void) {
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[128];
    uint32_t kb = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "VmRSS:", 6)) {
            kb = (uint32_t)strtoul(line + 6, NULL, 10);
            break;
        }
    }
    fclose(f);
    return kb / 1024u;
}

static uint32_t pc_mem_avail_mb(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 4096u;
    char line[128];
    uint32_t kb = 4096u * 1024u;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "MemAvailable:", 13)) {
            kb = (uint32_t)strtoul(line + 13, NULL, 10);
            break;
        }
    }
    fclose(f);
    return kb / 1024u;
}

static uint32_t pc_mem_floor_mb(void) {
    const char *e = getenv("LARECOMP_WARM_MEM_MB");
    return (e && *e) ? (uint32_t)strtoul(e, NULL, 10) : 1280u;
}

static bool pc_effects_enabled(void) {
    const char *e = getenv("LARECOMP_PRECOMPILE_EFFECTS");
    return (!e || !*e) ? true : (atoi(e) != 0);
}

static bool pc_force_enabled(void) {
    const char *e = getenv("LARECOMP_PRECOMPILE_FORCE");
    return e && atoi(e) != 0;
}

static const char *pc_state_path(void) {
    const char *e = getenv("LARECOMP_PRECOMPILE_STATE_PATH");
    return (e && *e) ? e : PRECOMPILE_STATE_PATH;
}

/* The shader stage leaves this much of the storage free: with less it stops, and the shaders come while playing. */
static uint64_t pc_space_floor(void) {
    const char *e = getenv("LARECOMP_PRECOMPILE_SPACE_MB");
    return (uint64_t)((e && *e) ? strtoul(e, NULL, 10) : 512u) << 20;
}

static uint32_t pc_batch_size(void) {
    const char *e = getenv("LARECOMP_PRECOMPILE_BATCH");
    long v = (e && *e) ? strtol(e, NULL, 10) : 64;
    if (v < 16) v = 16;
    if (v > 128) v = 128;
    return (uint32_t)v;
}

bool vk_precompile_enabled(bool headless) {
    const char *e = getenv("LARECOMP_STARTUP_PRECOMPILE");
    if (e && *e) return atoi(e) != 0;
    if (pc_force_enabled()) return true;
    if (headless) return false;
    return vk_shader_pack_enabled();
}

/* ---- LayeredFS target resolver (never copies 16.5 GB RomFS!) ---- */
typedef struct {
    char path[128];
    uint64_t off;
    uint64_t size;
    bool from_aoc;
} RomTargetLoc;

typedef struct {
    RomTargetLoc bootup;
    bool has_bootup;
    RomTargetLoc titlebg;
    bool has_titlebg;
    RomTargetLoc *effects;
    uint32_t neffects, cap_effects;
    bool scan_aoc;
} RomScanList;

static void rom_target_cb(void *ud, const char *path, uint64_t off, uint64_t size) {
    RomScanList *l = (RomScanList *)ud;
    if (strcmp(path, "Pack/Bootup_Graphics.pack") == 0) {
        if (!l->has_bootup || l->scan_aoc) {
            snprintf(l->bootup.path, sizeof l->bootup.path, "%s", path);
            l->bootup.off = off; l->bootup.size = size; l->bootup.from_aoc = l->scan_aoc;
            l->has_bootup = true;
        }
        return;
    }
    if (strcmp(path, "Pack/TitleBG.pack") == 0) {
        if (!l->has_titlebg || l->scan_aoc) {
            snprintf(l->titlebg.path, sizeof l->titlebg.path, "%s", path);
            l->titlebg.off = off; l->titlebg.size = size; l->titlebg.from_aoc = l->scan_aoc;
            l->has_titlebg = true;
        }
        return;
    }
    if (strncmp(path, "Effect/", 7) == 0 && has_suffix_ci(path, ".sesetlist")) {
        /* If AOC overrides an existing entry, replace it in place. */
        if (l->scan_aoc) {
            for (uint32_t i = 0; i < l->neffects; i++) {
                if (strcmp(l->effects[i].path, path) == 0) {
                    l->effects[i].off = off; l->effects[i].size = size; l->effects[i].from_aoc = true;
                    return;
                }
            }
        }
        if (l->neffects >= l->cap_effects) {
            uint32_t nc = l->cap_effects ? l->cap_effects * 2u : 256u;
            RomTargetLoc *ne = (RomTargetLoc *)realloc(l->effects, (size_t)nc * sizeof *ne);
            if (!ne) return;
            l->effects = ne;
            l->cap_effects = nc;
        }
        RomTargetLoc *e = &l->effects[l->neffects++];
        snprintf(e->path, sizeof e->path, "%s", path);
        e->off = off; e->size = size; e->from_aoc = l->scan_aoc;
    }
}

static bool resolve_romfs_path(const char *root, char *out_path, size_t cap, bool *out_is_dir) {
    struct stat st;
    *out_is_dir = false;
    if (g_romfs_link && *g_romfs_link && stat(g_romfs_link, &st) == 0) {
        snprintf(out_path, cap, "%s", g_romfs_link);
        *out_is_dir = S_ISDIR(st.st_mode);
        return true;
    }
    char link_file[512], target[512] = "";
    snprintf(link_file, sizeof link_file, "%s/romfs.link", root ? root : "extracted");
    FILE *f = fopen(link_file, "rb");
    if (f) {
        size_t n = fread(target, 1, sizeof target - 1, f);
        fclose(f);
        target[n] = 0;
        while (n && (target[n - 1] == '\n' || target[n - 1] == '\r')) target[--n] = 0;
        if (n && stat(target, &st) == 0) {
            snprintf(out_path, cap, "%s", target);
            *out_is_dir = S_ISDIR(st.st_mode);
            return true;
        }
    }
    snprintf(out_path, cap, "%s/romfs.bin", root ? root : "extracted");
    if (stat(out_path, &st) == 0 && S_ISREG(st.st_mode)) return true;
    return false;
}

static uint8_t *pread_alloc_range(int fd, uint64_t off, uint64_t size) {
    if (fd < 0 || size == 0 || size > (256ull * 1024ull * 1024ull)) return NULL;
    uint8_t *buf = (uint8_t *)malloc((size_t)size);
    if (!buf) return NULL;
    uint64_t got = 0;
    while (got < size) {
        ssize_t r = pread(fd, buf + got, (size_t)(size - got), (off_t)(off + got));
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return NULL;
        }
        if (r == 0) { free(buf); return NULL; }
        got += (uint64_t)r;
    }
    return buf;
}

static uint8_t *read_host_file_alloc(const char *path, size_t *out_size) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > (256ll * 1024 * 1024)) {
        close(fd);
        return NULL;
    }
    uint8_t *buf = pread_alloc_range(fd, 0, (uint64_t)st.st_size);
    close(fd);
    if (buf && out_size) *out_size = (size_t)st.st_size;
    return buf;
}

/* LayeredFS override check: active mods (in player order) > coop/overlay/romfs. */
static uint8_t *read_layered_override(const char *rel_path, const ModInfo *mods, int nmods, size_t *out_size) {
    char p[512], base[384];
    for (int i = 0; i < nmods; i++) {
        if (!mods[i].on) continue;
        if (!mods_base(mods[i].name, base, sizeof base)) continue;
        snprintf(p, sizeof p, "%s/romfs/%s", base, rel_path);
        uint8_t *d = read_host_file_alloc(p, out_size);
        if (d) return d;
    }
    snprintf(p, sizeof p, "coop/overlay/romfs/%s", rel_path);
    return read_host_file_alloc(p, out_size);
}

/* Reads only the ~400 KB tera_resource member from a 160 MiB TitleBG.pack via SARC header pread! */
static uint8_t *read_titlebg_tera_resource(int rom_fd, uint64_t pack_off, uint64_t pack_size,
                                           const ModInfo *mods, int nmods, size_t *out_size) {
    /* If a mod overrides TitleBG.pack, check it cleanly. */
    char p[512], base[384];
    int fd = rom_fd;
    int own_fd = -1;
    uint64_t base_off = pack_off;
    uint64_t base_sz = pack_size;
    for (int i = 0; i < nmods; i++) {
        if (!mods[i].on || !mods_base(mods[i].name, base, sizeof base)) continue;
        snprintf(p, sizeof p, "%s/romfs/Pack/TitleBG.pack", base);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
            own_fd = open(p, O_RDONLY);
            if (own_fd >= 0) { fd = own_fd; base_off = 0; base_sz = (uint64_t)st.st_size; break; }
        }
    }
    if (fd < 0 || base_sz < 64u) { if (own_fd >= 0) close(own_fd); return NULL; }
    uint64_t hdr_sz = base_sz < 65536u ? base_sz : 65536u;
    uint8_t *hdr = pread_alloc_range(fd, base_off, hdr_sz);
    uint8_t *res = NULL;
    if (hdr && hdr_sz >= 0x20u && memcmp(hdr, "SARC", 4) == 0) {
        uint32_t data_off = rd_le32(hdr + 12);
        uint16_t cnt = rd_le16(hdr + 0x1Au);
        uint32_t names_base = 0x20u + (uint32_t)cnt * 16u + 8u;
        if (names_base < hdr_sz) {
            for (uint16_t i = 0; i < cnt; i++) {
                uint32_t fl = rd_le32(hdr + 0x20u + i * 16u + 4u);
                uint32_t s = rd_le32(hdr + 0x20u + i * 16u + 8u);
                uint32_t e = rd_le32(hdr + 0x20u + i * 16u + 12u);
                if (!((fl >> 24) & 1u)) continue;
                uint32_t no = names_base + (fl & 0xFFFFFFu) * 4u;
                if (no >= hdr_sz) continue;
                size_t max_len = hdr_sz - no;
                const char *nm = (const char *)(hdr + no);
                size_t nlen = strnlen(nm, max_len);
                if (nlen < max_len && strstr(nm, "tera_resource") != NULL && e > s &&
                    (uint64_t)data_off + e <= base_sz) {
                    res = pread_alloc_range(fd, base_off + data_off + s, e - s);
                    if (res && out_size) *out_size = e - s;
                    break;
                }
            }
        }
    }
    free(hdr);
    if (own_fd >= 0) close(own_fd);
    return res;
}

static uint64_t compute_romfs_fingerprint(const char *root, const VkPrecompileEnv *env, bool effects_on) {
    uint64_t h1 = 0xcbf29ce484222325ull, h2 = 0x9E3779B97F4A7C15ull;
    char rom_path[512];
    bool is_dir = false;
    if (resolve_romfs_path(root, rom_path, sizeof rom_path, &is_dir)) {
        struct stat st;
        if (stat(rom_path, &st) == 0) {
            uint64_t meta[3] = {(uint64_t)st.st_size, (uint64_t)st.st_mtime, (uint64_t)is_dir};
            pc_hash128(meta, sizeof meta, 0x1111u, (uint32_t)env->game_version, &h1, &h2);
        }
    }
    const char *aoc = fs_aoc_image();
    if (aoc) {
        struct stat st;
        if (stat(aoc, &st) == 0) {
            uint64_t a[2] = {(uint64_t)st.st_size, (uint64_t)st.st_mtime};
            uint64_t t1, t2;
            pc_hash128(a, sizeof a, 0x2222u, 0, &t1, &t2);
            h1 ^= t1; h2 ^= t2;
        }
    }
    ModInfo mods[MODS_MAX];
    int nmods = mods_list(mods, MODS_MAX);
    for (int i = 0; i < nmods; i++) {
        if (!mods[i].on) continue;
        char base[384], rdir[448];
        struct stat st;
        uint64_t mtime = 0;
        if (mods_base(mods[i].name, base, sizeof base)) {
            snprintf(rdir, sizeof rdir, "%s/romfs", base);
            if (stat(rdir, &st) == 0) mtime = (uint64_t)st.st_mtime;
        }
        uint64_t t1, t2;
        pc_hash128(mods[i].name, strlen(mods[i].name), (uint32_t)i, (uint32_t)mtime, &t1, &t2);
        h1 = (h1 ^ t1) * 0x9E3779B97F4A7C15ull;
        h2 ^= t2;
    }
    uint32_t cfg[7] = {
        MW_META_VERSION, env->vs_tf, env->fs_tf, (uint32_t)env->trsw_perf,
        env->reserved_flags, effects_on ? 1u : 0u, (uint32_t)env->game_version
    };
    uint64_t c1, c2;
    pc_hash128(cfg, sizeof cfg, 0x3333u, 0, &c1, &c2);
    h1 ^= c1; h2 ^= c2;
    if (env->meta_build_id) {
        uint64_t b1, b2;
        pc_hash128(env->meta_build_id, strlen(env->meta_build_id), 0x4444u, 0, &b1, &b2);
        h1 ^= b1; h2 ^= b2;
    }
    uint64_t p1, p2;
    pc_hash128(MW_PREPARE_ID, strlen(MW_PREPARE_ID), 0x5555u, 0, &p1, &p2);
    h1 ^= p1; h2 ^= p2;
    uint64_t fp = h1 ^ (h2 * 0xBF58476D1CE4E5B9ull);
    return fp ? fp : 1ull;
}

/* ---- Coordinator State ---- */
static struct {
    pthread_mutex_t lock;
    pthread_t coord_th;
    bool coord_running;
    char root[256];
    VkPrecompileEnv env;
    uint64_t romfs_fp;
    bool effects_on;
    bool force_run;
    bool need_shaders;
    bool need_pipes;
    bool shaders_current;  /* (or made current by this run: the state may say so) */
    _Atomic int low_space;
    _Atomic int stale;  /* the shader settings aren't env's any more */
    _Atomic uint64_t start_ns;

    _Atomic int stage;
    _Atomic uint32_t shaders_done;
    _Atomic uint32_t shaders_total;
    _Atomic uint32_t shaders_cached;
    _Atomic uint32_t pipes_done;
    _Atomic uint32_t pipes_total;
    _Atomic uint32_t pipes_cached;
    bool need_cs;          /* the effects' compute shaders: effect_compute_fn */
    uint32_t cs_epoch;     /* (PrecompileState's; its thread's while that runs) */
    uint64_t cs_fp;        /* the romfs_fp they were all made for since the app started: the cache loaded then hasn't them */
    _Atomic uint32_t cs_done;
    _Atomic uint32_t cs_total;
    _Atomic uint32_t peak_rss_mb;
    _Atomic int bg_mode;
    _Atomic int abort_flag;
    _Atomic int done_flag;
} g_pc = {.lock = PTHREAD_MUTEX_INITIALIZER};

static void pc_update_rss(void) {
    uint32_t rss = pc_read_rss_mb();
    uint32_t cur = atomic_load_explicit(&g_pc.peak_rss_mb, memory_order_relaxed);
    while (rss > cur && !atomic_compare_exchange_weak_explicit(&g_pc.peak_rss_mb, &cur, rss,
                                                               memory_order_relaxed, memory_order_relaxed)) {}
}

static void pc_bg_configure_thread(void) {
#if defined(__linux__) || defined(__ANDROID__)
    setpriority(PRIO_PROCESS, 0, 10);
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c = 0; c < 4; c++) CPU_SET(c, &set);
    sched_setaffinity(0, sizeof set, &set);
#endif
}

static void pc_bg_throttle_step(void) {
    if (!atomic_load_explicit(&g_pc.bg_mode, memory_order_acquire)) return;
    struct timespec ts = {0, 2000000L}; /* 2 ms gentle yield between items */
    nanosleep(&ts, NULL);
    uint32_t floor_mb = pc_mem_floor_mb();
    while (!atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire) && pc_mem_avail_mb() < floor_mb) {
        struct timespec w = {0, 250000000L};
        nanosleep(&w, NULL);
    }
}

/* ---- Stage 1a/1b Worker Pool (Guardrail #1: per-worker shaderc + VSTRIM pair keys) ---- */
typedef struct {
    const RomfsPairSet *set;
    _Atomic uint32_t next_idx;
    _Atomic uint32_t translated;
    _Atomic uint32_t cached;
    _Atomic uint32_t failed;
    uint32_t worker_id;
} ShaderWorkerCtx;

typedef struct {
    ShaderWorkerCtx *shared;
    uint32_t worker_id;
} ShaderWorkerArg;

static bool pc_low_space(ShaderPack *pk, uint32_t i) {
    if (pk && (i & 63u) == 0u && shader_pack_free_bytes(pk) < pc_space_floor() &&
        !atomic_exchange_explicit(&g_pc.low_space, 1, memory_order_acq_rel))
        PC_LOG("[precompile] storage nearly full: the shader stage stops here\n");
    return atomic_load_explicit(&g_pc.low_space, memory_order_acquire) != 0;
}

/* The game may run meanwhile (Run in background) with a setting changed since the start: its translations then set the
 * translator's switches (exec.c translate_program), and what is translated here no longer fits env's keys. */
static bool pc_stale(void) {
    if (!vk_exec_precompile_flags_current(g_pc.env.vs_tf, g_pc.env.fs_tf))
        atomic_store_explicit(&g_pc.stale, 1, memory_order_release);
    return atomic_load_explicit(&g_pc.stale, memory_order_acquire) != 0;
}

/* [translator-id begin] As exec.c translate_program (benchmark_commit.cmake hashes it too). */
static bool pc_store_smeta_pack(ShaderPack *pk, uint64_t h1, uint64_t h2, int stage,
                                const ShaderInfo *si, uint64_t spv_hash, bool vs_uses_vid, uint8_t fs_gather) {
    enum { MW_BUF_CAP = sizeof(MwMetaHdr) + 64 * sizeof(MwMetaTex) };
    uint8_t mbuf[MW_BUF_CAP];
    size_t msz = mw_meta_encode(h1, h2, stage, si, spv_hash, vs_uses_vid, fs_gather, mbuf, sizeof mbuf);
    if (!msz) return false;
    return shader_pack_store(pk, SHADER_PACK_KIND_SMETA_V6, (uint8_t)stage, h1, h2,
                             si->out_mask, spv_hash, mbuf, msz, false);
}

static void *shader_worker_fn(void *arg_p) {
    ShaderWorkerArg *wa = (ShaderWorkerArg *)arg_p;
    ShaderWorkerCtx *ctx = wa->shared;
    uint32_t wid = wa->worker_id;
    free(wa);

    char tname[16];
    snprintf(tname, sizeof tname, "pc-sh-%u", wid);
    pthread_setname_np(pthread_self(), tname);

    bool bg_pinned = false;
    void *sc_opts = NULL;
    void *sc_comp = vk_shaderc_worker_create(&sc_opts);
    ShaderPack *pk = vk_shader_pack_global();

    ShaderKey vbase = {0}, fbase = {0};
    vbase.glsl = fbase.glsl = 1;
    vbase.perf = fbase.perf = g_pc.env.trsw_perf;
    /* BOTW sets nvnDeviceSetWindowOriginMode(UPPER_LEFT=1) -> flip_y=0, keeping depth_mode=0 -> depth_minus_one=1. */
    vbase.flip_y = fbase.flip_y = 0;
    vbase.depth_minus_one = 1;

    while (!atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) {
        if (atomic_load_explicit(&g_pc.bg_mode, memory_order_acquire)) {
            if (wid > 0) break; /* Drop to single low-priority worker on Skip / Run in Background */
            if (!bg_pinned) { pc_bg_configure_thread(); bg_pinned = true; }
            pc_bg_throttle_step();
            if (atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) break;
        }

        uint32_t i = atomic_fetch_add_explicit(&ctx->next_idx, 1u, memory_order_relaxed);
        if (i >= ctx->set->npairs || pc_low_space(pk, i) || pc_stale()) break;

        const RomfsShaderPair *pr = &ctx->set->pairs[i];
        const RomfsCodeBlob *vb = &ctx->set->blobs[pr->vs_idx];
        const RomfsCodeBlob *fb = &ctx->set->blobs[pr->fs_idx];
        uint64_t vcmax = (vb->const_off > 0x80u && vb->const_off <= vb->size) ? vb->const_off : vb->size;
        uint64_t fcmax = (fb->const_off > 0x80u && fb->const_off <= fb->size) ? fb->const_off : fb->size;
        size_t vcb = (vb->const_off > 0x80u && vb->const_off + vb->const_sz <= vb->size) ? vb->const_sz : 0u;
        size_t fcb = (fb->const_off > 0x80u && fb->const_off + fb->const_sz <= fb->size) ? fb->const_sz : 0u;

        /* 1. Compute exact runtime VS meta key (pair-keyed when MW_PERF_VSTRIM is active). */
        uint64_t vs_h1 = 0, vs_h2 = 0, pair_h1 = 0, pair_h2 = 0;
        bool vkey_ok = mw_stage_key(vb->code, vcmax, vcb, STAGE_VERTEX, &vbase,
                                    g_pc.env.vs_tf, g_pc.env.gmem_base, g_pc.env.gmem_size,
                                    g_pc.env.meta_build_id, &vs_h1, &vs_h2);
        if (vkey_ok && (vbase.perf & MW_PERF_VSTRIM)) {
            uint64_t fp_h1 = 0, fp_h2 = 0;
            vkey_ok = mw_stage_key(fb->code, fcmax, fcb, STAGE_FRAGMENT, &fbase,
                                   g_pc.env.fs_tf, g_pc.env.gmem_base, g_pc.env.gmem_size,
                                   g_pc.env.meta_build_id, &fp_h1, &fp_h2) &&
                      mw_vstrim_pair_key(vs_h1, vs_h2, fp_h1, fp_h2, &pair_h1, &pair_h2);
        } else {
            pair_h1 = vs_h1;
            pair_h2 = vs_h2;
        }

        /* 2. O(1) cache check in shader_cache.pack (skip already-cached shaders unless forced). */
        if (pk && vkey_ok && !g_pc.force_run) {
            uint32_t cached_vs_mask = 0;
            uint64_t cached_vs_spv = 0, cached_fs_spv = 0;
            if (shader_pack_peek_smeta(pk, pair_h1, pair_h2, STAGE_VERTEX, &cached_vs_mask, &cached_vs_spv) &&
                vk_spirv_has_cached(cached_vs_spv)) {
                ShaderKey fcheck = fbase;
                fcheck.vs_out_mask = cached_vs_mask;
                uint64_t fh1 = 0, fh2 = 0;
                if (mw_stage_key(fb->code, fcmax, fcb, STAGE_FRAGMENT, &fcheck,
                                 g_pc.env.fs_tf, g_pc.env.gmem_base, g_pc.env.gmem_size,
                                 g_pc.env.meta_build_id, &fh1, &fh2) &&
                    shader_pack_peek_smeta(pk, fh1, fh2, STAGE_FRAGMENT, NULL, &cached_fs_spv) &&
                    vk_spirv_has_cached(cached_fs_spv)) {
                    atomic_fetch_add_explicit(&ctx->cached, 1u, memory_order_relaxed);
                    atomic_fetch_add_explicit(&g_pc.shaders_cached, 1u, memory_order_relaxed);
                    atomic_fetch_add_explicit(&g_pc.shaders_done, 1u, memory_order_relaxed);
                    continue;
                }
            }
        }

        /* 3. Exact exec.c translation sequence: VS -> FS (with vs_out_mask) -> linear re-translate -> VSTRIM. */
        ShaderKey vk_cur = vbase, fk_cur = fbase;
        ShaderInfo *vi = maxwell_translate_bounded(vb->code, vcmax, vcb, STAGE_VERTEX, &vk_cur);
        ShaderInfo *fi = NULL;
        if (vi && vi->msl) {
            fk_cur.vs_out_mask = vi->out_mask;
            fi = maxwell_translate_bounded(fb->code, fcmax, fcb, STAGE_FRAGMENT, &fk_cur);
            if (fi && fi->msl && fi->linear_input_mask) {
                vk_cur.linear_output_mask = fi->linear_input_mask;
                maxwell_free(vi);
                vi = maxwell_translate_bounded(vb->code, vcmax, vcb, STAGE_VERTEX, &vk_cur);
            }
        }
        if (!vi || !vi->msl || !fi || !fi->msl) {
            maxwell_free(vi);
            maxwell_free(fi);
            atomic_fetch_add_explicit(&ctx->failed, 1u, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_pc.shaders_done, 1u, memory_order_relaxed);
            continue;
        }
        if (vk_cur.perf & MW_PERF_VSTRIM) maxwell_trim_outputs(vi, fi->attr_mask);

        bool vs_uses_vid = strstr(vi->msl, "gl_VertexIndex") != NULL;
        const char *gather = strstr(fi->msl, "textureGather(t");
        int gslot = gather ? atoi(gather + 15) : -1;
        uint8_t fs_gather = (gslot >= 0 && gslot < fi->ntex && gslot < 64) ? (uint8_t)(2 + gslot) : 1u;

        /* 4. Per-worker shaderc GLSL -> SPIR-V (auto-deduplicated into shader_cache.pack). */
        size_t nv = 0, nf = 0;
        uint64_t vs_spv_h = 0, fs_spv_h = 0;
        uint32_t *sv = sc_comp ? vk_glsl_to_spirv_worker(sc_comp, sc_opts, vi->msl, STAGE_VERTEX, "vs", &nv, &vs_spv_h)
                               : vk_glsl_to_spirv_ex(vi->msl, STAGE_VERTEX, "vs", &nv, &vs_spv_h);
        uint32_t *sf = sv ? (sc_comp ? vk_glsl_to_spirv_worker(sc_comp, sc_opts, fi->msl, STAGE_FRAGMENT, "fs", &nf, &fs_spv_h)
                                     : vk_glsl_to_spirv_ex(fi->msl, STAGE_FRAGMENT, "fs", &nf, &fs_spv_h))
                          : NULL;

        /* With the misses of global memory logged (CPU copies of the heap: exec.c), the game's key tells the draws that write
         * no depth or stencil from the others. Only a fragment shader that logs them and discards is another one then. */
        const bool ds_keys = (g_pc.env.fs_tf & MW_TF_GMEM_MISS_LOG) != 0;
        ShaderInfo *fi_nds = NULL;
        uint64_t nds_spv_h = fs_spv_h;
        bool nds_ok = ds_keys && sf;
        if (nds_ok && fi->uses_discard && fi->uses_gmem_map) {
            ShaderKey k = fk_cur;
            k.no_ds_write = true;
            size_t n = 0;
            nds_spv_h = 0;
            fi_nds = maxwell_translate_bounded(fb->code, fcmax, fcb, STAGE_FRAGMENT, &k);
            if (fi_nds && fi_nds->msl)
                free(sc_comp ? vk_glsl_to_spirv_worker(sc_comp, sc_opts, fi_nds->msl, STAGE_FRAGMENT, "fs", &n, &nds_spv_h)
                             : vk_glsl_to_spirv_ex(fi_nds->msl, STAGE_FRAGMENT, "fs", &n, &nds_spv_h));
            nds_ok = n && nds_spv_h;
        }

        if (pc_stale()) {  /* (asked again after the translation: nothing of it is stored) */
            free(sv);
            free(sf);
            maxwell_free(vi);
            maxwell_free(fi);
            maxwell_free(fi_nds);
            break;
        }
        if (sv && sf && pk && vs_spv_h && fs_spv_h) {
            /* The keys the game asks with: the vertex shader's with linear_output_mask as found (exec.c translate_program), and
             * with MW_PERF_VSTRIM the pair's. The plain ones last: the check above takes them for all of it. */
            uint64_t v1 = 0, v2 = 0;
            const bool vok = mw_stage_key(vb->code, vcmax, vcb, STAGE_VERTEX, &vk_cur, g_pc.env.vs_tf, g_pc.env.gmem_base,
                                          g_pc.env.gmem_size, g_pc.env.meta_build_id, &v1, &v2);
            for (int nds = nds_ok ? 1 : 0; nds >= 0; nds--) {
                ShaderKey fpre = fbase, fkey = fk_cur;
                fpre.no_ds_write = fkey.no_ds_write = nds != 0;
                uint64_t fp1 = 0, fp2 = 0, p1 = v1, p2 = v2, fh1 = 0, fh2 = 0;
                const bool pair = (vk_cur.perf & MW_PERF_VSTRIM) != 0;
                if (vok && (pair ? mw_stage_key(fb->code, fcmax, fcb, STAGE_FRAGMENT, &fpre, g_pc.env.fs_tf, g_pc.env.gmem_base,
                                                g_pc.env.gmem_size, g_pc.env.meta_build_id, &fp1, &fp2) &&
                                       mw_vstrim_pair_key(v1, v2, fp1, fp2, &p1, &p2)
                                 : !nds))
                    pc_store_smeta_pack(pk, p1, p2, STAGE_VERTEX, vi, vs_spv_h, vs_uses_vid, 0);
                if (mw_stage_key(fb->code, fcmax, fcb, STAGE_FRAGMENT, &fkey, g_pc.env.fs_tf, g_pc.env.gmem_base,
                                 g_pc.env.gmem_size, g_pc.env.meta_build_id, &fh1, &fh2))
                    pc_store_smeta_pack(pk, fh1, fh2, STAGE_FRAGMENT, nds && fi_nds ? fi_nds : fi, nds ? nds_spv_h : fs_spv_h,
                                        false, fs_gather);
            }
            atomic_fetch_add_explicit(&ctx->translated, 1u, memory_order_relaxed);
        } else {
            atomic_fetch_add_explicit(&ctx->failed, 1u, memory_order_relaxed);
        }

        free(sv);
        free(sf);
        maxwell_free(vi);
        maxwell_free(fi);
        maxwell_free(fi_nds);
        atomic_fetch_add_explicit(&g_pc.shaders_done, 1u, memory_order_relaxed);
        if ((i & 63u) == 0u) pc_update_rss();
    }

    vk_shaderc_worker_destroy(sc_comp, sc_opts);
    return NULL;
}
/* [translator-id end] */

static void run_shader_stage(const RomfsPairSet *set, const char *label) {
    if (!set || set->npairs == 0 || atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire))
        return;
    uint64_t t0 = pc_now_ns();
    int ncpus = (int)sysconf(_SC_NPROCESSORS_ONLN);
    int nworkers = ncpus - 2;
    if (nworkers < 2) nworkers = 2;
    if (nworkers > 6) nworkers = 6;
    if (atomic_load_explicit(&g_pc.bg_mode, memory_order_acquire)) nworkers = 1;
    if ((uint32_t)nworkers > set->npairs) nworkers = (int)set->npairs;

    ShaderWorkerCtx ctx = {0};
    ctx.set = set;
    pthread_t th[6];
    int spawned = 0;
    for (int i = 0; i < nworkers; i++) {
        ShaderWorkerArg *wa = (ShaderWorkerArg *)malloc(sizeof *wa);
        if (!wa) break;
        wa->shared = &ctx;
        wa->worker_id = (uint32_t)i;
        if (pthread_create(&th[spawned], NULL, shader_worker_fn, wa) == 0) spawned++;
        else free(wa);
    }
    for (int i = 0; i < spawned; i++) pthread_join(th[i], NULL);
    vk_shader_pack_flush();
    pc_update_rss();
    PC_LOG("[precompile] %s: %u pairs (%u translated, %u cached, %u skipped/failed) in %.2f s (workers=%d, rss=%u MiB)\n",
           label, set->npairs,
           atomic_load_explicit(&ctx.translated, memory_order_relaxed),
           atomic_load_explicit(&ctx.cached, memory_order_relaxed),
           atomic_load_explicit(&ctx.failed, memory_order_relaxed),
           (pc_now_ns() - t0) / 1e9, spawned,
           atomic_load_explicit(&g_pc.peak_rss_mb, memory_order_relaxed));
}

/* ---- Stage 2: Batched Flat-RSS PipeKey Prewarm + Atomic Checkpoints every 1,500 pipelines ---- */
typedef struct {
    PipeManifestRec *recs;
    uint32_t *indices;
    uint32_t total;
    uint32_t batch_sz;
    _Atomic uint32_t next_off;
    _Atomic uint32_t compiled_since_save;
    _Atomic uint32_t total_ok;
    _Atomic uint32_t total_fail;
    pthread_mutex_t save_lock;
} PipeWorkerCtx;

typedef struct {
    PipeWorkerCtx *shared;
    uint32_t worker_id;
} PipeWorkerArg;

static void *pipe_worker_fn(void *arg_p) {
    PipeWorkerArg *wa = (PipeWorkerArg *)arg_p;
    PipeWorkerCtx *ctx = wa->shared;
    uint32_t wid = wa->worker_id;
    free(wa);

    char tname[16];
    snprintf(tname, sizeof tname, "pc-pipe-%u", wid);
    pthread_setname_np(pthread_self(), tname);

    bool bg_pinned = false;
    PipeManifest *pm = vk_pipe_manifest_global();
    uint32_t tried[128];

    while (!atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) {
        uint32_t step = ctx->batch_sz;
        if (atomic_load_explicit(&g_pc.bg_mode, memory_order_acquire)) {
            if (wid > 0) break;
            if (!bg_pinned) { pc_bg_configure_thread(); bg_pinned = true; }
            pc_bg_throttle_step();
            if (atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) break;
            if (step > 8u) step = 8u;
        }
        uint32_t start = atomic_fetch_add_explicit(&ctx->next_off, step, memory_order_relaxed);
        if (start >= ctx->total) break;
        uint32_t n = ctx->total - start;
        if (n > step) n = step;

        uint32_t failed = 0;
        uint32_t built = vk_exec_precompile_pipe_batch(&ctx->recs[start], n, NULL, &failed);

        /* One try for each driver, those not built too (their shaders gone from the pack with an older configuration, or
         * refused by the driver): the game builds them if it asks. Else they'd be tried again, and the player would wait
         * for them, at every start. */
        for (uint32_t j = 0; j < n; j++) tried[j] = ctx->indices[start + j];
        if (pm) pipe_manifest_mark_compiled(pm, tried, n);

        atomic_fetch_add_explicit(&ctx->total_ok, built, memory_order_relaxed);
        atomic_fetch_add_explicit(&ctx->total_fail, failed, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_pc.pipes_done, n, memory_order_relaxed);
        pc_update_rss();

        /* Atomic checkpoint every ~1,500 compiled pipelines so interrupted runs preserve progress. */
        uint32_t since = atomic_fetch_add_explicit(&ctx->compiled_since_save, built, memory_order_relaxed) + built;
        if (since >= 1500u && pthread_mutex_trylock(&ctx->save_lock) == 0) {
            if (atomic_load_explicit(&ctx->compiled_since_save, memory_order_relaxed) >= 1500u) {
                atomic_store_explicit(&ctx->compiled_since_save, 0u, memory_order_relaxed);
                size_t wrote = 0;
                uint64_t ts0 = pc_now_ns();
                if (vk_pipeline_cache_save_checked(&wrote)) {
                    vk_pipe_manifest_flush();
                    PC_LOG("[precompile] atomic checkpoint saved: vk_pipelines=%.2f MiB in %.1f ms (pipes=%u/%u, rss=%u MiB)\n",
                           wrote / 1048576.0, (pc_now_ns() - ts0) / 1e6,
                           atomic_load_explicit(&g_pc.pipes_done, memory_order_relaxed), ctx->total,
                           pc_read_rss_mb());
                }
            }
            pthread_mutex_unlock(&ctx->save_lock);
        }
    }
    return NULL;
}

static void run_pipeline_stage(void) {
    PipeManifest *pm = vk_pipe_manifest_global();
    if (!pm || atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) return;

    bool all_recs = g_pc.env.pcache_empty || g_pc.force_run;
    uint32_t need = pipe_manifest_count_uncompiled(pm, all_recs);
    if (need == 0) return;

    PipeManifestRec *recs = (PipeManifestRec *)malloc((size_t)need * sizeof *recs);
    uint32_t *indices = (uint32_t *)malloc((size_t)need * sizeof *indices);
    if (!recs || !indices) { free(recs); free(indices); return; }

    uint32_t got = pipe_manifest_snapshot_uncompiled(pm, all_recs, recs, indices, need);
    atomic_store_explicit(&g_pc.pipes_total, got, memory_order_release);
    atomic_store_explicit(&g_pc.stage, PRECOMPILE_STAGE_PIPELINES, memory_order_release);
    if (got == 0) { free(recs); free(indices); return; }

    uint64_t t0 = pc_now_ns();
    PipeWorkerCtx ctx = {0};
    ctx.recs = recs;
    ctx.indices = indices;
    ctx.total = got;
    ctx.batch_sz = pc_batch_size();
    pthread_mutex_init(&ctx.save_lock, NULL);

    /* Use up to 4 concurrent batch builders in foreground (1 in background). */
    int nworkers = atomic_load_explicit(&g_pc.bg_mode, memory_order_acquire) ? 1 : 4;
    if ((uint32_t)nworkers * ctx.batch_sz > got) {
        nworkers = (int)((got + ctx.batch_sz - 1u) / ctx.batch_sz);
        if (nworkers < 1) nworkers = 1;
    }

    pthread_t th[4];
    int spawned = 0;
    for (int i = 0; i < nworkers; i++) {
        PipeWorkerArg *wa = (PipeWorkerArg *)malloc(sizeof *wa);
        if (!wa) break;
        wa->shared = &ctx;
        wa->worker_id = (uint32_t)i;
        if (pthread_create(&th[spawned], NULL, pipe_worker_fn, wa) == 0) spawned++;
        else free(wa);
    }
    for (int i = 0; i < spawned; i++) pthread_join(th[i], NULL);

    uint32_t ok_n = atomic_load_explicit(&ctx.total_ok, memory_order_relaxed);
    uint32_t fail_n = atomic_load_explicit(&ctx.total_fail, memory_order_relaxed);
    size_t wrote = 0;
    if (ok_n > 0) vk_pipeline_cache_save_checked(&wrote);
    vk_pipe_manifest_flush();
    PC_LOG("[precompile] Stage 2 pipelines: %u/%u built (%u failed), vk_pipelines=%.2f MiB in %.2f s (batch=%u, peak_rss=%u MiB)\n",
           ok_n, got, fail_n, wrote / 1048576.0, (pc_now_ns() - t0) / 1e9,
           ctx.batch_sz, atomic_load_explicit(&g_pc.peak_rss_mb, memory_order_relaxed));
    pthread_mutex_destroy(&ctx.save_lock);
    free(recs);
    free(indices);
}

/* ---- The effects' compute shaders (they move the particles), beside stage 1, which doesn't use the driver. The game asks for
 * one when its effect first shows, and on a Mali-G68 (r32p1) each takes 2-4 s in the driver: with one compile at a time
 * (vk_compile_lock.h) a draw's own build could wait behind it. Version 1.9.0 has 39 in its 866 effect archives: compiled here,
 * the most used first, they come out of the pipeline cache in 10 ms. Only with that lock, off by default
 * (LARECOMP_EFFECT_COMPUTE=0 / 1: off / on without it too). Once the game runs (Run in background) the rest is left for the
 * next start. */
extern bool vk_exec_precompile_compute(const uint8_t *code, uint32_t const_off, const uint32_t local[3]);

static bool pc_effect_compute_on(void) {
    const char *e = getenv("LARECOMP_EFFECT_COMPUTE");
    return (e && *e) ? atoi(e) != 0 : vk_compile_lock_on();
}
static bool effect_compute_stop(void) {
    return atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire) || atomic_load_explicit(&g_pc.bg_mode, memory_order_acquire);
}

static void *effect_compute_fn(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "pc-compute");
    uint64_t t0 = pc_now_ns();
    ModInfo mods[MODS_MAX];
    int nmods = mods_list(mods, MODS_MAX);
    char rom_path[512], why[128];
    bool is_dir = false;
    bool have_rom = resolve_romfs_path(g_pc.root, rom_path, sizeof rom_path, &is_dir);
    int rom_fd = (have_rom && !is_dir) ? open(rom_path, O_RDONLY) : -1;
    const char *aoc_path = fs_aoc_image();
    int aoc_fd = (aoc_path && *aoc_path) ? open(aoc_path, O_RDONLY) : -1;
    RomScanList list = {0};
    if (rom_fd >= 0) romfs_image_files(rom_fd, rom_target_cb, &list, why, sizeof why);
    list.scan_aoc = true;
    if (aoc_fd >= 0) romfs_image_files(aoc_fd, rom_target_cb, &list, why, sizeof why);

    RomfsComputeSet set = {0};
    for (uint32_t i = 0; i < list.neffects && !effect_compute_stop(); i++) {
        const RomTargetLoc *e = &list.effects[i];
        size_t sz = 0;
        uint8_t *d = read_layered_override(e->path, mods, nmods, &sz);
        if (!d) {
            d = pread_alloc_range(e->from_aoc ? aoc_fd : rom_fd, e->off, e->size);
            sz = d ? (size_t)e->size : 0;
        }
        romfs_scan_compute(d, sz, &set);
        free(d);
    }
    free(list.effects);
    if (rom_fd >= 0) close(rom_fd);
    if (aoc_fd >= 0) close(aoc_fd);
    romfs_compute_set_sort(&set);
    double scan_s = (pc_now_ns() - t0) / 1e9;

    atomic_store_explicit(&g_pc.cs_total, set.n, memory_order_release);
    uint32_t i = 0, built = 0;
    for (; i < set.n && !effect_compute_stop(); i++) {
        if (vk_exec_precompile_compute(set.v[i].code, set.v[i].const_off, set.v[i].local)) built++;
        atomic_fetch_add_explicit(&g_pc.cs_done, 1u, memory_order_relaxed);
        pc_update_rss();
    }
    if (i == set.n && (set.n || is_dir) && !effect_compute_stop()) {  /* (one try each, as the pipelines) */
        g_pc.cs_epoch = g_pc.env.driver_epoch;
        g_pc.cs_fp = g_pc.romfs_fp;
    }
    PC_LOG("[precompile] effects' compute shaders: %u/%u built in %.2f s (%.2f s looking for them, rss=%u MiB)%s\n",
           built, set.n, (pc_now_ns() - t0) / 1e9, scan_s, atomic_load_explicit(&g_pc.peak_rss_mb, memory_order_relaxed),
           g_pc.cs_epoch ? "" : ": the rest at the next start");
    romfs_compute_set_free(&set);
    return NULL;
}

/* The pack's housekeeping, after the player has gone on: at low priority, stopped by abort_flag, goes on next time. */
static void pc_maintain(void) {
    uint32_t tags[2];  /* this configuration and the one before (another driver): the rest of the pack goes */
    int nt = precompile_state_live_tags(pc_state_path(), g_pc.env.pack_tag, tags, 2);
    pc_bg_configure_thread();
    vk_shader_pack_maintain(tags, nt, &g_pc.abort_flag);
}

static void *maintain_fn(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "pc-tidy");
    pc_maintain();
    return NULL;
}

static void *precompile_coord_fn(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "pc-coord");
    vk_exec_prepare_maxwell_globals();
    pc_update_rss();
    pthread_t cs_th;
    bool cs_on = g_pc.need_cs && pthread_create(&cs_th, NULL, effect_compute_fn, NULL) == 0;
    if (cs_on && !g_pc.need_shaders) atomic_store_explicit(&g_pc.stage, PRECOMPILE_STAGE_EFFECT_SHADERS, memory_order_release);

    /* [prepare-id begin] */
    if (g_pc.need_shaders && !atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) {
        atomic_store_explicit(&g_pc.stage, PRECOMPILE_STAGE_SCANNING, memory_order_release);

        ModInfo mods[MODS_MAX];
        int nmods = mods_list(mods, MODS_MAX);
        char rom_path[512];
        bool is_dir = false;
        bool have_rom = resolve_romfs_path(g_pc.root, rom_path, sizeof rom_path, &is_dir);
        int rom_fd = (have_rom && !is_dir) ? open(rom_path, O_RDONLY) : -1;
        const char *aoc_path = fs_aoc_image();
        int aoc_fd = (aoc_path && *aoc_path) ? open(aoc_path, O_RDONLY) : -1;

        RomScanList list = {0};
        char why[128];
        if (rom_fd >= 0) {
            list.scan_aoc = false;
            romfs_image_files(rom_fd, rom_target_cb, &list, why, sizeof why);
        }
        if (aoc_fd >= 0) {
            list.scan_aoc = true;
            romfs_image_files(aoc_fd, rom_target_cb, &list, why, sizeof why);
        }

        /* ---- Stage 1a: Core world shaders (Bootup_Graphics.pack + TitleBG.pack/tera_resource) ---- */
        RomfsPairSet core_set;
        romfs_pair_set_init(&core_set);
        if (!atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) {
            size_t bsz = 0;
            uint8_t *bg = read_layered_override("Pack/Bootup_Graphics.pack", mods, nmods, &bsz);
            if (!bg && is_dir) {
                char p[640];
                snprintf(p, sizeof p, "%s/Pack/Bootup_Graphics.pack", rom_path);
                bg = read_host_file_alloc(p, &bsz);
            }
            if (!bg && list.has_bootup) {
                int sfd = list.bootup.from_aoc ? aoc_fd : rom_fd;
                bg = pread_alloc_range(sfd, list.bootup.off, list.bootup.size);
                bsz = bg ? (size_t)list.bootup.size : 0;
            }
            if (bg) {
                romfs_scan_blob(bg, bsz, 3, &core_set);
                free(bg);
            }
        }
        if (!atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) {
            size_t tsz = 0;
            uint8_t *tera = NULL;
            if (is_dir) {
                char p[640];
                snprintf(p, sizeof p, "%s/Pack/TitleBG.pack", rom_path);
                int tfd = open(p, O_RDONLY);
                struct stat st;
                if (tfd >= 0 && fstat(tfd, &st) == 0) {
                    tera = read_titlebg_tera_resource(tfd, 0, (uint64_t)st.st_size, mods, nmods, &tsz);
                    close(tfd);
                } else if (tfd >= 0) close(tfd);
            } else if (list.has_titlebg) {
                int sfd = list.titlebg.from_aoc ? aoc_fd : rom_fd;
                tera = read_titlebg_tera_resource(sfd, list.titlebg.off, list.titlebg.size, mods, nmods, &tsz);
            }
            if (tera) {
                romfs_scan_blob(tera, tsz, 3, &core_set);
                free(tera);
            }
        }

        PC_LOG("[precompile] Stage 1a scan: %u unique (VS,FS) pairs, %u blobs (bnsh=%u bahs=%u filtered=%u dedup=%u)\n",
               core_set.npairs, core_set.nblobs, core_set.n_bnsh, core_set.n_bahs,
               core_set.n_filtered, core_set.n_dedup_skips);

        atomic_store_explicit(&g_pc.shaders_total, core_set.npairs, memory_order_release);
        atomic_store_explicit(&g_pc.stage, PRECOMPILE_STAGE_CORE_SHADERS, memory_order_release);
        run_shader_stage(&core_set, "Stage 1a (Core world shaders)");
        romfs_pair_set_free(&core_set);

        /* ---- Stage 1b: Effect sesetlist archives (strictly AFTER Stage 1a core packs) ---- */
        if (g_pc.effects_on && list.neffects > 0 && !atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) {
            atomic_store_explicit(&g_pc.stage, PRECOMPILE_STAGE_EFFECT_SHADERS, memory_order_release);
            /* Stream in chunks of 96 Effect archives to keep peak RSS low. */
            const uint32_t chunk = 96u;
            for (uint32_t base_i = 0; base_i < list.neffects && !atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire); base_i += chunk) {
                RomfsPairSet eff_set;
                romfs_pair_set_init(&eff_set);
                uint32_t end_i = base_i + chunk;
                if (end_i > list.neffects) end_i = list.neffects;
                for (uint32_t ei = base_i; ei < end_i && !atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire); ei++) {
                    size_t esz = 0;
                    uint8_t *eb = read_layered_override(list.effects[ei].path, mods, nmods, &esz);
                    if (!eb) {
                        int sfd = list.effects[ei].from_aoc ? aoc_fd : rom_fd;
                        eb = pread_alloc_range(sfd, list.effects[ei].off, list.effects[ei].size);
                        esz = eb ? (size_t)list.effects[ei].size : 0;
                    }
                    if (eb) {
                        romfs_scan_blob(eb, esz, 2, &eff_set);
                        free(eb);
                    }
                }
                if (eff_set.npairs > 0) {
                    atomic_fetch_add_explicit(&g_pc.shaders_total, eff_set.npairs, memory_order_release);
                    run_shader_stage(&eff_set, "Stage 1b (Effect chunk)");
                }
                romfs_pair_set_free(&eff_set);
            }
        }

        free(list.effects);
        if (rom_fd >= 0) close(rom_fd);
        if (aoc_fd >= 0) close(aoc_fd);
    }
    /* [prepare-id end] */
    if (atomic_load_explicit(&g_pc.stale, memory_order_acquire)) {
        VkPrecompileEnv now;
        vk_exec_get_precompile_env(&now);
        shader_pack_set_tag(vk_shader_pack_global(), now.pack_tag);
        PC_LOG("[precompile] a graphics setting changed: the shaders for it are prepared at the next start\n");
    }

    if (cs_on) {  /* (stage 2 asks the driver too, which takes one at a time) */
        pthread_join(cs_th, NULL);
        if (atomic_load_explicit(&g_pc.cs_done, memory_order_relaxed)) vk_pipeline_cache_save_checked(NULL);
    }

    /* ---- Stage 2: Batched PipeKey Prewarm ---- */
    if (g_pc.need_pipes && !atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire)) {
        run_pipeline_stage();
    }

    if (!atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire) && g_pc.shaders_current &&
        !atomic_load_explicit(&g_pc.low_space, memory_order_acquire) && !atomic_load_explicit(&g_pc.stale, memory_order_acquire)) {
        PrecompileState st = {0};
        st.pack_tag = g_pc.env.pack_tag;
        st.pack_smeta = shader_pack_count_smeta_tag(vk_shader_pack_global(), st.pack_tag);
        st.romfs_fp = g_pc.romfs_fp;
        st.driver_epoch = g_pc.env.driver_epoch;
        st.cs_epoch = g_pc.cs_epoch;
        st.shaders_done = atomic_load_explicit(&g_pc.shaders_done, memory_order_relaxed);
        st.pipelines_done = atomic_load_explicit(&g_pc.pipes_done, memory_order_relaxed);
        mkdir("cache", 0755);
        precompile_state_save(pc_state_path(), &st);
        PC_LOG("[precompile] COMPLETE in %.2f s: shaders=%u/%u (cached=%u), pipes=%u/%u, peak_rss=%u MiB\n",
               (pc_now_ns() - atomic_load_explicit(&g_pc.start_ns, memory_order_relaxed)) / 1e9,
               st.shaders_done, atomic_load_explicit(&g_pc.shaders_total, memory_order_relaxed),
               atomic_load_explicit(&g_pc.shaders_cached, memory_order_relaxed),
               st.pipelines_done, atomic_load_explicit(&g_pc.pipes_total, memory_order_relaxed),
               atomic_load_explicit(&g_pc.peak_rss_mb, memory_order_relaxed));
    }

    atomic_store_explicit(&g_pc.stage, PRECOMPILE_STAGE_DONE, memory_order_release);
    atomic_store_explicit(&g_pc.done_flag, 1, memory_order_release);
    if (!atomic_load_explicit(&g_pc.abort_flag, memory_order_acquire) && !atomic_load_explicit(&g_pc.stale, memory_order_acquire))
        pc_maintain();
    return NULL;
}

/* Nothing to prepare, but files of the older cache to move: the same thread slot, already done for the launcher. */
static void pc_start_maintenance_locked(const VkPrecompileEnv *env) {
    if (!vk_shader_pack_global()) return;
    g_pc.env = *env;
    atomic_store_explicit(&g_pc.abort_flag, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.done_flag, 1, memory_order_release);
    g_pc.coord_running = pthread_create(&g_pc.coord_th, NULL, maintain_fn, NULL) == 0;
}

bool vk_precompile_begin(const char *root) {
    uint64_t t0 = pc_now_ns();
    pthread_mutex_lock(&g_pc.lock);
    if (g_pc.coord_running) {
        if (atomic_load_explicit(&g_pc.done_flag, memory_order_acquire)) {
            atomic_store_explicit(&g_pc.abort_flag, 1, memory_order_release);  /* (its housekeeping) */
            pthread_join(g_pc.coord_th, NULL);
            g_pc.coord_running = false;
        } else {
            pthread_mutex_unlock(&g_pc.lock);
            return true;
        }
    }

    VkPrecompileEnv env = {0};
    vk_exec_get_precompile_env(&env);
    bool effects_on = pc_effects_enabled();
    bool force = pc_force_enabled();
    uint64_t romfs_fp = compute_romfs_fingerprint(root, &env, effects_on);

    PipeManifest *pm = vk_pipe_manifest_global();
    uint32_t uncompiled_pipes = pm ? pipe_manifest_count_uncompiled(pm, env.pcache_empty || force) : 0;

    int spv_n = 0, fp16_n = 0, smeta_n = 0;
    vk_shader_pack_counts(&spv_n, &fp16_n, &smeta_n);
    ShaderPack *pk = vk_shader_pack_global();
    shader_pack_set_tag(pk, env.pack_tag);

    PrecompileState states[PRECOMPILE_STATE_MAX], saved = {0};
    int nstates = precompile_state_load_all(pc_state_path(), states, PRECOMPILE_STATE_MAX), at = 0;
    while (at < nstates && states[at].romfs_fp != romfs_fp) at++;
    bool have_state = at < nstates;
    if (have_state) saved = states[at];
    uint32_t tagged = shader_pack_count_smeta_tag(pk, env.pack_tag);
    bool pack_populated = spv_n > 0 && tagged > 0 && tagged >= saved.pack_smeta;
    bool shaders_up_to_date = have_state && pack_populated;
    if (shaders_up_to_date && at > 0) precompile_state_save(pc_state_path(), &saved);  /* (back to it: the last used again) */

    bool need_shaders = force || !shaders_up_to_date;
    uint64_t avail = shader_pack_free_bytes(pk);
    if (need_shaders && !force && avail < pc_space_floor() + (256ull << 20)) {
        PC_LOG("[precompile] only %llu MiB of storage free: the shaders come while playing\n", (unsigned long long)(avail >> 20));
        need_shaders = false;
    }
    bool need_pipes = (uncompiled_pipes > 0);
    uint32_t cs_epoch = have_state && !force && (!env.pcache_empty || g_pc.cs_fp == romfs_fp) ? saved.cs_epoch : 0u;
    bool need_cs = effects_on && cs_epoch != env.driver_epoch && (need_shaders || shaders_up_to_date) &&
                   avail >= pc_space_floor() && pc_effect_compute_on();

    if (!force && have_state && !need_cs &&
        precompile_state_matches(&saved, romfs_fp, env.driver_epoch, env.pcache_empty, uncompiled_pipes) &&
        pack_populated) {
        double ms = (pc_now_ns() - t0) / 1e6;
        PC_LOG("[precompile] fast-skip in %.2f ms (fp=%016llx epoch=%08x spv=%d smeta=%d uncompiled_pipes=0)\n",
               ms, (unsigned long long)romfs_fp, env.driver_epoch, spv_n, smeta_n);
        pc_start_maintenance_locked(&env);
        pthread_mutex_unlock(&g_pc.lock);
        return false;
    }
    if (!need_shaders && !need_pipes && !need_cs) {
        /* Update state file cleanly if driver_epoch changed with 0 uncompiled pipes (e.g. empty manifest). */
        if (shaders_up_to_date) {
            saved.driver_epoch = env.driver_epoch;
            precompile_state_save(pc_state_path(), &saved);
        }
        double ms = (pc_now_ns() - t0) / 1e6;
        PC_LOG("[precompile] fast-skip in %.2f ms (shaders %s, 0 pending pipes)\n", ms, shaders_up_to_date ? "current" : "not prepared");
        pc_start_maintenance_locked(&env);
        pthread_mutex_unlock(&g_pc.lock);
        return false;
    }

    snprintf(g_pc.root, sizeof g_pc.root, "%s", root ? root : "extracted");
    g_pc.env = env;
    g_pc.romfs_fp = romfs_fp;
    g_pc.effects_on = effects_on;
    g_pc.force_run = force;
    g_pc.need_shaders = need_shaders;
    g_pc.need_pipes = need_pipes;
    g_pc.need_cs = need_cs;
    g_pc.cs_epoch = need_cs ? 0u : cs_epoch;
    g_pc.shaders_current = need_shaders || shaders_up_to_date;
    atomic_store_explicit(&g_pc.low_space, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.stale, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.start_ns, t0, memory_order_release);

    atomic_store_explicit(&g_pc.stage, PRECOMPILE_STAGE_SCANNING, memory_order_relaxed);
    atomic_store_explicit(&g_pc.shaders_done, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.shaders_total, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.shaders_cached, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.cs_done, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.cs_total, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.pipes_done, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.pipes_total, uncompiled_pipes, memory_order_relaxed);
    atomic_store_explicit(&g_pc.pipes_cached, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.peak_rss_mb, pc_read_rss_mb(), memory_order_relaxed);
    atomic_store_explicit(&g_pc.bg_mode, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.abort_flag, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pc.done_flag, 0, memory_order_release);

    if (pthread_create(&g_pc.coord_th, NULL, precompile_coord_fn, NULL) != 0) {
        pthread_mutex_unlock(&g_pc.lock);
        return false;
    }
    g_pc.coord_running = true;
    pthread_mutex_unlock(&g_pc.lock);
    PC_LOG("[precompile] started (need_shaders=%d need_pipes=%u need_compute=%d force=%d effects=%d fp=%016llx epoch=%08x)\n",
           need_shaders ? 1 : 0, uncompiled_pipes, need_cs ? 1 : 0, force ? 1 : 0, effects_on ? 1 : 0,
           (unsigned long long)romfs_fp, env.driver_epoch);
    return true;
}

void vk_precompile_get_progress(PrecompileProgress *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->stage = (PrecompileStage)atomic_load_explicit(&g_pc.stage, memory_order_acquire);
    out->shaders_done = atomic_load_explicit(&g_pc.shaders_done, memory_order_relaxed) +
                        atomic_load_explicit(&g_pc.cs_done, memory_order_relaxed);
    out->shaders_total = atomic_load_explicit(&g_pc.shaders_total, memory_order_relaxed) +
                         atomic_load_explicit(&g_pc.cs_total, memory_order_relaxed);
    out->shaders_cached = atomic_load_explicit(&g_pc.shaders_cached, memory_order_relaxed);
    out->pipes_done = atomic_load_explicit(&g_pc.pipes_done, memory_order_relaxed);
    out->pipes_total = atomic_load_explicit(&g_pc.pipes_total, memory_order_relaxed);
    out->pipes_cached = atomic_load_explicit(&g_pc.pipes_cached, memory_order_relaxed);
    out->peak_rss_mb = atomic_load_explicit(&g_pc.peak_rss_mb, memory_order_relaxed);
    out->background = atomic_load_explicit(&g_pc.bg_mode, memory_order_acquire) != 0;
    out->done = atomic_load_explicit(&g_pc.done_flag, memory_order_acquire) != 0;
    out->active = !out->done && out->stage != PRECOMPILE_STAGE_IDLE;
    uint64_t sns = atomic_load_explicit(&g_pc.start_ns, memory_order_acquire);
    if (sns) out->elapsed_ms = (uint32_t)((pc_now_ns() - sns) / 1000000ull);
}

void vk_precompile_detach_to_background(void) {
    if (atomic_exchange_explicit(&g_pc.bg_mode, 1, memory_order_acq_rel) == 0) {
        uint64_t sns = atomic_load_explicit(&g_pc.start_ns, memory_order_acquire);
        PC_LOG("[precompile] detached to background (shaders=%u/%u pipes=%u/%u elapsed=%u ms)\n",
               atomic_load_explicit(&g_pc.shaders_done, memory_order_relaxed),
               atomic_load_explicit(&g_pc.shaders_total, memory_order_relaxed),
               atomic_load_explicit(&g_pc.pipes_done, memory_order_relaxed),
               atomic_load_explicit(&g_pc.pipes_total, memory_order_relaxed),
               sns ? (uint32_t)((pc_now_ns() - sns) / 1000000ull) : 0u);
        vk_shader_pack_flush();
        vk_pipe_manifest_flush();
    }
}

void vk_precompile_stop_and_drain(void) {
    pthread_mutex_lock(&g_pc.lock);
    if (g_pc.coord_running) {
        atomic_store_explicit(&g_pc.abort_flag, 1, memory_order_release);
        pthread_t th = g_pc.coord_th;
        g_pc.coord_running = false;
        pthread_mutex_unlock(&g_pc.lock);
        pthread_join(th, NULL);
        vk_shader_pack_flush();
        vk_pipe_manifest_flush();
        return;
    }
    pthread_mutex_unlock(&g_pc.lock);
}

void vk_precompile_run_headless(const char *root) {
    if (!vk_precompile_enabled(true)) return;
    if (!vk_precompile_begin(root)) return;
    const char *skip_e = getenv("LARECOMP_PRECOMPILE_SKIP_MS");
    uint32_t skip_ms = (skip_e && *skip_e) ? (uint32_t)strtoul(skip_e, NULL, 10) : 0u;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) {
                vk_precompile_stop_and_drain();
                exit(0);
            }
        }
        PrecompileProgress pr;
        vk_precompile_get_progress(&pr);
        if (pr.done) break;
        if (skip_ms && pr.elapsed_ms >= skip_ms) {
            vk_precompile_detach_to_background();
            break;
        }
        SDL_Delay(16);
    }
}

#else

bool vk_precompile_enabled(bool headless) { (void)headless; return false; }
bool vk_precompile_begin(const char *root) { (void)root; return false; }
void vk_precompile_get_progress(PrecompileProgress *out) { if (out) memset(out, 0, sizeof *out); }
void vk_precompile_detach_to_background(void) {}
void vk_precompile_stop_and_drain(void) {}
void vk_precompile_run_headless(const char *root) { (void)root; }

#endif
