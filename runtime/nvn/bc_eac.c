// BC4 / BC5 -> EAC R11 / RG11 (bc_eac.h).
//
// A BC4 block is two 8-bit endpoints and a 3-bit index per texel into a palette of 8 values the endpoints decide: a
// ramp of 8 (r0 > r1) or a ramp of 6 plus the two extremes (r0 <= r1). An EAC R11 block is a base, a multiplier and
// one of 16 fixed tables of 8 modifiers, with a 3-bit index per texel too: 11-bit values base * 8 + 4 + modifier *
// multiplier * 8 (signed: base * 8 + modifier * multiplier * 8). So a block's EAC header depends only on its palette:
// it is fitted once per (r0, r1, which palette entries the block uses) and cached, and a block then costs a lookup and
// its 16 indices moved through a palette-index -> EAC-index map. The fit is a least-squares search over tables,
// multipliers near the span's and bases near the ends' alignment, on the exact (float) BC4 palette, which a GPU's own
// BC4 decode gives; R8 rounded it to 8 bits. Encoding per the Khronos data format spec (EAC); the decode the tests
// check against follows Mesa's (texcompress_etc.c).
#define _GNU_SOURCE
#include "bc_eac.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

static const int8_t eac_mod[16][8] = {
    {-3, -6, -9, -15, 2, 5, 8, 14}, {-3, -7, -10, -13, 2, 6, 9, 12}, {-2, -5, -8, -13, 1, 4, 7, 12},
    {-2, -4, -6, -13, 1, 3, 5, 12}, {-3, -6, -8, -12, 2, 5, 7, 11}, {-3, -7, -9, -11, 2, 6, 8, 10},
    {-4, -7, -8, -11, 3, 6, 7, 10}, {-3, -5, -8, -11, 2, 4, 7, 10}, {-2, -6, -8, -10, 1, 5, 7, 9},
    {-2, -5, -8, -10, 1, 4, 7, 9},  {-2, -4, -8, -10, 1, 3, 7, 9},  {-2, -5, -7, -10, 1, 4, 6, 9},
    {-3, -4, -7, -10, 2, 3, 6, 9},  {-1, -2, -3, -10, 0, 1, 2, 9},  {-4, -6, -8, -9, 3, 5, 7, 8},
    {-3, -5, -7, -9, 2, 4, 6, 8}};  // (in each, index 3 is the lowest modifier and 7 the highest)

// Cache: [signed][(r0 << 8 | r1) << 3 | kind] -> bit 63 set, base (bits 0-7), multiplier << 4 | table (8-15), the
// EAC index of each palette entry (3 bits each from bit 16). Kind: r0 > r1 - 1 when the block uses only the two
// endpoints, else 0; r0 <= r1 - bit 2: an entry of the ramp used, bit 0: the low extreme, bit 1: the high one. 4 MiB
// a sign, touched only as palettes come (zero pages until then).
static uint64_t g_cache[2][65536 * 8];
static uint64_t g_fits;       // every fit in this process
static uint64_t g_warm_fits;  // of those, the warm-up's (the uploads' own: g_fits - g_warm_fits)
static int g_warm_state;      // 0 not started, 1 running, 2 done (some table fitted), 3 done (both from their files)
static int g_warm_phase;      // while running: 1 unsigned, 2 signed (0 otherwise)

static inline int level(int base, int t, int m, int j, int sgn) {
    int mod = eac_mod[t][j];
    int v = base * 8 + (sgn ? 0 : 4) + (m ? mod * m * 8 : mod);
    int lo = sgn ? -1023 : 0, hi = sgn ? 1023 : 2047;
    return v < lo ? lo : v > hi ? hi : v;
}

// The squared error of the K values T against the levels base * 8 + rel (clamped), each to its nearest; a[k]: which
static double err_of(const double *T, int K, int base, const int *rel, int sgn, int *a) {
    int lo = sgn ? -1023 : 0, hi = sgn ? 1023 : 2047;
    double e = 0;
    for (int k = 0; k < K; k++) {
        double best = 1e300;
        for (int j = 0; j < 8; j++) {
            int v = base * 8 + rel[j];
            double d = T[k] - (v < lo ? lo : v > hi ? hi : v);
            d *= d;
            if (d < best) best = d, a[k] = j;
        }
        e += best;
    }
    return e;
}

// The palette in EAC units (unsigned: of 2047, signed: of 1023), as bcdec's precise BC4 decode orders it; true: the
// 8-value ramp (r0 > r1)
static bool palette(int r0, int r1, int sgn, double T[8]) {
    if (sgn) {
        r0 = (int8_t)r0, r1 = (int8_t)r1;
        if (r0 < -127) r0 = -127;  // (-128 decodes as -127)
        if (r1 < -127) r1 = -127;
    }
    double p[8] = {r0, r1};
    bool ramp8 = r0 > r1;
    if (ramp8) {
        for (int i = 2; i < 8; i++) p[i] = ((8 - i) * r0 + (i - 1) * (double)r1) / 7;
    } else {
        for (int i = 2; i < 6; i++) p[i] = ((6 - i) * r0 + (i - 1) * (double)r1) / 5;
        p[6] = sgn ? -127 : 0;
        p[7] = sgn ? 127 : 255;
    }
    double sc = sgn ? 1023.0 / 127 : 2047.0 / 255;
    for (int i = 0; i < 8; i++) T[i] = p[i] * sc;
    return ramp8;
}

static inline int iround(double v) { return (int)(v < 0 ? v - 0.5 : v + 0.5); }

// The EAC header (and the 8 entries' indices) closest to the K values F; all 8 entries mapped. For each table and the
// multipliers that fit the values' span (and, for 2-3 values, those that put two modifiers that far apart), the base
// is found as k-means finds a centre: the values to their nearest levels, the base their mean offset, again, then a
// step either side (clamping at the ends makes the mean only a start).
static uint64_t fit(const double *F, int K, const double *T, int sgn) {
    double lo = F[0], hi = F[0];
    for (int k = 1; k < K; k++) lo = F[k] < lo ? F[k] : lo, hi = F[k] > hi ? F[k] : hi;
    int bmin = sgn ? -127 : 0, bmax = sgn ? 127 : 255, a[8];
    double clo = sgn ? -1023 : 0, chi = sgn ? 1023 : 2047, span = hi - lo;
    bool edge = lo <= clo + 0.5 || hi >= chi - 0.5;  // (an extreme: a large multiplier clamps onto it exactly)
    double best = 1e300;
    int bb = 0, bt = 0, bm = 0;
    for (int t = 0; t < 16 && best > 1e-9; t++) {
        int mn = eac_mod[t][3], mx = eac_mod[t][7];
        bool seen[16] = {false};
        int ms[48], nm = 0, m0 = (int)(span / ((mx - mn) * 8.0));
#define ADD_M(v) do { int m_ = (v); if (m_ >= 0 && m_ <= 15 && !seen[m_]) seen[m_] = true, ms[nm++] = m_; } while (0)
        if (span <= 40) ADD_M(0);  // (multiplier 0: the modifiers unscaled, for near-flat blocks)
        for (int m = m0 - 1; m <= m0 + 2; m++)
            if (m >= 1) ADD_M(m);
        if (edge) ADD_M(15);
#undef ADD_M
        if (K <= 3 && span > 0)  // (few values: two modifiers placed on the lowest and highest directly)
            for (int i = 0; i < 8; i++)
                for (int j = 0; j < 8; j++) {
                    int d = eac_mod[t][j] - eac_mod[t][i];
                    if (d <= 0) continue;
                    for (int m = iround(span / (8.0 * d)), mm = m - 1; mm <= m + 1; mm++) {
                        if (mm < 1 || mm > 15) continue;
                        int rel[8];
                        for (int q = 0; q < 8; q++) rel[q] = (sgn ? 0 : 4) + eac_mod[t][q] * mm * 8;
                        int b = iround((lo - rel[i] + hi - rel[j]) / 16);
                        for (int nb = b - 1; nb <= b + 1; nb++) {
                            if (nb < bmin || nb > bmax) continue;
                            double e = err_of(F, K, nb, rel, sgn, a);
                            if (e < best) best = e, bb = nb, bt = t, bm = mm;
                        }
                    }
                }
        for (int i = 0; i < nm; i++) {
            int m = ms[i], rel[8];
            for (int j = 0; j < 8; j++) rel[j] = (sgn ? 0 : 4) + (m ? eac_mod[t][j] * m * 8 : eac_mod[t][j]);
            int b = iround((lo + hi - (rel[3] + rel[7])) / 16);
            b = b < bmin ? bmin : b > bmax ? bmax : b;
            double e = err_of(F, K, b, rel, sgn, a);
            for (int it = 0; it < 3; it++) {
                double s = 0;
                for (int k = 0; k < K; k++) s += F[k] - rel[a[k]];
                int nb = iround(s / K / 8);
                nb = nb < bmin ? bmin : nb > bmax ? bmax : nb;
                if (nb == b) break;
                double ne = err_of(F, K, nb, rel, sgn, a);
                if (ne >= e) break;
                b = nb, e = ne;
            }
            for (int dir = -1; dir <= 1; dir += 2) {
                int nb = b + dir;
                if (nb < bmin || nb > bmax) continue;
                double ne = err_of(F, K, nb, rel, sgn, a);
                if (ne < e) b = nb, e = ne;
            }
            if (e < best) best = e, bb = b, bt = t, bm = m;
        }
    }
    int L[8];
    for (int j = 0; j < 8; j++) L[j] = level(bb, bt, bm, j, sgn);
    uint64_t map = 0;
    for (int k = 0; k < 8; k++) {
        int bj = 0;
        double bd = 1e300;
        for (int j = 0; j < 8; j++) {
            double d = T[k] > L[j] ? T[k] - L[j] : L[j] - T[k];
            if (d < bd) bd = d, bj = j;
        }
        map |= (uint64_t)bj << (3 * k);
    }
    __atomic_fetch_add(&g_fits, 1, __ATOMIC_RELAXED);
    return 1ull << 63 | (uint8_t)bb | (uint64_t)(bm << 4 | bt) << 8 | map << 16;
}

static uint64_t compute(int r0, int r1, int sgn, int kind) {
    double T[8], F[8];
    int K = 0;
    if (palette(r0, r1, sgn, T)) {
        if (kind == 1) F[K++] = T[0], F[K++] = T[1];
        else for (int i = 0; i < 8; i++) F[K++] = T[i];
    } else {
        if (kind & 4)
            for (int i = 0; i < 6; i++) F[K++] = T[i];
        if (kind & 1) F[K++] = T[6];
        if (kind & 2) F[K++] = T[7];
    }
    return fit(F, K, T, sgn);
}

static inline void one(const uint8_t *in, uint8_t *out, int sgn) {
    uint64_t blk;
    memcpy(&blk, in, 8);  // (little-endian: the indices from bit 16, texel y * 4 + x at 3 * that)
    int r0 = in[0], r1 = in[1];
    uint64_t ix = blk >> 16;
    uint32_t used = 0;
    for (int i = 0; i < 16; i++) used |= 1u << (ix >> 3 * i & 7);
    int a0 = r0, a1 = r1;
    if (sgn) {
        a0 = (int8_t)r0, a1 = (int8_t)r1;
        if (a0 < -127) a0 = -127;
        if (a1 < -127) a1 = -127;
    }
    int kind = a0 > a1 ? (used & 0xFC) == 0 : (used & 0x3F ? 4 : 0) | (used >> 6 & 1) | (used >> 7 & 1) << 1;
    uint64_t *slot = &g_cache[sgn][(uint32_t)(r0 << 8 | r1) << 3 | (uint32_t)kind];
    uint64_t e = __atomic_load_n(slot, __ATOMIC_RELAXED);
    if (!(e >> 63)) {  // (threads racing here compute the same value)
        e = compute(r0, r1, sgn, kind);
        __atomic_store_n(slot, e, __ATOMIC_RELAXED);
    }
    // EAC's indices: a 48-bit big-endian number, texel (x, y) at bit ((3 - y) + (3 - x) * 4) * 3 - column-major from
    // the top, so shifted in column by column
    uint8_t mp[8];
    for (int k = 0; k < 8; k++) mp[k] = (uint8_t)(e >> (16 + 3 * k) & 7);
    uint64_t o = 0;
    for (int x = 0; x < 4; x++)
        for (int y = 0; y < 4; y++) o = o << 3 | mp[ix >> 3 * (4 * y + x) & 7];
    out[0] = (uint8_t)e;
    out[1] = (uint8_t)(e >> 8);
    for (int k = 0; k < 6; k++) out[2 + k] = (uint8_t)(o >> (40 - 8 * k));
}

void bc4_to_eac(const uint8_t *bc4, uint8_t *eac, uint64_t n, int is_signed) {
    int s = is_signed ? 1 : 0;
    for (uint64_t i = 0; i < n; i++) one(bc4 + 8 * i, eac + 8 * i, s);
}

void bc5_to_eac(const uint8_t *bc5, uint8_t *eac, uint64_t n, int is_signed) {
    int s = is_signed ? 1 : 0;
    for (uint64_t i = 0; i < n; i++) {
        one(bc5 + 16 * i, eac + 16 * i, s);
        one(bc5 + 16 * i + 8, eac + 16 * i + 8, s);
    }
}

uint64_t bc_eac_fits(void) { return __atomic_load_n(&g_fits, __ATOMIC_RELAXED); }
uint64_t bc_eac_warm_fits(void) { return __atomic_load_n(&g_warm_fits, __ATOMIC_RELAXED); }
int bc_eac_warm_state(void) { return __atomic_load_n(&g_warm_state, __ATOMIC_ACQUIRE); }
int bc_eac_warm_phase(void) { return __atomic_load_n(&g_warm_phase, __ATOMIC_ACQUIRE); }
uint64_t bc_eac_fit_uncached(int r0, int r1, int is_signed, int kind) { return compute(r0, r1, is_signed ? 1 : 0, kind); }
const uint64_t *bc_eac_table(int is_signed) { return g_cache[is_signed ? 1 : 0]; }
void bc_eac_test_reset(void) {
    memset(g_cache, 0, sizeof g_cache);
    g_fits = g_warm_fits = 0;
    g_warm_state = g_warm_phase = 0;
}

// Warm-up. A fit costs ~57 us on the test phone's A78 and a texture level with many new palettes took 75-103 ms to
// convert (a hitch while walking; a session fits ~40,000), so a low-priority thread fills every palette that can
// occur, and each table is kept in a file so that is paid once an install. The fit is deterministic, so what the
// thread stores is what an upload would have stored, and the two race safely (as in one()). Unsigned first (BC4 / BC5
// UNORM are most of the textures), then signed (the Great Sky Island has BC5 SNORM ones). Bump FIT_VERSION whenever
// fit() or palette() changes a result, so old files are dropped.
enum { FIT_VERSION = 1, FILE_VERSION = 1, FILE_COMPLETE = 1 };
#define CACHE_ENTRIES (65536 * 8)
#define CACHE_MAGIC_U 0x41454342u  // "BCEA"
#define CACHE_MAGIC_S 0x53454342u  // "BCES": a signed file never loads as unsigned, nor the other way
typedef struct { uint32_t magic, file_version, fit_version, flags; uint64_t entries, checksum; } CacheHead;

static uint64_t checksum(const uint64_t *t) {  // (FNV-1a over the words: a torn or edited file is not trusted)
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < CACHE_ENTRIES; i++) h = (h ^ t[i]) * 1099511628211ull;
    return h;
}

// Writes the unsigned (is_signed 0) or signed table to path (a temporary name first, then renamed: a half-written
// file never has the name)
int bc_eac_cache_save(const char *path, int is_signed) {
    int s = is_signed ? 1 : 0;
    char tmp[512];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return 0;
    uint64_t *snap = malloc(sizeof(uint64_t) * CACHE_ENTRIES);
    if (!snap) return 0;
    for (int i = 0; i < CACHE_ENTRIES; i++) snap[i] = __atomic_load_n(&g_cache[s][i], __ATOMIC_RELAXED);
    CacheHead hd = {s ? CACHE_MAGIC_S : CACHE_MAGIC_U, FILE_VERSION, FIT_VERSION, FILE_COMPLETE, CACHE_ENTRIES, checksum(snap)};
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(&hd, sizeof hd, 1, f) == 1 && fwrite(snap, sizeof(uint64_t), CACHE_ENTRIES, f) == CACHE_ENTRIES;
    if (f && fclose(f) != 0) ok = 0;
    free(snap);
    if (ok && rename(tmp, path) != 0) {
#ifdef _WIN32
        remove(path);  // (rename does not replace there)
        ok = rename(tmp, path) == 0;
#else
        ok = 0;
#endif
    }
    if (!ok) remove(tmp);
    return ok;
}

// Loads path into the unsigned / signed table (only the entries not there yet) when it is complete, of this sign, file
// format and fit version and its checksum holds; true then
int bc_eac_cache_load(const char *path, int is_signed) {
    int s = is_signed ? 1 : 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    CacheHead hd;
    uint64_t *buf = NULL;
    int ok = fread(&hd, sizeof hd, 1, f) == 1 && hd.magic == (s ? CACHE_MAGIC_S : CACHE_MAGIC_U) &&
             hd.file_version == FILE_VERSION && hd.fit_version == FIT_VERSION && (hd.flags & FILE_COMPLETE) &&
             hd.entries == CACHE_ENTRIES;
    if (ok) {
        buf = malloc(sizeof(uint64_t) * CACHE_ENTRIES);
        ok = buf && fread(buf, sizeof(uint64_t), CACHE_ENTRIES, f) == CACHE_ENTRIES && checksum(buf) == hd.checksum;
    }
    fclose(f);
    if (ok)
        for (int i = 0; i < CACHE_ENTRIES; i++)
            if ((buf[i] >> 63) && !(__atomic_load_n(&g_cache[s][i], __ATOMIC_RELAXED) >> 63))
                __atomic_store_n(&g_cache[s][i], buf[i], __ATOMIC_RELAXED);
    free(buf);
    return ok;
}

// Every (r0, r1, kind) one() can ask for, by the raw endpoint bytes it keys on: with the endpoints in order (signed:
// as int8, -128 as -127, so several bytes share an order) r0 > r1: only the endpoints (1) or all 8 (0); r0 <= r1: any
// non-empty combination (4: a ramp entry, 1: low extreme, 2: high extreme). Entries already there are left alone.
static void warm_fill(int sgn) {
    for (int r0 = 0; r0 < 256; r0++)
        for (int r1 = 0; r1 < 256; r1++) {
            int a0 = r0, a1 = r1;
            if (sgn) {
                a0 = (int8_t)r0, a1 = (int8_t)r1;
                if (a0 < -127) a0 = -127;
                if (a1 < -127) a1 = -127;
            }
            int k0 = a0 > a1 ? 0 : 1, k1 = a0 > a1 ? 1 : 7;
            for (int kind = k0; kind <= k1; kind++) {
                uint64_t *slot = &g_cache[sgn][(uint32_t)(r0 << 8 | r1) << 3 | (uint32_t)kind];
                if (__atomic_load_n(slot, __ATOMIC_RELAXED) >> 63) continue;
                __atomic_store_n(slot, compute(r0, r1, sgn, kind), __ATOMIC_RELAXED);
                __atomic_fetch_add(&g_warm_fits, 1, __ATOMIC_RELAXED);
            }
        }
}

// One table: the file if it is good, else the fill and then the file. true: from the file
static int warm_table(const char *path, int sgn) {
    if (path && bc_eac_cache_load(path, sgn)) return 1;
    warm_fill(sgn);
    if (path) {
        char dir[512];
        snprintf(dir, sizeof dir, "%s", path);
        char *sl = strrchr(dir, '/');
        if (sl) *sl = 0, mkdir(dir, 0755);  // (exists already: fine)
        bc_eac_cache_save(path, sgn);
    }
    return 0;
}

// The whole warm-up on this thread, unsigned then signed. true: both from their files
int bc_eac_warmup_run(const char *unsigned_path, const char *signed_path) {
    __atomic_store_n(&g_warm_state, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_warm_phase, 1, __ATOMIC_RELEASE);
    int lu = warm_table(unsigned_path, 0);
    __atomic_store_n(&g_warm_phase, 2, __ATOMIC_RELEASE);
    int ls = warm_table(signed_path, 1);
    __atomic_store_n(&g_warm_phase, 0, __ATOMIC_RELEASE);
    int both = lu && ls;
    __atomic_store_n(&g_warm_state, both ? 3 : 2, __ATOMIC_RELEASE);
    return both;
}

static void *warm_thread(void *arg) {
    (void)arg;
#ifdef __linux__
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);  // (nice: the render and upload threads come first)
#endif
    bc_eac_warmup_run("cache/bc_eac_unorm.bin", "cache/bc_eac_snorm.bin");
    return NULL;
}

void bc_eac_warmup_start(void) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_warm_state, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    pthread_t t;
    if (pthread_create(&t, NULL, warm_thread, NULL) == 0) pthread_detach(t);
    else __atomic_store_n(&g_warm_state, 0, __ATOMIC_RELEASE);  // (no thread: the uploads fit as before)
}
