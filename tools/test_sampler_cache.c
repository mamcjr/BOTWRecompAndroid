#include <assert.h>
#include <stdio.h>
#include "../runtime/nvn/vulkan/sampler_cache.h"

typedef struct {
    int64_t live;
    uint64_t next_id;
} FakeSamplerCtx;

static uint64_t fake_make(const NvnSamplerDesc *d, bool compare, bool force_nearest, void *ctx) {
    (void)d;
    (void)compare;
    (void)force_nearest;
    FakeSamplerCtx *fc = (FakeSamplerCtx *)ctx;
    fc->live++;
    return ++fc->next_id;
}

static uint64_t fake_make_ex(const NvnSamplerDesc *d, bool compare, bool force_nearest, uint8_t aniso_override, void *ctx) {
    (void)aniso_override;
    return fake_make(d, compare, force_nearest, ctx);
}

static uint64_t fake_make_ex2(const NvnSamplerDesc *d, bool compare, bool force_nearest, uint8_t aniso_override,
                              uint8_t lod_bias_mode, void *ctx) {
    (void)aniso_override;
    (void)lod_bias_mode;
    return fake_make(d, compare, force_nearest, ctx);
}

static void fake_destroy(uint64_t handle, void *ctx) {
    assert(handle != 0);
    FakeSamplerCtx *fc = (FakeSamplerCtx *)ctx;
    fc->live--;
    assert(fc->live >= 0);
}

int main(void) {
    SamplerCache c = {0};
    FakeSamplerCtx fc = {0};

    // 1. Value deduplication across distinct addresses, backend pointers, and -0.0f/+0.0f.
    NvnSamplerDesc a = {
        .min_filter = 3, .mag_filter = 1, .wrap = {7, 7, 0},
        .lod_min = 0.0f, .lod_max = 12.0f, .lod_bias = -0.0f,
        .max_aniso = 4.0f, .border = {0.0f, -0.0f, 1.0f, 1.0f},
        .backend = (void *)0x1111,
    };
    NvnSamplerDesc b = a;
    b.lod_min = -0.0f;
    b.lod_bias = 0.0f;
    b.border[0] = -0.0f;
    b.border[1] = 0.0f;
    b.backend = (void *)0x2222;

    uint64_t h1 = sampler_cache_get_or_create(&c, &a, true, false, fake_make, &fc);
    uint64_t h2 = sampler_cache_get_or_create(&c, &b, true, false, fake_make, &fc);
    uint64_t h3 = sampler_cache_get_or_create(&c, &a, false, false, fake_make, &fc);  // compare_mode==0 collapses
    assert(h1 != 0 && h1 == h2 && h1 == h3);
    assert(fc.live == 1 && c.creates == 1 && c.hits == 2);

    // 2. Compare vs plain when compare_mode != 0, and force_nearest isolation.
    NvnSamplerDesc cmp = a;
    cmp.compare_mode = 2;
    cmp.compare_func = 3;
    uint64_t hc = sampler_cache_get_or_create(&c, &cmp, true, false, fake_make, &fc);
    uint64_t hp = sampler_cache_get_or_create(&c, &cmp, false, false, fake_make, &fc);
    uint64_t hn = sampler_cache_get_or_create(&c, &cmp, true, true, fake_make, &fc);
    assert(hc != h1 && hc != hp && hc != hn && hp != hn);
    assert(fc.live == 4 && c.creates == 4);

    // 3. Slot overwrite / pointer ABA safety at the same stack address.
    NvnSamplerDesc slot = a;
    uint64_t sn1 = sampler_cache_get_or_create(&c, &slot, true, true, fake_make, &fc);
    assert(sn1 != 0 && sn1 != h1);
    slot.wrap[0] = 1;
    slot.lod_max = 6.0f;
    uint64_t sn2 = sampler_cache_get_or_create(&c, &slot, true, true, fake_make, &fc);
    assert(sn2 != sn1);
    slot = a;
    uint64_t sn1_again = sampler_cache_get_or_create(&c, &slot, true, true, fake_make, &fc);
    assert(sn1_again == sn1);

    sampler_cache_reset(&c, fake_destroy, &fc);
    assert(fc.live == 0 && c.count == 0 && c.capacity == 0 && c.entries == NULL);

    // 4. Growth beyond 256 keys (400 distinct samplers) + 100% cache hit on re-lookup.
    uint64_t ids[400];
    for (int i = 0; i < 400; i++) {
        NvnSamplerDesc d = {
            .min_filter = (uint32_t)(i & 7),
            .mag_filter = (uint32_t)((i >> 3) & 1),
            .wrap = {(uint32_t)(i % 7), (uint32_t)((i / 7) % 7), 0},
            .lod_max = (float)(i / 49),
        };
        ids[i] = sampler_cache_get_or_create(&c, &d, false, false, fake_make, &fc);
        assert(ids[i] != 0);
    }
    assert(c.count == 400 && fc.live == 400 && c.capacity >= 512);
    size_t prev_creates = c.creates;
    for (int i = 0; i < 400; i++) {
        NvnSamplerDesc d = {
            .min_filter = (uint32_t)(i & 7),
            .mag_filter = (uint32_t)((i >> 3) & 1),
            .wrap = {(uint32_t)(i % 7), (uint32_t)((i / 7) % 7), 0},
            .lod_max = (float)(i / 49),
        };
        uint64_t got = sampler_cache_get_or_create(&c, &d, false, false, fake_make, &fc);
        assert(got == ids[i]);
    }
    assert(c.creates == prev_creates);
    sampler_cache_reset(&c, fake_destroy, &fc);
    assert(fc.live == 0);

    // 5. Five reboot reset cycles with 0 leaked samplers.
    for (int r = 0; r < 5; r++) {
        for (int i = 0; i < 80; i++) {
            NvnSamplerDesc d = {.min_filter = (uint32_t)(i & 7), .lod_bias = (float)i * 0.25f};
            sampler_cache_get_or_create(&c, &d, true, (i & 1) != 0, fake_make, &fc);
        }
        assert(fc.live == 80 && c.count == 80);
        sampler_cache_reset(&c, fake_destroy, &fc);
        assert(fc.live == 0 && c.count == 0 && c.capacity == 0 && c.entries == NULL);
    }

    // 6. L1D fast cache hit, backend-pointer invariance, ABA field mutation invalidation, and reset clear.
    {
        NvnSamplerDesc aba = {.min_filter = 2, .mag_filter = 1, .lod_max = 8.0f, .backend = (void *)0x1111};
        uint64_t l1_first = sampler_cache_get_or_create(&c, &aba, false, false, fake_make, &fc);
        assert(fc.live == 1);
        size_t prev_creates = c.creates;
        size_t prev_hits = c.hits;
        aba.backend = (void *)0x2222;
        uint64_t l1_hit_diff_backend = sampler_cache_get_or_create(&c, &aba, false, false, fake_make, &fc);
        assert(l1_hit_diff_backend == l1_first && c.creates == prev_creates && c.hits == prev_hits + 1);
        // Mutate immutable field in-place (ABA pointer reuse): MUST miss L1 and create new sampler.
        aba.mag_filter = 2;
        uint64_t l1_aba_miss = sampler_cache_get_or_create(&c, &aba, false, false, fake_make, &fc);
        assert(l1_aba_miss != l1_first && c.creates == prev_creates + 1 && fc.live == 2);
        // Reset MUST clear L1 too so calling again with same pointer & unchanged fields re-creates safely.
        sampler_cache_reset(&c, fake_destroy, &fc);
        assert(fc.live == 0);
        uint64_t l1_post_reset = sampler_cache_get_or_create(&c, &aba, false, false, fake_make, &fc);
        assert(l1_post_reset != l1_aba_miss && fc.live == 1);
        sampler_cache_reset(&c, fake_destroy, &fc);
        assert(fc.live == 0);
    }

    // 7. Opt-in anisotropy override key isolation & eligibility filter.
    {
        NvnSamplerDesc world = {.min_filter = 5, .mag_filter = 1, .lod_max = 12.0f, .max_aniso = 1.0f};
        NvnSamplerDesc ui = {.min_filter = 1, .mag_filter = 1, .lod_max = 12.0f, .max_aniso = 1.0f};
        NvnSamplerDesc single_mip = {.min_filter = 5, .mag_filter = 1, .lod_max = 1.0f, .max_aniso = 1.0f};
        NvnSamplerDesc zero_mip = {.min_filter = 5, .mag_filter = 1, .lod_max = 0.0f, .max_aniso = 1.0f};
        NvnSamplerDesc shadow = {.min_filter = 3, .mag_filter = 1, .lod_max = 12.0f, .compare_mode = 2};
        assert(vk_sampler_aniso_override_ok(&world, false, false));
        assert(!vk_sampler_aniso_override_ok(&world, false, true));
        assert(!vk_sampler_aniso_override_ok(&ui, false, false));
        assert(!vk_sampler_aniso_override_ok(&single_mip, false, false));
        assert(!vk_sampler_aniso_override_ok(&zero_mip, false, false));
        assert(!vk_sampler_aniso_override_ok(&shadow, true, false));
        assert(vk_sampler_aniso_override_ok(&shadow, false, false));

        uint64_t o0 = sampler_cache_get_or_create_ex(&c, &world, false, false, 0, fake_make_ex, &fc);
        uint64_t o8 = sampler_cache_get_or_create_ex(&c, &world, false, false, 8, fake_make_ex, &fc);
        uint64_t o8_hit = sampler_cache_get_or_create_ex(&c, &world, false, false, 8, fake_make_ex, &fc);
        uint64_t ou0 = sampler_cache_get_or_create_ex(&c, &ui, false, false, 0, fake_make_ex, &fc);
        uint64_t ou8 = sampler_cache_get_or_create_ex(&c, &ui, false, false, 8, fake_make_ex, &fc);
        assert(o0 != 0 && o8 != 0 && o0 != o8 && o8 == o8_hit);
        assert(ou0 != 0 && ou0 == ou8);
        assert(fc.live == 3);
        sampler_cache_reset(&c, fake_destroy, &fc);
        assert(fc.live == 0);
        SamplerCacheKey k0 = sampler_cache_make_key_ex(&world, false, false, 0);
        SamplerCacheKey k8 = sampler_cache_make_key_ex(&world, false, false, 8);
        assert(k0.aniso_override == 0 && k8.aniso_override == 8);
        assert(sampler_key_hash(&k0) != sampler_key_hash(&k8));
        SamplerCacheKey ku = sampler_cache_make_key_ex(&ui, false, false, 8);
        assert(ku.aniso_override == 0);
        SamplerCacheKey km1 = sampler_cache_make_key_ex(&single_mip, false, false, 8);
        assert(km1.aniso_override == 0);

        // 8. World-3D texture gating, shared-sampler slot check, LOD bias clamp, and ex2 L1 separation.
        assert(sizeof(SamplerCacheKey) == 68);
        assert(vk_sampler_world3d_tex_ok(1u, 4u, false, false, false));
        assert(vk_sampler_world3d_tex_ok(4u, 8u, false, false, false));
        assert(!vk_sampler_world3d_tex_ok(2u, 4u, false, false, false));
        assert(!vk_sampler_world3d_tex_ok(8u, 4u, false, false, false));
        assert(!vk_sampler_world3d_tex_ok(1u, 1u, false, false, false));
        assert(!vk_sampler_world3d_tex_ok(1u, 4u, true, false, false));
        assert(!vk_sampler_world3d_tex_ok(1u, 4u, false, true, false));
        assert(!vk_sampler_world3d_tex_ok(1u, 4u, false, false, true));

        const bool all_ok[3] = {true, true, true};
        const bool mixed_ok[3] = {true, false, true};
        const bool single_bad[1] = {false};
        assert(vk_sampler_shared_world3d_ok(all_ok, 3));
        assert(!vk_sampler_shared_world3d_ok(mixed_ok, 3));
        assert(!vk_sampler_shared_world3d_ok(single_bad, 1));
        assert(!vk_sampler_shared_world3d_ok(all_ok, 0));
        assert(!vk_sampler_shared_world3d_ok(NULL, 1));

        assert(vk_sampler_apply_lod_bias(0.25f, 0u, 15.0f) == 0.25f);
        float lb = vk_sampler_apply_lod_bias(0.0f, 1u, 15.0f);
        assert(lb > -0.586f && lb < -0.584f);
        assert(vk_sampler_apply_lod_bias(-15.0f, 1u, 15.0f) == -15.0f);
        assert(vk_sampler_apply_lod_bias(20.0f, 1u, 15.0f) == 15.0f);

        uint64_t l0 = sampler_cache_get_or_create_ex2(&c, &world, false, false, 4, 0, fake_make_ex2, &fc);
        uint64_t l1 = sampler_cache_get_or_create_ex2(&c, &world, false, false, 4, 1, fake_make_ex2, &fc);
        uint64_t l0_hit = sampler_cache_get_or_create_ex2(&c, &world, false, false, 4, 0, fake_make_ex2, &fc);
        uint64_t l1_hit = sampler_cache_get_or_create_ex2(&c, &world, false, false, 4, 1, fake_make_ex2, &fc);
        assert(l0 != 0 && l1 != 0 && l0 != l1 && l0 == l0_hit && l1 == l1_hit);
        uint64_t sm0 = sampler_cache_get_or_create_ex2(&c, &single_mip, false, false, 4, 0, fake_make_ex2, &fc);
        uint64_t sm1 = sampler_cache_get_or_create_ex2(&c, &single_mip, false, false, 4, 1, fake_make_ex2, &fc);
        assert(sm0 != 0 && sm0 == sm1);
        SamplerCacheKey kb0 = sampler_cache_make_key_ex2(&world, false, false, 4, 0);
        SamplerCacheKey kb1 = sampler_cache_make_key_ex2(&world, false, false, 4, 1);
        assert(kb0.lod_bias_mode == 0 && kb1.lod_bias_mode == 1);
        assert(sampler_key_hash(&kb0) != sampler_key_hash(&kb1));
        assert(fc.live == 3);
        sampler_cache_reset(&c, fake_destroy, &fc);
        assert(fc.live == 0);
    }

    printf("test_sampler_cache: PASS\n");
    return 0;
}
