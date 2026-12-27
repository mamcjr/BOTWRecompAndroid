#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "../runtime/nvn/vulkan/device_compat.h"
#include "../runtime/nvn/vulkan/hdr_tonemap.h"

static float clampf_(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
static float mixf_(float a, float b, float t) { return a + (b - a) * t; }
static float smoothstep_(float e0, float e1, float x) {
    float t = clampf_((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static float pq_luma(const float c[3]) {
    return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
}

static float pq_luma1(const float c[3], float pq_scale) {
    float r = c[0] > 0.0f ? c[0] : 0.0f;
    float g = c[1] > 0.0f ? c[1] : 0.0f;
    float b = c[2] > 0.0f ? c[2] : 0.0f;
    float l = 0.299f * r + 0.587f * g + 0.114f * b;
    return pq_scale > 0.0f ? vk_hdr_sgsr_luma_fwd(l, pq_scale) : l;
}

static float fast_lanczos2(float x) {
    float wA = x - 4.0f;
    float wB = x * wA - wA;
    wA *= wA;
    return wB * wA;
}

static void weight_y(float dx, float dy, float c, float std, float *ax, float *ay) {
    float x = (dx * dx + dy * dy) * 0.55f + clampf_(fabsf(c) * std, 0.0f, 1.0f);
    if (x > 4.0f) x = 4.0f;
    float w = fast_lanczos2(x);
    *ax += w;
    *ay += w * c;
}

// Reference implementation matching optimized scalar-PQ sgsr1.frag.
static void ref_sgsr1_pixel(const float img[6][6][3], int w, int h, float fx, float fy, float sharp_cfg,
                            float pq_scale, bool enable_guard, float out[3], bool *edge_hit, float *eff_sharp) {
    int i0 = (int)floorf(fx), j0 = (int)floorf(fy);
    float px = fx - (float)i0, py = fy - (float)j0;
    float p00[3], p10[3], p01[3], p11[3];
    int xs[4] = {i0, i0 + 1, i0, i0 + 1};
    int ys[4] = {j0, j0, j0 + 1, j0 + 1};
    float *dst4[4] = {p00, p10, p01, p11};
    for (int k = 0; k < 4; k++) {
        int ix = xs[k] < 0 ? 0 : xs[k] >= w ? w - 1 : xs[k];
        int iy = ys[k] < 0 ? 0 : ys[k] >= h ? h - 1 : ys[k];
        for (int c = 0; c < 3; c++) {
            float v = img[iy][ix][c];
            dst4[k][c] = pq_scale > 0.0f ? fmaxf(v, 0.0f) : v;
        }
    }
    float col[3];
    for (int c = 0; c < 3; c++) {
        float t0 = mixf_(p00[c], p10[c], px);
        float t1 = mixf_(p01[c], p11[c], px);
        col[c] = mixf_(t0, t1, py);
    }
    float l00 = pq_luma1(p00, pq_scale), l10 = pq_luma1(p10, pq_scale);
    float l01 = pq_luma1(p01, pq_scale), l11 = pq_luma1(p11, pq_scale);
    float lC = mixf_(mixf_(l00, l10, px), mixf_(l01, l11, px), py);
    float edge_thr = pq_scale > 0.0f ? 0.045f : (8.0f / 255.0f);
    float edge_vote = fabsf(l00 - l01) + fabsf(lC - l01) + fabsf(lC - l00);
    *edge_hit = edge_vote > edge_thr;
    *eff_sharp = sharp_cfg;
    if (*edge_hit) {
        float gtap[8];
        const int ox[8] = {-1, -1, 2, 2, 0, 1, 1, 0};
        const int oy[8] = {1, 0, 1, 0, -1, -1, 2, 2};
        for (int k = 0; k < 8; k++) {
            int ix = i0 + ox[k], iy = j0 + oy[k];
            if (ix < 0) ix = 0; else if (ix >= w) ix = w - 1;
            if (iy < 0) iy = 0; else if (iy >= h) iy = h - 1;
            gtap[k] = pq_luma1(img[iy][ix], pq_scale);
        }
        float left[4] = {gtap[0], l01, l00, gtap[1]};
        float right[4] = {l11, gtap[2], gtap[3], l10};
        float updown[4] = {gtap[4], gtap[5], gtap[6], gtap[7]};
        float mean = (left[1] + left[2] + right[0] + right[3]) * 0.25f;
        for (int k = 0; k < 4; k++) {
            left[k] -= mean;
            right[k] -= mean;
            updown[k] -= mean;
        }
        float cdelta = lC - mean;
        float sum = 0.0f;
        for (int k = 0; k < 4; k++) sum += fabsf(left[k]) + fabsf(right[k]) + fabsf(updown[k]);
        float sum_mean = 10.14185f / fmaxf(sum, 1e-6f);
        float std = sum_mean * sum_mean;
        float ax = 0.0f, ay = 0.0f;
        weight_y(px, py + 1.0f, updown[0], std, &ax, &ay);
        weight_y(px - 1.0f, py + 1.0f, updown[1], std, &ax, &ay);
        weight_y(px - 1.0f, py - 2.0f, updown[2], std, &ax, &ay);
        weight_y(px, py - 2.0f, updown[3], std, &ax, &ay);
        weight_y(px + 1.0f, py - 1.0f, left[0], std, &ax, &ay);
        weight_y(px, py - 1.0f, left[1], std, &ax, &ay);
        weight_y(px, py, left[2], std, &ax, &ay);
        weight_y(px + 1.0f, py, left[3], std, &ax, &ay);
        weight_y(px - 1.0f, py - 1.0f, right[0], std, &ax, &ay);
        weight_y(px - 2.0f, py - 1.0f, right[1], std, &ax, &ay);
        weight_y(px - 2.0f, py, right[2], std, &ax, &ay);
        weight_y(px - 1.0f, py, right[3], std, &ax, &ay);
        float final_y = enable_guard ? ((ax > 1e-4f) ? (ay / ax) : cdelta) : (ay / fmaxf(ax, 1e-6f));
        float max_y = fmaxf(fmaxf(left[1], left[2]), fmaxf(right[0], right[3]));
        float min_y = fminf(fminf(left[1], left[2]), fminf(right[0], right[3]));
        float sharp = sharp_cfg > 0.0f ? sharp_cfg : 1.15f;
        if (pq_scale > 0.0f) {
            float lr = max_y - min_y;
            sharp *= mixf_(1.0f, 0.35f, smoothstep_(0.22f, 0.45f, lr));
        }
        *eff_sharp = sharp;
        float delta_y = clampf_(sharp * final_y, min_y, max_y) - cdelta;
        float max_delta = pq_scale > 0.0f ? 0.040f : (23.0f / 255.0f);
        delta_y = clampf_(delta_y, -max_delta, max_delta);
        if (pq_scale > 0.0f) {
            float lin_bil = pq_luma(col);
            if (lin_bil > 1e-5f) {
                float min_y2 = fminf(fminf(l00, l10), fminf(l01, l11));
                float max_y2 = fmaxf(fmaxf(l00, l10), fmaxf(l01, l11));
                float pq_new = clampf_(lC + delta_y, min_y2, max_y2);
                float lin_new = vk_hdr_sgsr_luma_inv(pq_new, pq_scale);
                float gain = lin_new / lin_bil;
                for (int c = 0; c < 3; c++) {
                    if (enable_guard) {
                        float mn = fminf(fminf(p00[c], p10[c]), fminf(p01[c], p11[c]));
                        float mx = fmaxf(fmaxf(p00[c], p10[c]), fmaxf(p01[c], p11[c]));
                        col[c] = clampf_(col[c] * gain, mn, mx);
                    } else {
                        col[c] = fmaxf(col[c] * gain, 0.0f);
                    }
                }
            }
        } else {
            for (int c = 0; c < 3; c++) {
                if (enable_guard) {
                    float mn = fminf(fminf(p00[c], p10[c]), fminf(p01[c], p11[c]));
                    float mx = fmaxf(fmaxf(p00[c], p10[c]), fmaxf(p01[c], p11[c]));
                    col[c] = clampf_(col[c] + delta_y, mn, mx);
                } else {
                    col[c] = clampf_(col[c] + delta_y, 0.0f, 1.0f);
                }
            }
        }
    }
    for (int c = 0; c < 3; c++) out[c] = col[c];
}

int main(void) {
    const float pq_scale = 140.0f / 10000.0f;

    // 1. Floating 1-px bright orange-red ember on dark volcanic basalt: zero negative halo below mnRGB or overshoot above mxRGB.
    float ember[6][6][3];
    for (int y = 0; y < 6; y++)
        for (int x = 0; x < 6; x++) {
            ember[y][x][0] = 0.02f;
            ember[y][x][1] = 0.015f;
            ember[y][x][2] = 0.01f;
        }
    ember[2][2][0] = 4.5f; ember[2][2][1] = 0.65f; ember[2][2][2] = 0.04f;
    ember[2][3][0] = 2.8f; ember[2][3][1] = 0.40f; ember[2][3][2] = 0.03f;

    for (int sy = 0; sy < 8; sy++) {
        for (int sx = 0; sx < 8; sx++) {
            float fx = 1.5f + 0.15f * sx;
            float fy = 1.5f + 0.15f * sy;
            int i0 = (int)floorf(fx), j0 = (int)floorf(fy);
            float out[3], eff_s = 0.0f;
            bool hit = false;
            ref_sgsr1_pixel(ember, 6, 6, fx, fy, 1.15f, pq_scale, true, out, &hit, &eff_s);
            for (int c = 0; c < 3; c++) {
                float mn = fminf(fminf(ember[j0][i0][c], ember[j0][i0 + 1][c]),
                                 fminf(ember[j0 + 1][i0][c], ember[j0 + 1][i0 + 1][c]));
                float mx = fmaxf(fmaxf(ember[j0][i0][c], ember[j0][i0 + 1][c]),
                                 fmaxf(ember[j0 + 1][i0][c], ember[j0 + 1][i0 + 1][c]));
                assert(isfinite(out[c]));
                assert(out[c] >= mn - 1e-4f);
                assert(out[c] <= mx + 1e-4f);
            }
        }
    }

    // 2. Negative control: pure-red edge in PQ must be detected (old .g-only missed R=2.5, G=0.02, B=0.02).
    float red_edge[6][6][3];
    for (int y = 0; y < 6; y++)
        for (int x = 0; x < 6; x++) {
            red_edge[y][x][0] = (y >= 3) ? 2.50f : 0.02f;
            red_edge[y][x][1] = 0.02f;
            red_edge[y][x][2] = 0.02f;
        }
    {
        float out[3], eff_s = 0.0f;
        bool hit = false;
        ref_sgsr1_pixel(red_edge, 6, 6, 2.5f, 2.5f, 1.15f, pq_scale, true, out, &hit, &eff_s);
        assert(hit);
    }

    // 3. Zero-cost 1-px specular firefly damper in PQ: extreme PQ range (lr >= 0.45) damps sharp to 0.35x.
    {
        float firefly[6][6][3];
        for (int y = 0; y < 6; y++)
            for (int x = 0; x < 6; x++) {
                firefly[y][x][0] = 0.0f; firefly[y][x][1] = 0.0f; firefly[y][x][2] = 0.0f;
            }
        firefly[2][2][0] = 6.0f; firefly[2][2][1] = 6.0f; firefly[2][2][2] = 6.0f;
        float out[3], eff_s = 0.0f;
        bool hit = false;
        ref_sgsr1_pixel(firefly, 6, 6, 2.25f, 2.25f, 1.15f, pq_scale, true, out, &hit, &eff_s);
        assert(hit);
        assert(eff_s < 1.15f * 0.40f);
    }

    // 4. Neutral flat-field invariance.
    float flat[6][6][3];
    for (int y = 0; y < 6; y++)
        for (int x = 0; x < 6; x++) {
            flat[y][x][0] = 0.45f; flat[y][x][1] = 0.30f; flat[y][x][2] = 0.15f;
        }
    {
        float out[3], eff_s = 0.0f;
        bool hit = false;
        ref_sgsr1_pixel(flat, 6, 6, 2.3f, 2.7f, 1.15f, pq_scale, true, out, &hit, &eff_s);
        assert(!hit);
        assert(fabsf(out[0] - 0.45f) < 1e-4f && fabsf(out[1] - 0.30f) < 1e-4f && fabsf(out[2] - 0.15f) < 1e-4f);
    }

    // 5. SDR backwards compatibility (pqScale == 0.0): edge detection and 2x2 clamp both hold.
    float sdr_edge[6][6][3];
    for (int y = 0; y < 6; y++)
        for (int x = 0; x < 6; x++) {
            float v = (y >= 3) ? 0.85f : 0.15f;
            sdr_edge[y][x][0] = v; sdr_edge[y][x][1] = v; sdr_edge[y][x][2] = v;
        }
    {
        float out[3], eff_s = 0.0f;
        bool hit = false;
        ref_sgsr1_pixel(sdr_edge, 6, 6, 2.5f, 2.4f, 1.15f, 0.0f, true, out, &hit, &eff_s);
        assert(hit);
        assert(out[0] >= 0.15f - 1e-5f && out[0] <= 0.85f + 1e-5f);
    }

    // 6. Orange-red ember chromaticity ratio preserved when PQ edge sharpening scales luma.
    {
        float step_hue[6][6][3];
        const float r0 = 1.0f, g0 = 0.22f, b0 = 0.03f;
        for (int y = 0; y < 6; y++)
            for (int x = 0; x < 6; x++) {
                float k = (y >= 3) ? 2.6f : 0.15f;
                step_hue[y][x][0] = k * r0;
                step_hue[y][x][1] = k * g0;
                step_hue[y][x][2] = k * b0;
            }
        float out[3], eff_s = 0.0f;
        bool hit = false;
        ref_sgsr1_pixel(step_hue, 6, 6, 2.35f, 2.25f, 1.15f, pq_scale, true, out, &hit, &eff_s);
        assert(hit);
        assert(fabsf(out[1] / out[0] - g0 / r0) < 1e-4f);
        assert(fabsf(out[2] / out[0] - b0 / r0) < 1e-4f);
    }

    // 7. Highlight-safe 0-pow quartic-root perceptual curve: exact round-trip & zero asymptote/FP16 overflow across y in [0.0001 .. 100.0].
    {
        assert(vk_hdr_sgsr_luma_fwd(0.0f, pq_scale) == 0.0f);
        assert(vk_hdr_sgsr_luma_fwd(-1.0f, pq_scale) == 0.0f);
        assert(vk_hdr_sgsr_luma_fwd(NAN, pq_scale) == 0.0f);
        assert(vk_hdr_sgsr_luma_fwd(1.0f, 0.0f) == 0.0f);
        assert(vk_hdr_sgsr_luma_fwd(1.0f, -0.01f) == 0.0f);
        assert(vk_hdr_sgsr_luma_inv(0.0f, pq_scale) == 0.0f);
        assert(vk_hdr_sgsr_luma_inv(-0.5f, pq_scale) == 0.0f);
        assert(vk_hdr_sgsr_luma_inv(0.5f, 0.0f) == 0.0f);
        // 1000-nit anchor (~0.750 perceptual code at 0.1 of 10000 nits) and ProXDR 234-nit scale
        float u_1000 = vk_hdr_sgsr_luma_fwd(1000.0f / 140.0f, 140.0f / 10000.0f);
        assert(fabsf(u_1000 - 0.750f) < 0.01f);
        float pq_proxdr = 234.0f / 10000.0f;
        assert(fabsf(vk_hdr_sgsr_luma_inv(vk_hdr_sgsr_luma_fwd(4.27f, pq_proxdr), pq_proxdr) - 4.27f) < 1e-4f);
        const float ys[] = {0.0001f, 0.001f, 0.01f, 0.18f, 1.0f, 3.5f, 10.0f, 25.0f, 60.0f, 100.0f};
        for (size_t i = 0; i < sizeof(ys) / sizeof(ys[0]); i++) {
            float y = ys[i];
            float u = vk_hdr_sgsr_luma_fwd(y, pq_scale);
            float rt = vk_hdr_sgsr_luma_inv(u, pq_scale);
            assert(isfinite(u) && u > 0.0f);
            assert(isfinite(rt) && fabsf(rt - y) <= fmaxf(1e-5f, y * 1e-4f));
            // Adding max sharpening delta (+0.040) must NEVER explode or exceed FP16 max (65504).
            float rt_plus = vk_hdr_sgsr_luma_inv(u + 0.040f, pq_scale);
            assert(isfinite(rt_plus) && rt_plus > y && rt_plus < 65504.0f);
        }
        // Extreme specular sun/lava edge (y = 100.0 next to dark 0.05): strictly bounded inside 2x2 neighborhood & finite.
        float extreme[6][6][3];
        for (int y = 0; y < 6; y++)
            for (int x = 0; x < 6; x++) {
                float v = (x >= 3 && y >= 2) ? 100.0f : 0.05f;
                extreme[y][x][0] = v;
                extreme[y][x][1] = v * 0.85f;
                extreme[y][x][2] = v * 0.40f;
            }
        for (int sy = 0; sy < 8; sy++) {
            for (int sx = 0; sx < 8; sx++) {
                float fx = 2.0f + 0.12f * sx;
                float fy = 1.5f + 0.12f * sy;
                int i0 = (int)floorf(fx), j0 = (int)floorf(fy);
                float out[3], eff_s = 0.0f;
                bool hit = false;
                ref_sgsr1_pixel(extreme, 6, 6, fx, fy, 1.15f, pq_scale, true, out, &hit, &eff_s);
                for (int c = 0; c < 3; c++) {
                    float mn = fminf(fminf(extreme[j0][i0][c], extreme[j0][i0 + 1][c]),
                                     fminf(extreme[j0 + 1][i0][c], extreme[j0 + 1][i0 + 1][c]));
                    float mx = fmaxf(fmaxf(extreme[j0][i0][c], extreme[j0][i0 + 1][c]),
                                     fmaxf(extreme[j0 + 1][i0][c], extreme[j0 + 1][i0 + 1][c]));
                    assert(isfinite(out[c]) && out[c] < 65504.0f);
                    assert(out[c] >= mn - 1e-3f && out[c] <= mx + 1e-3f);
                }
            }
        }
    }

    printf("test_sgsr1_pq: PASS\n");
    return 0;
}
