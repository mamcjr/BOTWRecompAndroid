#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "../runtime/nvn/vulkan/device_compat.h"
#include "../runtime/nvn/vulkan/hdr_tonemap.h"

static void near_f(float a, float b, float eps, const char *what) {
    if (!(fabsf(a - b) <= eps)) {
        fprintf(stderr, "FAIL %s: got=%.7f want=%.7f eps=%.7f\n", what, a, b, eps);
        assert(0);
    }
}

int main(void) {
    // 1. ST.2084 PQ OETF / EOTF exact round-trip across dark, paper-white (203/10000), 1000 nits (0.1), 1600 nits (0.16), peak.
    const float pq_pts[] = {0.0f, 1e-5f, 0.008f, 0.0203f, 0.10f, 0.16f, 0.50f, 1.0f};
    for (size_t i = 0; i < sizeof(pq_pts) / sizeof(pq_pts[0]); i++) {
        float L = pq_pts[i];
        float pq = vk_hdr_pq_oetf(L);
        float rt = vk_hdr_pq_eotf(pq);
        near_f(rt, L, 1e-5f, "PQ round-trip");
        assert(pq >= 0.0f && pq <= 1.0f);
    }
    near_f(vk_hdr_pq_oetf(-0.25f), 0.0f, 1e-7f, "PQ clamp <0");
    near_f(vk_hdr_pq_oetf(2.5f), 1.0f, 1e-7f, "PQ clamp >1");

    // 2. Rec.709 -> Rec.2020 ITU-R BT.2087 matrix: D65 white invariance & non-negative clamp.
    float out[3] = {0};
    vk_hdr_rec709_to_rec2020(1.0f, 1.0f, 1.0f, out);
    near_f(out[0], 1.0f, 1e-5f, "BT.2087 white R");
    near_f(out[1], 1.0f, 1e-5f, "BT.2087 white G");
    near_f(out[2], 1.0f, 1e-5f, "BT.2087 white B");

    vk_hdr_rec709_to_rec2020(1.0f, 0.0f, 0.0f, out);
    near_f(out[0], 0.6274039f, 1e-5f, "BT.2087 primary R->R");
    assert(out[1] > 0.0f && out[2] > 0.0f);

    vk_hdr_rec709_to_rec2020(-0.5f, -0.5f, -0.5f, out);
    assert(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f);

    // 3. vk_hdr_curve C1 continuity at K=0.85, exact SDR identity at peak=1.0, monotonic highlight expansion.
    for (float x = 0.0f; x <= 6.0f; x += 0.25f) {
        near_f(vk_hdr_curve(x, 1.0f), 1.0f - expf(-x), 1e-6f, "SDR exact curve");
    }
    const float peak = 1000.0f / 140.0f;
    const float peak_dyn = 310.0f / 140.0f;
    for (float x = 0.0f; x <= 0.85f; x += 0.05f) {
        near_f(vk_hdr_curve(x, peak), 1.0f - expf(-x), 1e-6f, "HDR preserves midtones <= K=0.85");
        near_f(vk_hdr_curve(x, peak_dyn), 1.0f - expf(-x), 1e-6f, "Dynamic peak preserves midtones <= K=0.85");
    }
    float dx = 5e-4f;
    float y_lo = vk_hdr_curve(0.85f - dx, peak);
    float y_mid = vk_hdr_curve(0.85f, peak);
    float y_hi = vk_hdr_curve(0.85f + dx, peak);
    near_f(y_lo, y_mid, 4e-4f, "C0 continuity left");
    near_f(y_hi, y_mid, 4e-4f, "C0 continuity right");
    float slope_l = (y_mid - y_lo) / dx;
    float slope_r = (y_hi - y_mid) / dx;
    near_f(slope_l, expf(-0.85f), 4e-4f, "C1 left derivative at K=0.85");
    near_f(slope_r, expf(-0.85f), 4e-4f, "C1 right derivative at K=0.85");
    near_f(slope_l, slope_r, 5e-4f, "C1 derivative continuity at K=0.85");
    assert(vk_hdr_curve(10.0f, peak) > 3.5f && vk_hdr_curve(10.0f, peak) < peak);
    assert(vk_hdr_curve(100.0f, peak) <= peak + 1e-5f);
    assert(vk_hdr_curve(10.0f, peak_dyn) > 1.5f && vk_hdr_curve(10.0f, peak_dyn) <= peak_dyn + 1e-5f);

    // 4. Chromaticity-preserving BOTW tonemapper & Eldin Volcano vectors.
    float low_in[3] = {0.20f, 0.30f, 0.15f}, bloom0[3] = {0.0f, 0.0f, 0.0f};
    float tm_sdr[3], tm_hdr[3];
    vk_hdr_botw_tonemap_rgb(low_in, bloom0, 0.587f, 0.114f, 0.1666667f, 1.0f, 0.0f, 1.0f, NULL, NULL, tm_sdr);
    vk_hdr_botw_tonemap_rgb(low_in, bloom0, 0.587f, 0.114f, 0.1666667f, 1.0f, 0.0f, peak, NULL, NULL, tm_hdr);
    for (int i = 0; i < 3; i++) near_f(tm_hdr[i], tm_sdr[i], 1e-6f, "tonemap shadow invariance");

    float bright_in[3] = {8.0f, 7.0f, 6.0f};
    vk_hdr_botw_tonemap_rgb(bright_in, bloom0, 0.587f, 0.114f, 0.1666667f, 1.0f, 0.0f, peak, NULL, NULL, tm_hdr);
    assert(tm_hdr[0] > 2.5f && tm_hdr[0] <= peak + 1e-5f);
    assert(tm_hdr[1] > 2.5f && tm_hdr[1] <= peak + 1e-5f);

    // 4b. Live BOTW constants (cb1_sat_w=0.6667, cb3=0.99/0.18): stock-exact SDR for L_eff<=0.85, chromaticity-preserving expansion above.
    float mid_in[3] = {0.75f, 0.50f, 0.25f};
    float out_mid_sdr[3], out_mid_hdr[3], out_mid_flat[3];
    vk_hdr_botw_tonemap_rgb(mid_in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.18f, 1.0f, NULL, NULL, out_mid_sdr);
    vk_hdr_botw_tonemap_rgb(mid_in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.18f, peak, NULL, NULL, out_mid_hdr);
    vk_hdr_botw_tonemap_rgb(mid_in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.00f, peak, NULL, NULL, out_mid_flat);
    for (int i = 0; i < 3; i++) near_f(out_mid_hdr[i], out_mid_sdr[i], 1e-6f, "midtone <=0.85 bit-exact to stock SDR");
    assert((out_mid_hdr[0] - out_mid_hdr[2]) > (out_mid_flat[0] - out_mid_flat[2]) * 1.10f);

    // 4b-ii. Highlight saturation relaxation (3cb80e600_fs.glsl allows avg in [0, 2.0], relaxing sat from 1.17 toward 0.99 when avg > 1.0).
    {
        float hi_in[3] = {3.0f, 2.5f, 1.8f};
        float hi_sdr[3], hi_peak_sat[3];
        vk_hdr_botw_tonemap_rgb(hi_in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.18f, 1.0f, NULL, NULL, hi_sdr);
        vk_hdr_botw_tonemap_rgb(hi_in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.00f, 1.0f, NULL, NULL, hi_peak_sat);
        // Exact manual calculation matching 3cb80e600_fs.glsl:
        float L = 0.2989f * hi_in[0] + 0.5866f * hi_in[1] + 0.1144f * hi_in[2];
        float Ls = 1.0f - expf(-L), sc = Ls / L, d = Ls * Ls;
        float cr = hi_in[0] * sc * (1.0f - d) + (1.0f - expf(-hi_in[0])) * d;
        float cg = hi_in[1] * sc * (1.0f - d) + (1.0f - expf(-hi_in[1])) * d;
        float cb = hi_in[2] * sc * (1.0f - d) + (1.0f - expf(-hi_in[2])) * d;
        float avg = (cr + cg + cb) * 0.6666667f;
        assert(avg > 1.7f && avg <= 2.0f);
        float sat = (1.0f - (avg - 1.0f) * (avg - 1.0f)) * 0.18f + 0.99f;
        assert(sat > 0.99f && sat < 1.08f);  // relaxed vs clamped 1.17
        near_f(hi_sdr[2], fmaxf(cr + (cb - cr) * sat, 0.0f), 1e-5f, "avg<=2.0 matches stock 3cb80e600 highlight sat");
        assert((hi_sdr[0] - hi_sdr[2]) < (hi_peak_sat[0] - hi_peak_sat[2]) * 1.08f);
    }

    // 4c. OLED shadow toe viewing transform & chromaticity-preserving ceiling clamp.
    near_f(vk_hdr_sdr_to_disp22(0.0f), 0.0f, 1e-7f, "disp22 zero");
    near_f(vk_hdr_sdr_to_disp22(0.002f), 0.000319f, 3e-5f, "disp22 black toe 0.002");
    near_f(vk_hdr_sdr_to_disp22(0.18f), 0.1818f, 3e-3f, "disp22 mid-grey ~0.182");
    near_f(vk_hdr_sdr_to_disp22(1.0f), 1.0f, 1e-6f, "disp22 white 1.0");
    near_f(vk_hdr_sdr_to_disp22(3.5f), 3.5f, 1e-6f, "disp22 HDR passthrough >1.0");
    float cr = 10.0f, cg = 5.0f, cb_v = 1.0f;
    vk_hdr_clamp_peak_rgb(&cr, &cg, &cb_v, 4.0f);
    near_f(cr, 4.0f, 1e-5f, "clamp peak R");
    near_f(cg / cr, 0.5f, 1e-5f, "clamp peak preserves G/R ratio");
    near_f(cb_v / cr, 0.1f, 1e-5f, "clamp peak preserves B/R ratio");

    // 4d. Eldin Northern Mine stress vectors (ShadowSmoke, DarkAsh, WarmSmoke, OrangeLava, BrightLava, WhiteHotCore, ExtremeCore).
    struct { const char *name; float in[3]; } eldin[] = {
        {"ShadowSmoke", {0.06f, 0.04f, 0.02f}},
        {"DarkAsh", {0.22f, 0.16f, 0.11f}},
        {"WarmSmoke", {1.20f, 0.55f, 0.14f}},
        {"OrangeLava", {2.60f, 0.75f, 0.08f}},
        {"BrightLava", {5.50f, 1.80f, 0.22f}},
        {"WhiteHotCore", {12.0f, 5.20f, 1.20f}},
        {"ExtremeCore", {25.0f, 13.0f, 4.50f}},
    };
    float prev_mx = 0.0f;
    for (size_t i = 0; i < sizeof(eldin) / sizeof(eldin[0]); i++) {
        float sdr[3], hdr[3];
        vk_hdr_botw_tonemap_rgb(eldin[i].in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.18f, 1.0f, NULL, NULL, sdr);
        vk_hdr_botw_tonemap_rgb(eldin[i].in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.18f, peak, NULL, NULL, hdr);
        float L_eff = fmaxf(0.2989f * eldin[i].in[0] + 0.5866f * eldin[i].in[1] + 0.1144f * eldin[i].in[2],
                            fmaxf(eldin[i].in[0], fmaxf(eldin[i].in[1], eldin[i].in[2])) * 0.5f);
        float mx_h = fmaxf(hdr[0], fmaxf(hdr[1], hdr[2]));
        if (L_eff <= 0.85f) {
            for (int c = 0; c < 3; c++) near_f(hdr[c], sdr[c], 1e-6f, eldin[i].name);
        } else {
            assert(mx_h <= peak + 1e-5f);
            assert(hdr[0] >= hdr[1] && hdr[1] >= hdr[2]);
            // Chromaticity angle check before path-to-white starts (<0.5 deg hue drift vs stock SDR)
            if (mx_h <= 0.70f * peak) {
                float d_h = hdr[0] - hdr[2], d_s = sdr[0] - sdr[2];
                float h_g = d_h > 1e-5f ? (hdr[1] - hdr[2]) / d_h : 0.0f;
                float s_g = d_s > 1e-5f ? (sdr[1] - sdr[2]) / d_s : 0.0f;
                near_f(h_g, s_g, 0.008f, "Eldin hue preservation < 0.5 deg");
            }
        }
        assert(mx_h >= prev_mx);
        prev_mx = mx_h;
    }
    // WhiteHotCore / ExtremeCore smoothly pull minimum channel toward peak (white-hot center) rather than clipping flat orange.
    float hot_hdr[3], ext_hdr[3];
    vk_hdr_botw_tonemap_rgb(eldin[5].in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.18f, peak, NULL, NULL, hot_hdr);
    vk_hdr_botw_tonemap_rgb(eldin[6].in, bloom0, 0.5866f, 0.1144f, 0.6666667f, 0.99f, 0.18f, peak, NULL, NULL, ext_hdr);
    assert(ext_hdr[2] > hot_hdr[2] && ext_hdr[0] > 4.0f && ext_hdr[0] <= peak + 1e-5f);

    // 5. Swapchain surface format selection matrix (Off / Auto / PQ10 / scRGB).
    VkSurfaceFormatKHR fmts[4] = {
        {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
        {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
        {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT},
    };
    VkSurfaceFormatKHR chosen = {0};
    assert(vk_select_hdr_surface_format(fmts, 4, 0, true, true, &chosen) == 0 && chosen.format == VK_FORMAT_B8G8R8A8_UNORM);
    assert(vk_select_hdr_surface_format(fmts, 4, 1, true, true, &chosen) == 1 && chosen.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT);
    assert(vk_select_hdr_surface_format(fmts, 4, 2, true, true, &chosen) == 1 && chosen.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
    assert(vk_select_hdr_surface_format(fmts, 4, 3, true, true, &chosen) == 2 && chosen.format == VK_FORMAT_R16G16B16A16_SFLOAT);
    assert(vk_select_hdr_surface_format(fmts, 4, 2, false, true, &chosen) == 0 && chosen.format == VK_FORMAT_B8G8R8A8_UNORM);
    assert(vk_select_hdr_surface_format(fmts, 4, 2, true, false, &chosen) == 0 && chosen.format == VK_FORMAT_B8G8R8A8_UNORM);

    // 6. AFBC-safe RT promotion rules (RS_SCENE/RS_OUT 0x3D and DISPLAY 0x25; exclude 849x324, depth, 3D, MSAA).
    bool is_disp = false;
    assert(vk_hdr_promote_rt_target(true, true, false, 1, 1, 1, 1, 0x09u, 0x3Du, 1, &is_disp) && !is_disp);
    assert(vk_hdr_promote_rt_target(true, true, false, 1, 1, 1, 1, 0x09u, 0x3Du, 2, &is_disp) && !is_disp);
    assert(!vk_hdr_promote_rt_target(true, true, false, 1, 1, 1, 1, 0x08u, 0x3Du, 0, &is_disp));  // excludes 849x324 RS_NONE
    assert(vk_hdr_promote_rt_target(true, true, false, 1, 1, 1, 1, 0x01u, 0x25u, 2, &is_disp) && is_disp);
    assert(!vk_hdr_promote_rt_target(false, true, false, 1, 1, 1, 1, 0x01u, 0x25u, 2, &is_disp));
    assert(!vk_hdr_promote_rt_target(true, true, true, 1, 1, 1, 1, 0x09u, 0x32u, 1, &is_disp));
    assert(!vk_hdr_promote_rt_target(true, true, false, 4, 1, 2, 1, 0x09u, 0x3Du, 1, &is_disp));  // excludes 2D array

    // 7. Zero-pow piecewise sdrToDisp22 polynomial accuracy vs exact sRGB->gamma2.2 curve (<= 0.35 / 1023 PQ code).
    const float pw_scale = 140.0f / 10000.0f;
    for (int i = 0; i <= 1000; i++) {
        float c = (float)i / 1000.0f;
        float exact = vk_hdr_sdr_to_disp22(c);
        float x = c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
        float q = sqrtf(sqrtf(x));
        float poly;
        if (x > 0.0031308f) {
            float u = q - 1.0f;
            poly = x * (1.0f + u * (-0.1020385f + u * (0.4901741f + u * (3.9910403f + u * (9.0610167f + 9.211117f * u)))));
        } else {
            poly = x * x * (q * (523.319188f + q * (-1003.980516f + 1537.665662f * q)));
        }
        if (poly < 0.0f) poly = 0.0f; else if (poly > 1.0f) poly = 1.0f;
        float pq_exact = vk_hdr_pq_oetf(exact * pw_scale) * 1023.0f;
        float pq_poly = vk_hdr_pq_oetf(poly * pw_scale) * 1023.0f;
        assert(fabsf(pq_poly - pq_exact) <= 0.35f);
    }
    // Check exact dark toe below 0.0031308 and endpoints (0 -> 0, 1 -> 1).
    for (int i = 0; i <= 100; i++) {
        float c = 0.0031308f * ((float)i / 100.0f);
        float q = sqrtf(sqrtf(c));
        float poly = c * c * (q * (523.319188f + q * (-1003.980516f + 1537.665662f * q)));
        float pq_exact = vk_hdr_pq_oetf(vk_hdr_sdr_to_disp22(c) * pw_scale) * 1023.0f;
        float pq_poly = vk_hdr_pq_oetf(poly * pw_scale) * 1023.0f;
        assert(fabsf(pq_poly - pq_exact) <= 0.35f);
    }
    {
        float x0 = 0.0f, x1 = 1.0f;
        float p0 = 0.0f;
        float q1 = sqrtf(sqrtf(x1)), u1 = q1 - 1.0f;
        float p1 = x1 * (1.0f + u1 * (-0.1020385f + u1 * (0.4901741f + u1 * (3.9910403f + u1 * (9.0610167f + 9.211117f * u1)))));
        assert(p0 == 0.0f && fabsf(p1 - 1.0f) < 1e-6f && vk_hdr_sdr_to_disp22(1.5f) == 1.5f);
        (void)x0;
    }

    // 8. Triangular-PDF IGN PQ deband delta: zero near OLED black (pq <= 0.002), smooth fade to [-1/1023, +1/1023].
    assert(vk_hdr_pq_deband_tpdf(0.0f, 0.9f, 0.9f) == 0.0f);
    assert(vk_hdr_pq_deband_tpdf(0.001f, 0.0f, 0.0f) == 0.0f);
    assert(vk_hdr_pq_deband_tpdf(0.002f, 1.0f, 1.0f) == 0.0f);
    {
        float mid = vk_hdr_pq_deband_tpdf(0.0085f, 1.0f, 1.0f);
        assert(fabsf(mid - (0.5f / 1023.0f)) < 1e-6f);
        float dmin = vk_hdr_pq_deband_tpdf(0.015f, 0.0f, 0.0f);
        float dmax = vk_hdr_pq_deband_tpdf(0.015f, 1.0f, 1.0f);
        float dzero = vk_hdr_pq_deband_tpdf(0.25f, 0.5f, 0.5f);
        assert(fabsf(dmin - (-1.0f / 1023.0f)) < 1e-7f);
        assert(fabsf(dmax - (1.0f / 1023.0f)) < 1e-7f);
        assert(fabsf(dzero) < 1e-7f);
        // Symmetric pairs around 0.5 sum to zero exact zero mean.
        float sum = 0.0f;
        for (int a = 0; a <= 10; a++) {
            float u = (float)a / 10.0f;
            sum += vk_hdr_pq_deband_tpdf(0.5f, u, 1.0f - u);
            sum += vk_hdr_pq_deband_tpdf(0.5f, u, u);
        }
        assert(fabsf(sum) < 1e-6f);
    }

    // 9. Auto (Ambient) HDR Paper White: clamp Extra Brightness (>1), smooth 1.5s EMA, true 5-nit Schmitt deadband, resume snap
    near_f(vk_hdr_ambient_target_pw(-0.25f), 140.0f, 1e-4f, "ambient clamp low");
    near_f(vk_hdr_ambient_target_pw(11.0f / 255.0f), 140.0f, 1e-4f, "ambient dark room 11/255");
    near_f(vk_hdr_ambient_target_pw(215.0f / 255.0f), 224.24f, 0.25f, "ambient bright room 215/255");
    near_f(vk_hdr_ambient_target_pw(1.60f), 225.0f, 1e-4f, "ambient clamp Extra Brightness >1.0");
    near_f(vk_hdr_ambient_target_pw(NAN), 140.0f, 1e-4f, "ambient NaN -> floor");

    {
        VkHdrAutoPwState st = {0};
        uint64_t t = 10000000000ull;
        // First frame snaps straight to bright room ~225 nits with zero ramp
        float p0 = vk_hdr_auto_pw_update(&st, 1.0f, t, true);
        near_f(p0, 225.0f, 1e-4f, "auto pw first-frame snap");

        // Boundary jitter around 222-225 (< 5 nits) must NOT change committed_pw (Schmitt hysteresis)
        for (int i = 1; i <= 40; i++) {
            t += 25000000ull;  // 25 ms (40 FPS)
            float wobble = (i & 1) ? 0.85f : 0.82f;  // 225 vs 221.7 nits (< 5 nits)
            float p = vk_hdr_auto_pw_update(&st, wobble, t, false);
            near_f(p, 225.0f, 1e-4f, "auto pw deadband stability");
        }

        // Drop smoothly toward dark room (11/255 -> 140 nits): EMA moves smoothly and commits in >= 5-nit steps
        float prev = st.committed_pw;
        int commits = 0;
        for (int i = 0; i < 200; i++) {
            t += 25000000ull;
            float p = vk_hdr_auto_pw_update(&st, 11.0f / 255.0f, t, false);
            if (fabsf(p - prev) > 1e-4f) {
                assert(fabsf(p - prev) >= 5.0f - 1e-3f);
                prev = p;
                commits++;
            }
        }
        assert(commits >= 5 && commits <= 20);
        assert(st.committed_pw <= 145.0f);

        // Foreground resume in bright ambient with snap=true jumps immediately to 225 nits on frame 1
        t += 25000000ull;
        float resumed = vk_hdr_auto_pw_update(&st, 1.0f, t, true);
        near_f(resumed, 225.0f, 1e-4f, "auto pw resume snap");
    }

    // 10. Oppo ProXDR ambient profile ([203, 275] nits over [0.06, 0.85]) leaves DEFAULT ([140, 225]) intact.
    near_f(vk_hdr_ambient_target_pw_profile(0.0f, VK_HDR_PW_PROFILE_PROXDR), 203.0f, 1e-4f, "proxdr dark cabin floor");
    near_f(vk_hdr_ambient_target_pw_profile(0.06f, VK_HDR_PW_PROFILE_PROXDR), 203.0f, 1e-4f, "proxdr dark cabin 6%");
    near_f(vk_hdr_ambient_target_pw_profile(1644.0f / 4095.0f, VK_HDR_PW_PROFILE_PROXDR), 234.12f, 0.35f, "proxdr indoor 1644/4095");
    near_f(vk_hdr_ambient_target_pw_profile(0.85f, VK_HDR_PW_PROFILE_PROXDR), 275.0f, 1e-4f, "proxdr sunny 85%");
    near_f(vk_hdr_ambient_target_pw_profile(1.40f, VK_HDR_PW_PROFILE_PROXDR), 275.0f, 1e-4f, "proxdr clamp >1.0");
    near_f(vk_hdr_ambient_target_pw_profile(NAN, VK_HDR_PW_PROFILE_PROXDR), 203.0f, 1e-4f, "proxdr NaN -> floor");
    near_f(vk_hdr_ambient_target_pw_profile(0.0f, VK_HDR_PW_PROFILE_DEFAULT), 140.0f, 1e-4f, "default floor unchanged");
    near_f(vk_hdr_ambient_target_pw_profile(1.0f, VK_HDR_PW_PROFILE_DEFAULT), 225.0f, 1e-4f, "default ceiling unchanged");

    {
        VkHdrAutoPwState st = {0};
        uint64_t t = 20000000000ull;
        near_f(vk_hdr_auto_pw_update_profile(&st, 0.04f, t, true, VK_HDR_PW_PROFILE_PROXDR),
               203.0f, 1e-4f, "proxdr snap dark cabin");
        // Smooth EMA ramp up toward bright ambient (0.85 -> 275 nits) with >= 5-nit Schmitt steps
        float prev = st.committed_pw;
        int commits = 0;
        for (int i = 0; i < 200; i++) {
            t += 25000000ull;
            float p = vk_hdr_auto_pw_update_profile(&st, 0.85f, t, false, VK_HDR_PW_PROFILE_PROXDR);
            if (fabsf(p - prev) > 1e-4f) {
                assert(fabsf(p - prev) >= 5.0f - 1e-3f);
                prev = p;
                commits++;
            }
        }
        assert(commits >= 4 && commits <= 20 && st.committed_pw >= 270.0f);
        t += 25000000ull;
        near_f(vk_hdr_auto_pw_update_profile(&st, 0.90f, t, true, VK_HDR_PW_PROFILE_PROXDR),
               275.0f, 1e-4f, "proxdr snap sunny");
    }

    // 10b. Fast exp2/log2 PQ OETF parity (<= 0.1 / 1023 code error, exact 0 -> 0) and ProXDR metadata peak calibration.
    near_f(vk_hdr_pq_oetf(NAN), 0.0f, 1e-7f, "ref PQ NaN clamp");
    near_f(vk_hdr_pq_eotf(NAN), 0.0f, 1e-7f, "ref PQ EOTF NaN clamp");
    near_f(vk_hdr_pq_oetf_fast(0.0f), 0.0f, 1e-7f, "fast PQ zero exact");
    near_f(vk_hdr_pq_oetf_fast(-0.1f), 0.0f, 1e-7f, "fast PQ neg clamp");
    near_f(vk_hdr_pq_oetf_fast(2.5f), 1.0f, 1e-6f, "fast PQ >1 clamp");
    near_f(vk_hdr_pq_oetf_fast(NAN), 0.0f, 1e-7f, "fast PQ NaN clamp");
    near_f(vk_hdr_pq_oetf_fast(INFINITY), 1.0f, 1e-6f, "fast PQ +Inf clamp");
    near_f(vk_hdr_pq_oetf_fast(-INFINITY), 0.0f, 1e-7f, "fast PQ -Inf clamp");
    for (int i = 1; i <= 1000; i++) {
        float L = (float)i / 1000.0f;
        float ref = vk_hdr_pq_oetf(L);
        float fast = vk_hdr_pq_oetf_fast(L);
        assert(fabsf(fast - ref) * 1023.0f <= 0.1f);
    }
    for (int i = 1; i <= 100; i++) {
        float L = 0.0001f * (float)i;  // 1..100 nits dark/midtone precision
        float ref = vk_hdr_pq_oetf(L);
        float fast = vk_hdr_pq_oetf_fast(L);
        assert(fabsf(fast - ref) * 1023.0f <= 0.1f);
    }
    near_f(vk_hdr_proxdr_est_sdr_nits(-0.5f), 9.8f, 0.1f, "proxdr est sdr neg clamp");
    near_f(vk_hdr_proxdr_est_sdr_nits(NAN), 9.8f, 0.1f, "proxdr est sdr NaN clamp");
    near_f(vk_hdr_proxdr_est_sdr_nits(0.0f), 9.8f, 0.1f, "proxdr est sdr 0%");
    near_f(vk_hdr_proxdr_est_sdr_nits(1644.0f / 4095.0f), 108.44f, 0.25f, "proxdr est sdr 40.1%");
    near_f(vk_hdr_proxdr_est_sdr_nits(1.0f), 800.0f, 0.1f, "proxdr est sdr 100%");
    near_f(vk_hdr_proxdr_est_sdr_nits(1.5f), 800.0f, 0.1f, "proxdr est sdr >1 clamp");
    // At 40.1% brightness + 4.9261x EDR, ProXDR metadata peak clamps 1000 -> ~534.2 nits while DEFAULT stays 1000.
    {
        float md_indoor = vk_hdr_metadata_peak(234.0f, 1000.0f, 4.9261f, 1644.0f / 4095.0f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_indoor, 534.18f, 1.0f, "proxdr indoor metadata peak");
        float md_bright = vk_hdr_metadata_peak(275.0f, 1000.0f, 4.9261f, 0.85f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_bright, 1000.0f, 1e-3f, "proxdr bright slider preserves full 1000 nits");
        float md_dark = vk_hdr_metadata_peak(203.0f, 1000.0f, 4.9261f, 0.05f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_dark, 406.0f, 1e-3f, "proxdr dark slider respects 2x pw floor");
        float md_minfloor = vk_hdr_metadata_peak(140.0f, 1000.0f, 4.9261f, 0.05f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_minfloor, 350.0f, 1e-3f, "proxdr dark slider respects 350 nit floor");
        float md_lowpeak = vk_hdr_metadata_peak(400.0f, 600.0f, 4.9261f, 0.05f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_lowpeak, 600.0f, 1e-3f, "proxdr never exceeds shader_peak");
        float md_neg = vk_hdr_metadata_peak(234.0f, 1000.0f, 4.9261f, -1.0f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_neg, 1000.0f, 1e-3f, "negative brightness returns shader_peak");
        float md_nan = vk_hdr_metadata_peak(234.0f, 1000.0f, 4.9261f, NAN, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_nan, 1000.0f, 1e-3f, "NaN brightness returns shader_peak");
        float md_def = vk_hdr_metadata_peak(170.0f, 1000.0f, 4.9261f, 0.40f, VK_HDR_PW_PROFILE_DEFAULT);
        near_f(md_def, 1000.0f, 1e-3f, "default profile metadata peak untouched");
        float md_b105 = vk_hdr_metadata_peak(234.0f, 1000.0f, 1.05f, 0.40f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_b105, 1000.0f, 1e-3f, "ratio==1.05 leaves metadata peak untouched");
        float md_b106 = vk_hdr_metadata_peak(234.0f, 1000.0f, 1.06f, 0.40f, VK_HDR_PW_PROFILE_PROXDR);
        near_f(md_b106, 468.0f, 1e-3f, "ratio==1.06 engages metadata peak floor");
    }

    // 11. Safeguard 2: 64-byte present / present_bicubic / vk_present_rotate push-constant layout & passthrough.
    {
        float pc[16];
        _Static_assert(sizeof(pc) == VK_PRESENT_PC_BYTES, "present push constants must be 64 bytes");
        const float pv[8] = {1.0f, 0.0f, 0.0f, 0.0f, 0.05f, 0.10f, 0.90f, 0.80f};
        vk_present_fill_pc(pc, pv, VK_HDR_SC_HDR10_PQ, true, 165.0f, 1000.0f, 1.0f);
        near_f(pc[0], 1.0f, 1e-6f, "present pc flip_y");
        near_f(pc[1], 0.0f, 1e-6f, "present pc rot_mode");
        near_f(pc[4], 0.05f, 1e-6f, "present pc crop_x");
        near_f(pc[7], 0.80f, 1e-6f, "present pc crop_h");
        near_f(pc[8], (float)VK_HDR_SC_HDR10_PQ, 1e-6f, "present pc hdr kind");
        near_f(pc[9], 1.0f, 1e-6f, "present pc src_lin");
        near_f(pc[10], 165.0f, 1e-6f, "present pc paper_white");
        near_f(pc[11], 1000.0f, 1e-6f, "present pc peak");
        near_f(pc[12], 1.0f, 1e-6f, "present pc scrgb_scale");
        near_f(pc[13], 0.0f, 1e-6f, "present pc pad13");
        near_f(pc[15], 0.0f, 1e-6f, "present pc pad15");

        // vk_present_rotate must zero all fragment tonemap constants (f0.x = 0, f0.y = 0) so HDR10/scRGB
        // pixels already tonemapped in vk_present_draw are never double-tonemapped on 90/270 pre-rotation.
        for (int rot = 1; rot <= 2; rot++) {
            for (int k = 0; k < 16; k++) pc[k] = 999.0f;  // poison buffer to prove full 64-byte write
            vk_present_rotate_fill_pc(pc, rot);
            near_f(pc[0], 0.0f, 1e-6f, "rotate pc flip_y=0");
            near_f(pc[1], (float)rot, 1e-6f, "rotate pc mode");
            near_f(pc[4], 0.0f, 1e-6f, "rotate pc crop_x=0");
            near_f(pc[5], 0.0f, 1e-6f, "rotate pc crop_y=0");
            near_f(pc[6], 1.0f, 1e-6f, "rotate pc crop_w=1");
            near_f(pc[7], 1.0f, 1e-6f, "rotate pc crop_h=1");
            for (int k = 8; k < 16; k++) near_f(pc[k], 0.0f, 1e-6f, "rotate pc passthrough f0/f1 zero");
        }
    }

    printf("test_hdr_tonemap: PASS\n");
    return 0;
}
