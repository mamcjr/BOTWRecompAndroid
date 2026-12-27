// Pure C HDR color-pipeline, swapchain format selection, and BOTW tonemapper reference math.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#define BOTW_TONEMAP_FS_HASH  0xa929e75a271d6792ULL
#define BOTW_GAME_FXAA_FS_HASH 0x058188a1db3e22e9ULL
#define BOTW_FINAL_COPY_FS_HASH 0x90b79e85a3d120e3ULL

enum {
    VK_HDR_SC_NONE = 0,
    VK_HDR_SC_HDR10_PQ = 1,
    VK_HDR_SC_SCRGB = 2,
};

static inline float vk_hdr_pq_oetf(float L) {
    if (!(L > 0.0f)) return 0.0f;
    if (L > 1.0f) L = 1.0f;
    const float m1 = 0.1593017578125f;
    const float m2 = 78.84375f;
    const float c1 = 0.8359375f;
    const float c2 = 18.8515625f;
    const float c3 = 18.6875f;
    float Lm1 = powf(L, m1);
    float num = c1 + c2 * Lm1;
    float den = 1.0f + c3 * Lm1;
    return powf(num / den, m2);
}

static inline float vk_hdr_pq_eotf(float N) {
    if (!(N > 0.0f)) return 0.0f;
    if (N > 1.0f) N = 1.0f;
    const float m1 = 0.1593017578125f;
    const float m2 = 78.84375f;
    const float c1 = 0.8359375f;
    const float c2 = 18.8515625f;
    const float c3 = 18.6875f;
    float N1m2 = powf(N, 1.0f / m2);
    float num = fmaxf(N1m2 - c1, 0.0f);
    float den = fmaxf(c2 - c3 * N1m2, 1e-6f);
    return powf(num / den, 1.0f / m1);
}

static inline float vk_hdr_srgb_to_linear(float c) {
    if (c <= 0.0f) return 0.0f;
    if (c <= 0.04045f) return c / 12.92f;
    return powf((c + 0.055f) / 1.055f, 2.4f);
}

static inline uint8_t vk_hdr_linear_to_srgb_u8(float c) {
    if (!(c > 0.0f)) return 0;
    if (c >= 1.0f) return 255;
    float s = c <= 0.0031308f ? (12.92f * c) : (1.055f * powf(c, 1.0f / 2.4f) - 0.055f);
    int v = (int)(s * 255.0f + 0.5f);
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// ITU-R BT.2087 Rec.709 linear -> Rec.2020 linear matrix, clamping sub-zero noise to 0.
static inline void vk_hdr_rec709_to_rec2020(float r, float g, float b, float out[3]) {
    float r20 = 0.6274039f * r + 0.3292830f * g + 0.0433131f * b;
    float g20 = 0.0690973f * r + 0.9195404f * g + 0.0113623f * b;
    float b20 = 0.0163914f * r + 0.0880133f * g + 0.8955953f * b;
    out[0] = r20 > 0.0f ? r20 : 0.0f;
    out[1] = g20 > 0.0f ? g20 : 0.0f;
    out[2] = b20 > 0.0f ? b20 : 0.0f;
}

// OLED viewing black-floor toe: converts linear SDR values in [0, 1) cleanly to gamma 2.2 display-referred while leaving >= 1.0 linear.
static inline float vk_hdr_sdr_to_disp22(float c) {
    if (!(c > 0.0f)) return 0.0f;
    if (c >= 1.0f) return c;
    float sr = c <= 0.0031308f ? (12.92f * c) : (1.055f * powf(c, 1.0f / 2.4f) - 0.055f);
    if (sr <= 0.0f) return 0.0f;
    if (sr > 1.0f) sr = 1.0f;
    return powf(sr, 2.2f);
}

// Chromaticity-preserving ceiling clamp to `peak`.
static inline void vk_hdr_clamp_peak_rgb(float *r, float *g, float *b, float peak) {
    float mx = fmaxf(*r, fmaxf(*g, *b));
    if (mx > peak && mx > 0.0f) {
        float k = peak / mx;
        *r *= k; *g *= k; *b *= k;
    }
}

// C1-continuous BOTW tonemap curve: exact 1 - exp(-x) below K=0.85 and at peak==1.0; extends smoothly to `peak` via tanh.
static inline float vk_hdr_curve(float x, float peak) {
    if (x <= 0.0f) return 0.0f;
    if (peak <= 1.0001f) return 1.0f - expf(-x);
    const float K = 0.85f;
    if (x <= K) return 1.0f - expf(-x);
    const float k_sdr = 1.0f - expf(-K);
    const float k_slope = expf(-K);
    float H = peak - k_sdr;
    if (H < k_slope) H = k_slope;
    float t = (x - K) * (k_slope / H);
    return k_sdr + H * tanhf(t);
}

// Chromaticity-preserving BOTW tonemapper: exact stock BOTW SDR for [0..0.85], C1 tanh highlight expansion + soft path-to-white.
static inline void vk_hdr_botw_tonemap_rgb(const float t0[3], const float t1[3], float cb1_g, float cb1_b,
                                           float cb1_sat_w, float cb3_base, float cb3_curve, float peak,
                                           const float ltint0[4], const float ltint1[4], float out[3]) {
    float r = fminf(fmaxf(t0[0], 0.0f), 10000.0f) + fminf(fmaxf(t1[0], 0.0f), 10000.0f);
    float g = fminf(fmaxf(t0[1], 0.0f), 10000.0f) + fminf(fmaxf(t1[1], 0.0f), 10000.0f);
    float b = fminf(fmaxf(t0[2], 0.0f), 10000.0f) + fminf(fmaxf(t1[2], 0.0f), 10000.0f);
    float L = 0.2989f * r + cb1_g * g + cb1_b * b;
    float L_sdr = L > 0.0f ? (1.0f - expf(-L)) : 0.0f;
    float sdr_scale = L > 1e-6f ? (L_sdr / L) : 0.0f;
    float desat = L_sdr * L_sdr;
    float cr = (r * sdr_scale) * (1.0f - desat) + (1.0f - expf(-r)) * desat;
    float cg = (g * sdr_scale) * (1.0f - desat) + (1.0f - expf(-g)) * desat;
    float cb = (b * sdr_scale) * (1.0f - desat) + (1.0f - expf(-b)) * desat;
    if (cr < 0.0f) cr = 0.0f; else if (cr > 1.0f) cr = 1.0f;
    if (cg < 0.0f) cg = 0.0f; else if (cg > 1.0f) cg = 1.0f;
    if (cb < 0.0f) cb = 0.0f; else if (cb > 1.0f) cb = 1.0f;

    float avg = cr * (2.0f / 3.0f) + (cg + cb) * cb1_sat_w;
    if (avg < 0.0f) avg = 0.0f; else if (avg > 2.0f) avg = 2.0f;
    float om = avg - 1.0f;
    float s = (1.0f - om * om) * cb3_curve + cb3_base;
    float M = fmaxf(cr, fmaxf(cg, cb));
    float o0 = fmaxf(M + (cr - M) * s, 0.0f);
    float o1 = fmaxf(M + (cg - M) * s, 0.0f);
    float o2 = fmaxf(M + (cb - M) * s, 0.0f);

    if (peak > 1.0001f) {
        float s_max = fmaxf(r, fmaxf(g, b));
        float L_eff = fmaxf(L, s_max * 0.5f);
        if (L_eff > 0.85f) {
            float L_hdr = vk_hdr_curve(L_eff, peak);
            float base_sdr = 1.0f - expf(-L_eff);
            float gain = L_hdr / (base_sdr > 1e-6f ? base_sdr : 1e-6f);
            o0 *= gain;
            o1 *= gain;
            o2 *= gain;
        }
        float t_start = 0.70f * peak;
        float mx = fmaxf(o0, fmaxf(o1, o2));
        if (mx > t_start) {
            float denom = peak - t_start;
            float u = (mx - t_start) / (denom > 1e-4f ? denom : 1e-4f);
            float dw = 0.45f * tanhf(u * 0.85f);
            o0 = o0 * (1.0f - dw) + mx * dw;
            o1 = o1 * (1.0f - dw) + mx * dw;
            o2 = o2 * (1.0f - dw) + mx * dw;
        }
        vk_hdr_clamp_peak_rgb(&o0, &o1, &o2, peak);
    }

    if (ltint0 && ltint1 && ltint0[3] > 0.0f) {
        float lum = 0.299f * o0 + 0.587f * o1 + 0.114f * o2;
        float pl = lum > 0.0f ? powf(lum, ltint1[3]) : (ltint1[3] == 0.0f ? 1.0f : 0.0f);
        float w = ltint0[3];
        o0 = o0 * (1.0f - w) + (ltint0[0] * pl + ltint1[0] * lum) * w;
        o1 = o1 * (1.0f - w) + (ltint0[1] * pl + ltint1[1] * lum) * w;
        o2 = o2 * (1.0f - w) + (ltint0[2] * pl + ltint1[2] * lum) * w;
    }
    out[0] = o0 > 0.0f ? o0 : 0.0f;
    out[1] = o1 > 0.0f ? o1 : 0.0f;
    out[2] = o2 > 0.0f ? o2 : 0.0f;
}

// Triangular-PDF IGN PQ deband delta masked to zero below pq <= 0.002 so OLED near-black pixels suffer zero lift.
static inline float vk_hdr_pq_deband_tpdf(float pq, float ign1, float ign2) {
    if (!(pq > 0.002f)) return 0.0f;
    float t = (pq - 0.002f) / (0.015f - 0.002f);
    if (t > 1.0f) t = 1.0f;
    float mask = t * t * (3.0f - 2.0f * t);
    return ((ign1 + ign2 - 1.0f) / 1023.0f) * mask;
}

// Fast exp2/log2 PQ OETF parity reference matching present.frag / present_bicubic.frag (zero generic powf guard overhead).
static inline float vk_hdr_pq_oetf_fast(float L) {
    if (!(L > 0.0f)) return 0.0f;
    if (L > 1.0f) L = 1.0f;
    const float m1 = 0.1593017578125f;
    const float m2 = 78.84375f;
    const float c1 = 0.8359375f;
    const float c2 = 18.8515625f;
    const float c3 = 18.6875f;
    float lm = exp2f(m1 * log2f(L));
    float frac = (c1 + c2 * lm) / (1.0f + c3 * lm);
    return frac > 0.0f ? exp2f(m2 * log2f(frac)) : 0.0f;
}

// Highlight-safe 0-pow perceptual luma pair for HDR SGSR1 (asymptote-free quartic root, matches sgsr1.frag).
// Maps 1000 nits (0.10) -> ~0.750 (matching ST.2084 0.752) with zero pow/exp/log/division and finite behavior for all y >= 0.
static inline float vk_hdr_sgsr_luma_fwd(float lin_luma, float pq_scale) {
    float x = lin_luma * pq_scale;
    if (!(x > 0.0f)) return 0.0f;
    return 1.3333333f * sqrtf(sqrtf(x));
}

static inline float vk_hdr_sgsr_luma_inv(float u, float pq_scale) {
    if (!(u > 0.0f) || !(pq_scale > 0.0f)) return 0.0f;
    float q = u * 0.75f;
    float q2 = q * q;
    return (q2 * q2) / pq_scale;
}

// Ambient-linked Auto HDR Paper White profiles:
// - DEFAULT (One UI / Tab S11): [140, 225] nits over normalized brightness [0.08, 0.85].
// - PROXDR  (OPPO / OnePlus ProXDR): [203, 275] nits over normalized brightness [0.06, 0.85]
//   (ColorOS 17 ProXDR anchors SDR slider white around 203 PQ nits with 4.926x = 1000/203 EDR headroom).
enum {
    VK_HDR_PW_PROFILE_DEFAULT = 0,
    VK_HDR_PW_PROFILE_PROXDR = 1,
};

typedef struct {
    float ema_pw;
    float committed_pw;
    uint64_t last_ns;
    bool initialized;
} VkHdrAutoPwState;

// Nonlinear OLED brightness-slider -> estimated physical SDR nits for ColorOS ProXDR panels (40.1% -> ~108 nits, 100% -> 800 nits).
static inline float vk_hdr_proxdr_est_sdr_nits(float norm_brightness) {
    float b = norm_brightness;
    if (!(b > 0.0f)) b = 0.0f;
    else if (b > 1.0f) b = 1.0f;
    return 9.8f + 790.2f * powf(b, 2.28f);
}

// Panel-aware VkHdrMetadataEXT peak luminance: preserves full shader highlight roll-off while avoiding
// HWC/MiraVision EETF over-compression on ProXDR when active displayBrightnessNits < shader_peak.
static inline float vk_hdr_metadata_peak(float pw, float shader_peak, float sdr_ratio,
                                         float norm_brightness, int profile) {
    if (profile != VK_HDR_PW_PROFILE_PROXDR || !(sdr_ratio > 1.05f) || !(norm_brightness >= 0.0f))
        return shader_peak;
    float active_panel_nits = vk_hdr_proxdr_est_sdr_nits(norm_brightness) * sdr_ratio;
    float floor_nits = fmaxf(pw * 2.0f, 350.0f);
    if (active_panel_nits < floor_nits) active_panel_nits = floor_nits;
    return active_panel_nits < shader_peak ? active_panel_nits : shader_peak;
}

// Maps normalized Android system brightness (0..1) into profile nits, clamping against OEM overdrive (>1.0).
static inline float vk_hdr_ambient_target_pw_profile(float norm_brightness, int profile) {
    float b = norm_brightness;
    if (!(b > 0.0f)) b = 0.0f;
    else if (b > 1.0f) b = 1.0f;
    float lo_b = 0.08f, hi_b = 0.85f;
    float lo_nits = 140.0f, span_nits = 85.0f;
    if (profile == VK_HDR_PW_PROFILE_PROXDR) {
        lo_b = 0.06f;
        hi_b = 0.85f;
        lo_nits = 203.0f;
        span_nits = 72.0f;
    }
    float t = (b - lo_b) / (hi_b - lo_b);
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    return lo_nits + span_nits * t;
}

static inline float vk_hdr_ambient_target_pw(float norm_brightness) {
    return vk_hdr_ambient_target_pw_profile(norm_brightness, VK_HDR_PW_PROFILE_DEFAULT);
}

// Updates Auto Paper White with ~1.5 s EMA smoothing and >= 5 nits true Schmitt-trigger deadband,
// snapping immediately on first frame, foreground resume, or > 500 ms pause jump.
static inline float vk_hdr_auto_pw_update_profile(VkHdrAutoPwState *st, float norm_brightness,
                                                  uint64_t now_ns, bool snap, int profile) {
    float target = vk_hdr_ambient_target_pw_profile(norm_brightness, profile);
    if (!st) return target;
    if (!st->initialized || snap || (st->last_ns && (now_ns < st->last_ns || now_ns - st->last_ns > 500000000ull))) {
        st->ema_pw = target;
        st->committed_pw = target;
        st->last_ns = now_ns;
        st->initialized = true;
        return st->committed_pw;
    }
    float dt_s = now_ns > st->last_ns ? (float)(now_ns - st->last_ns) * 1e-9f : 0.0f;
    st->last_ns = now_ns;
    float alpha = dt_s > 0.0f ? (1.0f - expf(-dt_s / 1.5f)) : 0.0f;
    st->ema_pw += alpha * (target - st->ema_pw);
    if (fabsf(st->ema_pw - st->committed_pw) >= 5.0f) {
        st->committed_pw = st->ema_pw;
    }
    return st->committed_pw;
}

static inline float vk_hdr_auto_pw_update(VkHdrAutoPwState *st, float norm_brightness, uint64_t now_ns, bool snap) {
    return vk_hdr_auto_pw_update_profile(st, norm_brightness, now_ns, snap, VK_HDR_PW_PROFILE_DEFAULT);
}

// Unified 64-byte push-constant layout shared by present.vert + present.frag / present_bicubic.frag:
//   [0..3]   a    = (flip_y, rot_mode, 0, 0)
//   [4..7]   crop = (crop_x, crop_y, crop_w, crop_h)
//   [8..11]  f0   = (hdr_swapchain_kind, src_linear, paper_white_nits, peak_nits)
//   [12..15] f1   = (scrgb_scale, 0, 0, 0)
enum { VK_PRESENT_PC_BYTES = 64u };

static inline void vk_present_fill_pc(float out[16], const float pv[8], int hdr_sc_kind, bool src_lin,
                                      float paper_white, float peak_nits, float scrgb_scale) {
    for (int i = 0; i < 8; i++) out[i] = pv ? pv[i] : 0.0f;
    out[8] = (float)hdr_sc_kind;
    out[9] = src_lin ? 1.0f : 0.0f;
    out[10] = paper_white;
    out[11] = peak_nits;
    out[12] = scrgb_scale;
    out[13] = 0.0f;
    out[14] = 0.0f;
    out[15] = 0.0f;
}

// Pre-rotation blit push constants (vk_present_rotate): full 64-byte range matching present_layout
// (VS|FS) with f0.x = VK_HDR_SC_NONE (0) and f0.y = 0 so already-tonemapped HDR10/scRGB or SDR
// window pixels pass through bit-for-bit without double HDR tonemapping or range mismatch.
static inline void vk_present_rotate_fill_pc(float out[16], int rot_mode) {
    const float pv[8] = {0.0f, (float)rot_mode, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
    vk_present_fill_pc(out, pv, VK_HDR_SC_NONE, false, 0.0f, 0.0f, 0.0f);
}

#if defined(VK_VERSION_1_0)
static inline uint8_t vk_select_hdr_surface_format(const VkSurfaceFormatKHR *fmts, uint32_t nf,
                                                   int want_mode, bool has_colorspace_ext, bool panel_hdr,
                                                   VkSurfaceFormatKHR *out_sf) {
    if (!fmts || !nf || !out_sf) return 0;
    *out_sf = fmts[0];
    if (nf == 1 && fmts[0].format == VK_FORMAT_UNDEFINED) out_sf->format = VK_FORMAT_B8G8R8A8_UNORM;

    bool try_hdr = (want_mode > 0) && has_colorspace_ext && panel_hdr;
    if (try_hdr) {
        int idx_pq = -1, idx_scrgb = -1;
        for (uint32_t i = 0; i < nf; i++) {
            if (idx_pq < 0 && fmts[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                fmts[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)
                idx_pq = (int)i;
            if (idx_scrgb < 0 && fmts[i].format == VK_FORMAT_R16G16B16A16_SFLOAT &&
                fmts[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
                idx_scrgb = (int)i;
        }
        if (want_mode == 3) {
            if (idx_scrgb >= 0) { *out_sf = fmts[idx_scrgb]; return 2; }
            if (idx_pq >= 0) { *out_sf = fmts[idx_pq]; return 1; }
        } else {
            if (idx_pq >= 0) { *out_sf = fmts[idx_pq]; return 1; }
            if (idx_scrgb >= 0) { *out_sf = fmts[idx_scrgb]; return 2; }
        }
    }
    for (uint32_t i = 0; i < nf; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            *out_sf = fmts[i];
            break;
        }
    }
    return 0;
}

static inline bool vk_hdr_promote_rt_target(bool hdr_active, bool fp16_ok, bool depthfmt, uint8_t target,
                                            uint32_t depth, uint32_t layers, uint32_t samples,
                                            uint32_t flags, uint32_t nvn_fmt, uint8_t rs_group,
                                            bool *is_display_0x25_out) {
    if (is_display_0x25_out) *is_display_0x25_out = false;
    if (!hdr_active || !fp16_ok || depthfmt || target != 1 || depth != 1 || layers != 1 || samples > 1) return false;
    if ((flags & 1u) && nvn_fmt == 0x25u) {
        if (is_display_0x25_out) *is_display_0x25_out = true;
        return true;
    }
    if (rs_group != 0 && (flags & 9u) && nvn_fmt == 0x3Du) return true;
    return false;
}

// Identify BOTW sun shadow cascade array (896x896 D16 x 3 layers) and its gather downsample (448x448 R16 x 3 layers).
static inline bool vk_is_botw_shadow_target(uint32_t target, uint32_t width, uint32_t height, uint32_t layers,
                                            uint32_t samples, uint32_t format) {
    if (target != 4u || layers != 3u || samples > 1u) return false;
    return (width == 896u && height == 896u && format == 0x32u) ||
           (width == 448u && height == 448u && format == 0x6u);
}

// Identify BOTW half-resolution (800x450) render targets used for ambient occlusion, linear depth, and lighting.
// Exact 800x450 compressible non-display 2D / 2D-array targets keep bloom (640x360) and HUD (960x540) untouched.
static inline bool vk_is_botw_half_scene_target(uint32_t target, uint32_t width, uint32_t height, uint32_t samples,
                                                uint32_t flags) {
    return (target == 1u || target == 4u) && samples <= 1u && (flags & 8u) != 0u && (flags & 1u) == 0u &&
           width == 800u && height == 450u;
}

// Identify BOTW quarter-resolution (400x225 f0x1) SSAO blur scratch targets (allocated without COMPRESSIBLE flags).
static inline bool vk_is_botw_ssao_quarter_target(uint32_t target, uint32_t width, uint32_t height, uint32_t samples,
                                                  uint32_t format) {
    return target == 1u && samples <= 1u && width == 400u && height == 225u && format == 0x1u;
}

#endif
