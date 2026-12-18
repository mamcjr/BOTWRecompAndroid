// LARECOMP_TEXTURE_TRACE's accounting (runtime/nvn/vulkan/texture_trace.h) without a GPU: uploads add traffic but not
// residency, retired images stay in flight until freed, counters return to their level, the tables' order.
//   tools/test_android_runtime.ps1 (on a phone), or on a host with the Vulkan headers:
//   cc -std=gnu11 -Wall -Wextra -Iruntime/nvn/vulkan tools/test_texture_trace.c -o test_texture_trace && ./test_texture_trace
#include <vulkan/vulkan_core.h>
#include "../runtime/nvn/vulkan/texture_trace.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char out[64][320];
static int nout;
static void emit(void *ctx, const char *line) {
    (void)ctx;
    if (nout < 64) snprintf(out[nout++], sizeof out[0], "%s", line);
}
static int find_line(const char *needle) {
    for (int i = 0; i < nout; i++) if (strstr(out[i], needle)) return i;
    return -1;
}

static TtState S;  // (large: static)

int main(void) {
    TtState *s = &S;
    int bc7 = tt_row(s, 0x4f, VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_R8G8B8A8_SRGB, TT_BC_EXPAND);
    int bc1 = tt_row(s, 0x42, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, TT_BC1_ASTC);
    int sh = tt_row(s, 0x4f, VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_R32G32B32A32_UINT, TT_SHADOW);
    CHECK(tt_row(s, 0x4f, VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_R8G8B8A8_SRGB, TT_BC_EXPAND) == bc7, "the same pair is the same row");
    CHECK(tt_row(s, 0x4f, VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_R8G8B8A8_SRGB, TT_BC_NATIVE) != bc7, "another kind is another row");
    static int A, B, C, D;  // (allocation handles: their addresses)

    // residency: create, re-upload, retire, free
    tt_alloc(s, &A, bc7, 4 << 20, 1 << 20);
    tt_alloc(s, &B, bc1, 2 << 20, 1 << 20);
    tt_alloc(s, &C, sh, 1 << 20, 0);
    CHECK(s->live == 7u << 20 && s->peak == 7u << 20 && s->images == 3, "three images: live %llu", (unsigned long long)s->live);
    for (int i = 0; i < 3; i++) tt_upload(s, bc7, 4096, 65536, 262144, 1000000);
    CHECK(s->live == 7u << 20 && s->images == 3, "re-uploads leave residency alone");
    CHECK(s->row[bc7].levels == 3 && s->row[bc7].staging == 3 * 262144 && s->row[bc7].max_ns == 1000000, "uploads add traffic");
    tt_retire(s, &A);
    CHECK(s->live == 3u << 20 && s->retired == 4u << 20 && s->row[bc7].retired == 4u << 20 && s->images == 2,
          "retired: in flight, not live (live %llu retired %llu)", (unsigned long long)s->live, (unsigned long long)s->retired);
    tt_retire(s, &A);
    CHECK(s->retired == 4u << 20, "retiring twice counts once");
    tt_free(s, &A);
    CHECK(s->retired == 0 && s->row[bc7].retired == 0 && s->row[bc7].freed == 1 && s->peak == 7u << 20, "freed: gone, the peak stays");
    tt_free(s, &B);  // (freed without a retire: the device's teardown)
    CHECK(s->live == 1u << 20 && s->retired == 0 && s->images == 1, "freed directly");
    tt_retire(s, &D);
    tt_free(s, &D);
    CHECK(s->untracked == 2 && s->live == 1u << 20, "an allocation never seen made is not counted");
    tt_alloc(s, &D, bc1, 100, 50);
    tt_alloc(s, &D, bc1, 300, 150);  // (the handle again without a free)
    CHECK(s->row[bc1].live == 300 && s->row[bc1].images == 1, "a reused handle replaces (live %llu)", (unsigned long long)s->row[bc1].live);
    tt_free(s, &D);

    // many: the table grows; all of them back to the level before
    static char many[20000];
    uint64_t before = s->live, before_images = s->images;
    for (int i = 0; i < 20000; i++) tt_alloc(s, &many[i], i & 1 ? bc1 : bc7, 1000 + i, 10);
    CHECK(s->images == before_images + 20000, "20000 images live (%llu)", (unsigned long long)s->images);
    for (int i = 0; i < 20000; i += 2) tt_retire(s, &many[i]);
    for (int i = 0; i < 20000; i++) tt_free(s, &many[i]);
    CHECK(s->live == before && s->retired == 0 && s->images == before_images && s->untracked == 2,
          "back to the level before: live %llu retired %llu images %llu", (unsigned long long)s->live,
          (unsigned long long)s->retired, (unsigned long long)s->images);
    CHECK(s->row[bc7].live == 0 && s->row[bc1].live == 0 && s->row[sh].live == 1u << 20, "rows back to their level");

    // windows: the first only starts one
    tt_window(s, 1000000000ull, 100, emit, NULL);
    CHECK(nout == 0, "the first call starts a window");
    tt_alloc(s, &A, bc7, 8 << 20, 2 << 20);
    tt_upload(s, bc1, 10, 80, 160, 7000000);  // (bc7's three above are in this first window too: 5 ms with the next)
    tt_upload(s, bc7, 10, 160, 640, 2000000);
    tt_window(s, 3000000000ull, 160, emit, NULL);
    int res = find_line("residency: live"), l1 = find_line("live     8.00MiB"), l2 = find_line("live     1.00MiB");
    CHECK(res == 0 && strstr(out[res], "window 2.00s 60 frames"), "residency line: %s", res >= 0 ? out[res] : "none");
    CHECK(l1 > res && l2 > l1, "rows by live memory (%d %d)", l1, l2);
    CHECK(l1 > 0 && strstr(out[l1], "x4.00") && strstr(out[l1], "BC7_SRGB_BLOCK -> R8G8B8A8_SRGB"), "expansion and pair: %s", l1 > 0 ? out[l1] : "");
    int c0 = find_line("uploads by CPU time: 5 levels"), c1 = find_line("cpu    7.000ms"), c2 = find_line("cpu    5.000ms");
    CHECK(c0 > 0 && c1 > c0 && c2 > c1, "rows by CPU time (%d %d %d)", c0, c1, c2);
    CHECK(c1 > 0 && strstr(out[c1], "bc1-astc") && strstr(out[c1], "ASTC_4x4_UNORM_BLOCK"), "kind and target: %s", c1 > 0 ? out[c1] : "");
    int q = find_line("bc-shadow: 0 resolves");
    CHECK(q > 0 && strstr(out[q], "windows without one 1 of 1"), "a quiet window: %s", q > 0 ? out[q] : "none");
    CHECK(s->row[bc7].levels == 0 && s->row[bc1].cpu_ns == 0, "uploads reset with the window");

    // shadow resolves: two in frame 170, one in 171
    nout = 0;
    tt_shadow(s, sh, 170, 2, 1, 4096, 16384, 3000000, 400000, 100000);
    tt_shadow(s, sh, 170, 1, 1, 4096, 16384, 2000000, 400000, 100000);
    tt_shadow(s, sh, 171, 3, 2, 8192, 32768, 1000000, 800000, 200000);
    tt_window(s, 5000000000ull, 220, emit, NULL);
    q = find_line("bc-shadow: 3 resolves in 2 of 60 frames");
    CHECK(q > 0, "resolves and frames: %s", q > 0 ? out[q] : "none");
    CHECK(q > 0 && strstr(out[q], "6 slices 4 levels") && strstr(out[q], "wait 6.000ms (max 3.000ms, frame max 5.000ms, 0.100ms a frame)") &&
          strstr(out[q], "decode 1.600ms, record 0.400ms") && strstr(out[q], "windows without one 1 of 2"),
          "shadow totals: %s", q > 0 ? out[q] : "");
    int sr = find_line("shadow 3 resolves wait 6.000ms (max 3.000ms)");
    CHECK(sr > q, "per format: %s", sr > 0 ? out[sr] : "none");
    nout = 0;
    tt_window(s, 7000000000ull, 280, emit, NULL);
    q = find_line("bc-shadow: 0 resolves");
    CHECK(q > 0 && strstr(out[q], "frame max 0.000ms") && strstr(out[q], "windows without one 2 of 3"), "reset after: %s", q > 0 ? out[q] : "");

    // rows past the table: "other"
    int last = -1;
    for (uint32_t f = 0; f < 400; f++) last = tt_row(s, 0x1000 + f, 37, 37, TT_NATIVE);
    CHECK(last == TT_MAX_ROWS - 1 && s->nrow == TT_MAX_ROWS - 1, "past the table: the last row (%d, %d rows)", last, s->nrow);
    tt_upload(s, last, 1, 1, 1, 1);
    nout = 0;
    tt_window(s, 9000000000ull, 300, emit, NULL);
    CHECK(find_line("other") > 0, "the other row shows");
    {   // format names: ASTC by block size, unknown ones by number
        char buf[32];
        CHECK(!strcmp(tt_vk_name(VK_FORMAT_ASTC_8x6_SRGB_BLOCK, buf, sizeof buf), "ASTC_8x6_SRGB_BLOCK"), "ASTC 8x6 sRGB: %s", buf);
        CHECK(!strcmp(tt_vk_name(VK_FORMAT_ASTC_12x12_UNORM_BLOCK, buf, sizeof buf), "ASTC_12x12_UNORM_BLOCK"), "ASTC 12x12: %s", buf);
        CHECK(!strcmp(tt_vk_name(VK_FORMAT_R32G32_UINT, buf, sizeof buf), "R32G32_UINT"), "R32G32_UINT: %s", tt_vk_name(VK_FORMAT_R32G32_UINT, buf, sizeof buf));
        CHECK(!strcmp(tt_vk_name(1000, buf, sizeof buf), "vk1000"), "unknown: %s", buf);
    }
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "ok", checks, fails);
    return fails ? 1 : 0;
}
