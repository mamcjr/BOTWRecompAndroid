// Instance divisor decision and mapping (runtime/nvn/vulkan/vk_divisor.h) and the dynamic vertex input builder
// (dyn_vi.h) that uses it, without a GPU. The static path (exec.c's pipeline keys) maps each stream through the same
// vk_divisor_map; static_key() below mirrors that loop.
//   tools/test_android_runtime.ps1 (on a phone), or on a host with the Vulkan headers:
//   cc -std=gnu11 -Wall -Wextra -Iruntime/nvn/vulkan tools/test_vk_divisor.c -o test_vk_divisor && ./test_vk_divisor
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "../runtime/nvn/vulkan/vk_divisor.h"
#include "../runtime/nvn/vulkan/dyn_vi.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static VkFormat fmt_fn(uint32_t f) { (void)f; return VK_FORMAT_R32G32B32A32_SFLOAT; }

// exec.c's static vertex input loop for one stream (k.divisor[s]), and whether it was approximated
static uint32_t static_key(const VkDivisorCaps *c, uint32_t stride, uint32_t nvn_div, bool *approx) {
    uint32_t want = stride ? nvn_div : 0;
    uint32_t got = vk_divisor_map(c, want, NULL);
    *approx = want > 1 && got != want;
    return got;
}

static VkDivisorQuery q_of(bool khr, bool ext, bool feature, uint32_t khr_max, uint32_t ext_max, bool nzf) {
    VkDivisorQuery q = {.has_khr = khr, .has_ext = ext, .feature_known = true, .feature = feature,
                        .khr_max = khr_max, .ext_max = ext_max, .khr_nonzero_first = nzf};
    return q;
}

// Both paths for one device: divisors 0, 1, 2, 3 on streams 0..3; expected Vulkan divisors given
static void both_paths(const char *name, const VkDivisorCaps *c, const uint32_t expect[4]) {
    const uint32_t nvn[4] = {0, 1, 2, 3};
    uint32_t stream[4][2];
    uint32_t attrib[4];
    for (int s = 0; s < 4; s++) {
        stream[s][0] = 16, stream[s][1] = nvn[s];
        attrib[s] = 0x2Bu | (uint32_t)s << 8;  // (a format, stream s, offset 0)
    }
    VkDynVi vi;
    vk_build_dyn_vi(0xFu, 4, attrib, 4, (const uint32_t (*)[2])stream, c, fmt_fn, &vi, 1);
    for (int s = 0; s < 4; s++) {
        bool approx;
        uint32_t k = static_key(c, 16, nvn[s], &approx);
        CHECK(k == expect[s], "%s: static stream %d divisor %u -> %u, expected %u", name, s, nvn[s], k, expect[s]);
        CHECK(vi.divisor[s] == expect[s], "%s: dynamic stream %d divisor %u -> %u, expected %u", name, s, nvn[s], vi.divisor[s], expect[s]);
        CHECK(vi.want[s] == nvn[s], "%s: dynamic stream %d asked %u, recorded %u", name, s, nvn[s], vi.want[s]);
        CHECK(!!(vi.approx_mask >> s & 1) == approx, "%s: stream %d approximated static %d dynamic %d", name, s, approx, vi.approx_mask >> s & 1);
        CHECK(!!(vi.div_mask >> s & 1) == (expect[s] > 1), "%s: stream %d divisor mask", name, s);
        // Vulkan's binding: NVN 0 per vertex (never Vulkan's per-instance divisor 0); otherwise per instance with that divisor
        const VkVertexInputBindingDescription2EXT *b = NULL;
        for (uint32_t i = 0; i < vi.nb; i++) if (vi.vb[i].binding == (uint32_t)s) b = &vi.vb[i];
        CHECK(b != NULL, "%s: stream %d has no binding", name, s);
        if (!b) continue;
        if (nvn[s] == 0) CHECK(b->inputRate == VK_VERTEX_INPUT_RATE_VERTEX && b->divisor == 1, "%s: NVN 0 must be per vertex (rate %d divisor %u)", name, b->inputRate, b->divisor);
        else CHECK(b->inputRate == VK_VERTEX_INPUT_RATE_INSTANCE && b->divisor == expect[s] && b->divisor != 0,
                   "%s: stream %d rate %d divisor %u, expected instance %u", name, s, b->inputRate, b->divisor, expect[s]);
    }
}

// M08: vk_divisor_expand against the rule it implements - element base + i reads the stream's base + i / n, zeros past
// the bound size - and vk_divisor_reach as the largest element read
static void expand_case(uint32_t stride, uint32_t n, uint32_t base, uint32_t inst, uint64_t src_size) {
    uint8_t src[4096], dst[8192];
    for (uint32_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)(i * 7 + 3);
    memset(dst, 0xEE, sizeof dst);
    uint64_t got = vk_divisor_expand(src, src_size, stride, n, base, inst, dst);
    CHECK(got == ((uint64_t)base + inst) * stride, "expand %u/%u from %u: %llu bytes", n, inst, base, (unsigned long long)got);
    uint64_t far = 0;
    for (uint32_t i = 0; i < inst; i++) {
        uint64_t e = (uint64_t)base + (n ? i / n : i), pos = e * stride;
        if (pos + stride > far) far = pos + stride;
        for (uint32_t b = 0; b < stride; b++) {
            uint8_t want = pos + b < src_size ? src[pos + b] : 0;
            if (dst[((uint64_t)base + i) * stride + b] != want) {
                CHECK(0, "expand n %u base %u inst %u: instance %u byte %u is %u, want %u", n, base, inst, i, b,
                      dst[((uint64_t)base + i) * stride + b], want);
                return;
            }
        }
    }
    checks++;
    for (uint32_t b = 0; b < base * stride; b++)
        if (dst[b] != 0xEE) { CHECK(0, "expand wrote before element %u", base); return; }
    checks++;
    CHECK(vk_divisor_reach(stride, n, base, inst) == far, "reach n %u base %u inst %u: %llu, want %llu", n, base, inst,
          (unsigned long long)vk_divisor_reach(stride, n, base, inst), (unsigned long long)far);
}

int main(void) {
    for (uint32_t n = 1; n <= 5; n++)
        for (uint32_t base = 0; base <= 9; base += 3)
            for (uint32_t inst = 0; inst <= 13; inst += 4) {
                expand_case(16, n, base, inst, 4096);
                expand_case(12, n, base, inst, 40);  // (a short stream: zeros past it, part of an element too)
            }
    CHECK(vk_divisor_reach(8, 2, 10, 4) == 12 * 8, "reach from a non-zero firstInstance: firstInstance not divided");
    const uint32_t exact[4] = {0, 1, 2, 3}, clamped[4] = {0, 1, 1, 1}, limit2[4] = {0, 1, 2, 1};
    {   // KHR only
        VkDivisorQuery q = q_of(true, false, true, 4096, 0, true);
        VkDivisorCaps c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_KHR && c.max_divisor == 4096 && c.nonzero_first, "KHR only: path %d max %u", c.path, c.max_divisor);
        both_paths("KHR only", &c, exact);
        CHECK(vk_divisor_first_ok(&c, 2, 7), "KHR with non-zero firstInstance support");
    }
    {   // EXT only (revision 3: no firstInstance limit)
        VkDivisorQuery q = q_of(false, true, true, 0, 0x7FFFFFFF, false);
        VkDivisorCaps c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_EXT && c.max_divisor == 0x7FFFFFFF && c.nonzero_first, "EXT only: path %d max %u", c.path, c.max_divisor);
        both_paths("EXT only", &c, exact);
    }
    {   // both: KHR, with its firstInstance limit
        VkDivisorQuery q = q_of(true, true, true, 1000, 2000, false);
        VkDivisorCaps c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_KHR && c.max_divisor == 1000 && !c.nonzero_first, "both: path %d max %u nzf %d", c.path, c.max_divisor, c.nonzero_first);
        both_paths("both", &c, exact);
        CHECK(vk_divisor_first_ok(&c, 2, 0), "firstInstance 0 is always fine");
        CHECK(!vk_divisor_first_ok(&c, 2, 5), "firstInstance 5 with divisor 2 and no support");
        CHECK(vk_divisor_first_ok(&c, 1, 5), "divisor 1 needs no support for firstInstance");
        CHECK(vk_divisor_first_ok(&c, 0, 5), "per vertex needs no support for firstInstance");
        q.env = "ext";
        c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_EXT && c.max_divisor == 2000, "both, LARECOMP_VK_DIVISOR=ext: path %d max %u", c.path, c.max_divisor);
        q.env = "khr";
        c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_KHR, "both, LARECOMP_VK_DIVISOR=khr: path %d", c.path);
        q.env = "0";
        c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_NONE && c.reason && strstr(c.reason, "LARECOMP_VK_DIVISOR"), "LARECOMP_VK_DIVISOR=0: path %d", c.path);
        both_paths("env 0", &c, clamped);
    }
    {   // none
        VkDivisorQuery q = q_of(false, false, false, 0, 0, false);
        VkDivisorCaps c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_NONE && c.max_divisor == 1 && c.reason, "none: path %d", c.path);
        both_paths("none", &c, clamped);
        q.env = "khr";
        c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_NONE, "none, LARECOMP_VK_DIVISOR=khr: path %d", c.path);
    }
    {   // listed with the feature false
        VkDivisorQuery q = q_of(true, true, false, 1000, 1000, true);
        VkDivisorCaps c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_NONE && c.reason && strstr(c.reason, "vertexAttributeInstanceRateDivisor"), "feature false: path %d", c.path);
        both_paths("feature false", &c, clamped);
    }
    {   // the feature not queried (off Android): the listing trusted
        VkDivisorQuery q = {.has_ext = true};
        VkDivisorCaps c = vk_divisor_decide(&q);
        CHECK(c.path == VK_DIVISOR_EXT && c.max_divisor == VK_DIVISOR_MIN_LIMIT, "unqueried EXT: path %d max %u", c.path, c.max_divisor);
    }
    {   // the limit exceeded: 3 above a limit of 2
        VkDivisorQuery q = q_of(true, false, true, 2, 0, true);
        VkDivisorCaps c = vk_divisor_decide(&q);
        both_paths("limit 2", &c, limit2);
        bool approx = false;
        CHECK(vk_divisor_map(&c, 3, &approx) == 1 && approx, "divisor 3 over a limit of 2 is approximated");
        approx = false;
        CHECK(vk_divisor_map(&c, 2, &approx) == 2 && !approx, "divisor 2 at a limit of 2 is exact");
    }
    {   // a stride of 0: per vertex whatever the divisor (exec.c and dyn_vi.h both)
        VkDivisorQuery q = q_of(true, false, true, 100, 0, true);
        VkDivisorCaps c = vk_divisor_decide(&q);
        bool approx;
        CHECK(static_key(&c, 0, 3, &approx) == 0 && !approx, "stride 0 is per vertex");
        uint32_t stream[1][2] = {{0, 3}}, attrib[1] = {0x2Bu};
        VkDynVi vi;
        vk_build_dyn_vi(1u, 1, attrib, 1, (const uint32_t (*)[2])stream, &c, fmt_fn, &vi, 1);
        CHECK(vi.divisor[0] == 0 && vi.want[0] == 0 && vi.vb[0].inputRate == VK_VERTEX_INPUT_RATE_VERTEX, "dynamic: stride 0 is per vertex");
    }
    {   // the buffer reach exec.c copies: (firstInstance + instances) / divisor rounded up, per divisor
        const uint32_t d[] = {1, 2, 3};
        for (int i = 0; i < 3; i++)
            for (uint32_t first = 0; first < 4; first++) {
                uint32_t inst = 5;
                uint64_t reach = ((uint64_t)first + inst + d[i] - 1) / d[i];
                uint64_t last = (first + inst - 1) / d[i];  // the last element an instance reads
                CHECK(reach == last + 1, "reach divisor %u first %u: %llu elements, last read %llu", d[i], first,
                      (unsigned long long)reach, (unsigned long long)last);
            }
    }
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "ok", checks, fails);
    return fails ? 1 : 0;
}
