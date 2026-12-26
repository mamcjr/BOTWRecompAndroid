// Pure C reference implementation of AFBC-safe pre-upscale Morphological Silhouette Edge AA (Stage S7).
// Matches "edge_aa.frag" in shaders.c for unit verification without Vulkan/Android dependencies.
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float r, g, b, a;
} EaaVec4;

static inline float eaa_clampf(float x, float lo, float hi) {
    return x < lo ? lo : x > hi ? hi : x;
}

static inline float eaa_max3(float a, float b, float c) {
    float m = a > b ? a : b;
    return m > c ? m : c;
}

static inline float eaa_min4(float a, float b, float c, float d) {
    float ab = a < b ? a : b;
    float cd = c < d ? c : d;
    return ab < cd ? ab : cd;
}

static inline float eaa_max4(float a, float b, float c, float d) {
    float ab = a > b ? a : b;
    float cd = c > d ? c : d;
    return ab > cd ? ab : cd;
}

// Perceptual luma used for contrast & edge detection:
// - HDR linear FP16 (pq_scale > 0): fast sqrt(y / (y + 1)) proxy anchored to paper-white (0 pow/exp/log ops)
// - SDR sRGB-encoded (pq_scale <= 0): Rec709_luma on clamped [0, 1]
static inline float eaa_perceptual_luma(EaaVec4 c, float pq_scale) {
    float r = c.r > 0.0f ? c.r : 0.0f;
    float g = c.g > 0.0f ? c.g : 0.0f;
    float b = c.b > 0.0f ? c.b : 0.0f;
    float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    if (pq_scale > 0.0f) {
        float y = l * (pq_scale * 71.42857f);
        return sqrtf(y / (y + 1.0f));
    }
    return l < 1.0f ? l : 1.0f;
}

static inline EaaVec4 eaa_fetch_clamp(const EaaVec4 *img, int w, int h, int x, int y) {
    if (x < 0) x = 0;
    else if (x >= w) x = w - 1;
    if (y < 0) y = 0;
    else if (y >= h) y = h - 1;
    return img[y * w + x];
}

// Hardware bilinear sample at pixel-space coordinates (px, py) where pixel (i, j) center is (i + 0.5, j + 0.5).
static inline EaaVec4 eaa_sample_bilinear(const EaaVec4 *img, int w, int h, float fx, float fy) {
    float gx = fx - 0.5f;
    float gy = fy - 0.5f;
    int x0 = (int)floorf(gx);
    int y0 = (int)floorf(gy);
    float tx = gx - (float)x0;
    float ty = gy - (float)y0;
    EaaVec4 c00 = eaa_fetch_clamp(img, w, h, x0, y0);
    EaaVec4 c10 = eaa_fetch_clamp(img, w, h, x0 + 1, y0);
    EaaVec4 c01 = eaa_fetch_clamp(img, w, h, x0, y0 + 1);
    EaaVec4 c11 = eaa_fetch_clamp(img, w, h, x0 + 1, y0 + 1);
    float w00 = (1.0f - tx) * (1.0f - ty);
    float w10 = tx * (1.0f - ty);
    float w01 = (1.0f - tx) * ty;
    float w11 = tx * ty;
    return (EaaVec4){
        .r = c00.r * w00 + c10.r * w10 + c01.r * w01 + c11.r * w11,
        .g = c00.g * w00 + c10.g * w10 + c01.g * w01 + c11.g * w11,
        .b = c00.b * w00 + c10.b * w10 + c01.b * w01 + c11.b * w11,
        .a = c00.a * w00 + c10.a * w10 + c01.a * w01 + c11.a * w11,
    };
}

static inline EaaVec4 eaa_filter_pixel(const EaaVec4 *img, int w, int h, int x, int y, float pq_scale) {
    EaaVec4 cM = eaa_fetch_clamp(img, w, h, x, y);
    EaaVec4 cN = eaa_fetch_clamp(img, w, h, x, y - 1);
    EaaVec4 cS = eaa_fetch_clamp(img, w, h, x, y + 1);
    EaaVec4 cW = eaa_fetch_clamp(img, w, h, x - 1, y);
    EaaVec4 cE = eaa_fetch_clamp(img, w, h, x + 1, y);

    float lM = eaa_perceptual_luma(cM, pq_scale);
    float lN = eaa_perceptual_luma(cN, pq_scale);
    float lS = eaa_perceptual_luma(cS, pq_scale);
    float lW = eaa_perceptual_luma(cW, pq_scale);
    float lE = eaa_perceptual_luma(cE, pq_scale);

    float lMin = eaa_min4(lN, lS, lW, lE);
    if (lM < lMin) lMin = lM;
    float lMax = eaa_max4(lN, lS, lW, lE);
    if (lM > lMax) lMax = lM;
    float range = lMax - lMin;

    // 1. Strict high local-contrast gate: low/medium-contrast interior texels pass through bit-identically.
    float thresh = lMax * 0.22f;
    if (thresh < 0.125f) thresh = 0.125f;
    if (range < thresh) return cM;

    // 2. Isolated 1-pixel peak/valley guard: preserve 1px embers and crisp checkerboards bit-identically.
    if ((lN < lM && lS < lM && lE < lM && lW < lM) ||
        (lN > lM && lS > lM && lE > lM && lW > lM)) {
        return cM;
    }

    float lNW = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, x - 1, y - 1), pq_scale);
    float lNE = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, x + 1, y - 1), pq_scale);
    float lSW = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, x - 1, y + 1), pq_scale);
    float lSE = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, x + 1, y + 1), pq_scale);

    float edgeH = fabsf(lN + lS - 2.0f * lM) * 2.0f + fabsf(lNW + lSW - 2.0f * lW) + fabsf(lNE + lSE - 2.0f * lE);
    float edgeV = fabsf(lE + lW - 2.0f * lM) * 2.0f + fabsf(lNW + lNE - 2.0f * lN) + fabsf(lSW + lSE - 2.0f * lS);
    bool isHoriz = edgeH >= edgeV;

    float lNeg = isHoriz ? lN : lW;
    float lPos = isHoriz ? lS : lE;
    EaaVec4 cNeg = isHoriz ? cN : cW;
    EaaVec4 cPos = isHoriz ? cS : cE;

    float gNeg = fabsf(lNeg - lM);
    float gPos = fabsf(lPos - lM);
    bool dirPos = gPos >= gNeg;
    float grad = dirPos ? gPos : gNeg;
    if (grad < 0.125f || grad < range * 0.40f) return cM;

    float lSteep = dirPos ? lPos : lNeg;
    EaaVec4 cSteep = dirPos ? cPos : cNeg;
    float lEdge = 0.5f * (lM + lSteep);
    float gradThresh = 0.25f * grad;

    bool doneNeg = false, donePos = false;
    float distNeg = 4.0f, distPos = 4.0f;
    float endNeg = 0.0f, endPos = 0.0f;
    int px_perp = isHoriz ? 0 : (dirPos ? 1 : -1);
    int py_perp = isHoriz ? (dirPos ? 1 : -1) : 0;
    int tx_step = isHoriz ? 1 : 0;
    int ty_step = isHoriz ? 0 : 1;
    for (int s = 1; s <= 3; s++) {
        float fs = (float)s;
        if (!doneNeg) {
            int sx = x - s * tx_step;
            int sy = y - s * ty_step;
            float l0 = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, sx, sy), pq_scale);
            float l1 = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, sx + px_perp, sy + py_perp), pq_scale);
            float d = 0.5f * (l0 + l1) - lEdge;
            if (fabsf(d) >= gradThresh) {
                endNeg = d;
                distNeg = fs;
                doneNeg = true;
            }
        }
        if (!donePos) {
            int sx = x + s * tx_step;
            int sy = y + s * ty_step;
            float l0 = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, sx, sy), pq_scale);
            float l1 = eaa_perceptual_luma(eaa_fetch_clamp(img, w, h, sx + px_perp, sy + py_perp), pq_scale);
            float d = 0.5f * (l0 + l1) - lEdge;
            if (fabsf(d) >= gradThresh) {
                endPos = d;
                distPos = fs;
                donePos = true;
            }
        }
        if (doneNeg && donePos) break;
    }

    if (!doneNeg && !donePos) return cM;  // Straight axis-aligned edge -> untouched
    if (doneNeg && donePos && ((endNeg < 0.0f) == (endPos < 0.0f))) {
        return cM;  // U-shaped 2x2/3x3 spot or 1px bump -> preserve cleanly
    }

    bool centerNeg = (lM - lEdge) < 0.0f;
    bool useNeg = !donePos || (doneNeg && (distNeg < distPos || (distNeg == distPos && ((endNeg < 0.0f) != centerNeg))));
    float endChosen = useNeg ? endNeg : endPos;
    if ((endChosen < 0.0f) == centerNeg) return cM;

    float dMin = useNeg ? distNeg : distPos;
    float span = distNeg + distPos;
    float edgeBlend = eaa_clampf(0.5f - (dMin - 0.5f) / span, 0.0f, 0.5f);
    if (edgeBlend <= 0.0f) return cM;

    if (pq_scale > 0.0f) {
        // Karis inverse-luma HDR weighting prevents bright emissive lava/sky bleeding a 1px halo onto dark foreground silhouettes.
        float mr = cM.r > 0.0f ? cM.r : 0.0f, mg = cM.g > 0.0f ? cM.g : 0.0f, mb = cM.b > 0.0f ? cM.b : 0.0f;
        float or_ = cSteep.r > 0.0f ? cSteep.r : 0.0f, og = cSteep.g > 0.0f ? cSteep.g : 0.0f, ob = cSteep.b > 0.0f ? cSteep.b : 0.0f;
        float linM = 0.2126f * mr + 0.7152f * mg + 0.0722f * mb;
        float linO = 0.2126f * or_ + 0.7152f * og + 0.0722f * ob;
        float wM = (1.0f - edgeBlend) / (1.0f + linM);
        float wO = edgeBlend / (1.0f + linO);
        float invW = 1.0f / (wM + wO > 1e-6f ? (wM + wO) : 1e-6f);
        return (EaaVec4){
            .r = (cM.r * wM + cSteep.r * wO) * invW,
            .g = (cM.g * wM + cSteep.g * wO) * invW,
            .b = (cM.b * wM + cSteep.b * wO) * invW,
            .a = cM.a,
        };
    }

    return (EaaVec4){
        .r = cM.r + (cSteep.r - cM.r) * edgeBlend,
        .g = cM.g + (cSteep.g - cM.g) * edgeBlend,
        .b = cM.b + (cSteep.b - cM.b) * edgeBlend,
        .a = cM.a,
    };
}
