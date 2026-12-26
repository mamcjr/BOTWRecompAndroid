// Unit tests for AFBC-safe pre-upscale Morphological Silhouette Edge AA (edge_aa.h).
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvn/vulkan/edge_aa.h"

static void fill_img(EaaVec4 *img, int w, int h, EaaVec4 c) {
    for (int i = 0; i < w * h; i++) img[i] = c;
}

static bool vec_eq(EaaVec4 a, EaaVec4 b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static void test_low_contrast_texture_invariance(void) {
    const int W = 32, H = 32;
    EaaVec4 img[W * H];
    // Subtle noisy bark/brick micro-texture enhanced by Mip LOD -0.585 (delta <= 0.08)
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            float v = 0.45f + ((x ^ y) & 1 ? 0.03f : -0.03f) + ((x % 3 == 0) ? 0.02f : 0.0f);
            img[y * W + x] = (EaaVec4){v, v * 0.9f, v * 0.8f, 1.0f};
        }
    }
    for (int y = 1; y < H - 1; y++) {
        for (int x = 1; x < W - 1; x++) {
            EaaVec4 out_sdr = eaa_filter_pixel(img, W, H, x, y, 0.0f);
            assert(vec_eq(out_sdr, img[y * W + x]));
            EaaVec4 out_hdr = eaa_filter_pixel(img, W, H, x, y, 140.0f / 10000.0f);
            assert(vec_eq(out_hdr, img[y * W + x]));
        }
    }
}

static void test_isolated_1px_and_2x2_ember_preservation(void) {
    const int W = 32, H = 32;
    EaaVec4 img[W * H];
    fill_img(img, W, H, (EaaVec4){0.02f, 0.02f, 0.03f, 1.0f});

    // 1x1 bright ember at (8, 8)
    img[8 * W + 8] = (EaaVec4){4.0f, 1.5f, 0.2f, 1.0f};
    // 2x2 bright ember at (20..21, 20..21)
    img[20 * W + 20] = (EaaVec4){5.0f, 2.0f, 0.3f, 1.0f};
    img[20 * W + 21] = (EaaVec4){5.0f, 2.0f, 0.3f, 1.0f};
    img[21 * W + 20] = (EaaVec4){5.0f, 2.0f, 0.3f, 1.0f};
    img[21 * W + 21] = (EaaVec4){5.0f, 2.0f, 0.3f, 1.0f};

    float pq_scale = 140.0f / 10000.0f;
    // Both 1x1 center & neighbors AND 2x2 U-shape ember pixels & surroundings must be bit-identical
    for (int y = 5; y <= 11; y++) {
        for (int x = 5; x <= 11; x++) {
            assert(vec_eq(eaa_filter_pixel(img, W, H, x, y, pq_scale), img[y * W + x]));
            assert(vec_eq(eaa_filter_pixel(img, W, H, x, y, 0.0f), img[y * W + x]));
        }
    }
    for (int y = 17; y <= 24; y++) {
        for (int x = 17; x <= 24; x++) {
            assert(vec_eq(eaa_filter_pixel(img, W, H, x, y, pq_scale), img[y * W + x]));
            assert(vec_eq(eaa_filter_pixel(img, W, H, x, y, 0.0f), img[y * W + x]));
        }
    }
}

static void test_axis_aligned_straight_edge_preserved(void) {
    const int W = 32, H = 32;
    EaaVec4 img[W * H];
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            img[y * W + x] = (x < 16) ? (EaaVec4){0.1f, 0.1f, 0.1f, 1.0f} : (EaaVec4){0.9f, 0.9f, 0.9f, 1.0f};
        }
    }
    for (int y = 2; y < H - 2; y++) {
        for (int x = 2; x < W - 2; x++) {
            assert(vec_eq(eaa_filter_pixel(img, W, H, x, y, 0.0f), img[y * W + x]));
        }
    }
}

static void test_diagonal_and_sloped_silhouette_smoothing(void) {
    const int W = 32, H = 32;
    EaaVec4 img[W * H];
    // 1:3 sloped edge across center: y >= 8 + x/3
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            bool fg = (y * 3 >= 24 + x);
            img[y * W + x] = fg ? (EaaVec4){0.08f, 0.08f, 0.10f, 1.0f} : (EaaVec4){0.85f, 0.90f, 0.95f, 1.0f};
        }
    }
    int blended = 0;
    for (int y = 6; y < 22; y++) {
        for (int x = 2; x < W - 2; x++) {
            EaaVec4 out = eaa_filter_pixel(img, W, H, x, y, 0.0f);
            if (!vec_eq(out, img[y * W + x])) {
                // Output must stay strictly between dark and bright endpoints and preserve alpha
                assert(out.r > 0.08f && out.r < 0.85f);
                assert(out.a == img[y * W + x].a);
                blended++;
            }
        }
    }
    assert(blended >= 12);

    // 45-degree diagonal silhouette
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            img[y * W + x] = (x + y >= 31) ? (EaaVec4){0.05f, 0.05f, 0.05f, 0.5f} : (EaaVec4){0.95f, 0.95f, 0.95f, 0.5f};
        }
    }
    int diag_blended = 0;
    for (int y = 4; y < H - 4; y++) {
        EaaVec4 out = eaa_filter_pixel(img, W, H, 31 - y, y, 0.0f);
        if (!vec_eq(out, img[y * W + (31 - y)])) {
            assert(out.r > 0.05f && out.r < 0.95f);
            assert(out.a == 0.5f);
            diag_blended++;
        }
    }
    assert(diag_blended >= 16);
}

static void test_hdr_karis_bright_fringe_suppression(void) {
    const int W = 32, H = 32;
    EaaVec4 img[W * H];
    // Simulate Eldin volcanic cannon/rock (dark iron L=0.03) against intense lava/sky (L=4.0+ linear)
    EaaVec4 dark = {0.03f, 0.03f, 0.03f, 1.0f};
    EaaVec4 lava = {4.50f, 3.80f, 3.00f, 1.0f};  // linear luma ~ 3.89
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            bool is_dark = (y * 2 >= 18 + x);
            img[y * W + x] = is_dark ? dark : lava;
        }
    }
    float pq_scale = 140.0f / 10000.0f;
    // Check dark silhouette stair-step pixel at corner (x=12, y=15: dark above-left vs lava)
    // Wait: y*2 >= 18+x: at x=12, y=15 -> 30 >= 30 (dark), y=14 -> 28 < 30 (lava), x=11 y=14 -> 28 < 29 (lava), x=13 y=15 -> 30 < 31 (lava)!
    EaaVec4 out = eaa_filter_pixel(img, W, H, 12, 15, pq_scale);
    float out_lin_luma = 0.2126f * out.r + 0.7152f * out.g + 0.0722f * out.b;
    // Unweighted mix(0.03, 3.89, 0.40) would be ~1.57 (blinding halo!). Karis 1/(1+luma) keeps it <= 0.80.
    assert(out_lin_luma > 0.05f);
    assert(out_lin_luma < 0.80f);
    // And interior dark silhouette pixels (far from edge) remain bit-identical
    assert(vec_eq(eaa_filter_pixel(img, W, H, 8, 22, pq_scale), dark));
    assert(vec_eq(eaa_filter_pixel(img, W, H, 20, 6, pq_scale), lava));
}

int main(void) {
    test_low_contrast_texture_invariance();
    test_isolated_1px_and_2x2_ember_preservation();
    test_axis_aligned_straight_edge_preserved();
    test_diagonal_and_sloped_silhouette_smoothing();
    test_hdr_karis_bright_fringe_suppression();
    printf("PASS test_edge_aa (all assertions)\n");
    return 0;
}
