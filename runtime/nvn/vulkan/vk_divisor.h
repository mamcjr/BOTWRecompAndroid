// Instance-rate vertex divisors (VK_KHR_vertex_attribute_divisor / VK_EXT_vertex_attribute_divisor): which extension the
// device gets, its limits, and what an NVN stream's divisor becomes in Vulkan. Pure functions: device.c decides once
// (vk_divisor_decide), exec.c's pipeline keys and dyn_vi.h's dynamic vertex input map each stream (vk_divisor_map).
// tools/test_vk_divisor.c covers them.
//
// NVN's divisor: 0 = per vertex, 1 = every instance, n = every n-th instance. Vulkan takes 0 and 1 as the binding's
// input rate (no extension); n > 1 needs vertexAttributeInstanceRateDivisor, up to maxVertexAttribDivisor. Vulkan's own
// divisor 0 (vertexAttributeInstanceRateZeroDivisor, one element for every instance) is never asked for: NVN's 0 is
// per vertex. Without support a divisor above 1 is drawn as 1 - wrong data per instance; counted and logged (exec.c).
//
// The backend asks for at most Vulkan 1.3: the divisor is core only from 1.4, so it comes from an extension. The KHR
// one (2024) adds supportsNonZeroFirstInstance; the EXT one (revision 3) has no such limit. Both share the feature
// structure (the EXT's sType is an alias of the KHR's) and the pipeline structures, so only the name differs.
//
// LARECOMP_VK_DIVISOR (experimental, tests): unset = KHR when listed, else EXT; "0" = none (as a device without it);
// "khr" / "ext" = only that one.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef enum { VK_DIVISOR_NONE = 0, VK_DIVISOR_EXT = 1, VK_DIVISOR_KHR = 2 } VkDivisorPath;

// The spec's minimum for maxVertexAttribDivisor (2^16 - 1): a driver that reports 0 gets this
#define VK_DIVISOR_MIN_LIMIT 0xFFFFu

// What the device says (device.c: the extension list, the feature and property queries)
typedef struct {
    bool has_khr, has_ext;      // VK_KHR_vertex_attribute_divisor / VK_EXT_vertex_attribute_divisor listed
    bool feature_known;         // the feature was queried (false: the listing is trusted, as off Android)
    bool feature;               // vertexAttributeInstanceRateDivisor
    uint32_t khr_max, ext_max;  // maxVertexAttribDivisor from each extension's properties (0: not reported)
    bool khr_nonzero_first;     // supportsNonZeroFirstInstance (KHR's properties)
    const char *env;            // LARECOMP_VK_DIVISOR
} VkDivisorQuery;

// What the backend uses
typedef struct {
    VkDivisorPath path;
    uint32_t max_divisor;  // the largest divisor pipelines may ask for (NONE: 1)
    bool nonzero_first;    // a draw may start at a non-zero firstInstance with a divisor above 1
    const char *reason;    // why this path - for NONE, why the fallback
} VkDivisorCaps;

static inline const char *vk_divisor_path_name(VkDivisorPath p) {
    return p == VK_DIVISOR_KHR ? "VK_KHR_vertex_attribute_divisor" : p == VK_DIVISOR_EXT ? "VK_EXT_vertex_attribute_divisor" : "none";
}

static inline VkDivisorCaps vk_divisor_decide(const VkDivisorQuery *q) {
    VkDivisorCaps c = {VK_DIVISOR_NONE, 1, true, NULL};
    bool allow_khr = true, allow_ext = true;
    if (q->env && *q->env) {
        if (!strcmp(q->env, "0")) { c.reason = "LARECOMP_VK_DIVISOR=0"; return c; }
        if (!strcmp(q->env, "khr") || !strcmp(q->env, "KHR")) allow_ext = false;
        else if (!strcmp(q->env, "ext") || !strcmp(q->env, "EXT")) allow_khr = false;
    }
    bool khr = q->has_khr && allow_khr, ext = q->has_ext && allow_ext;
    if (!khr && !ext) {
        c.reason = q->has_khr || q->has_ext ? "the extension LARECOMP_VK_DIVISOR names is not listed"
                                            : "neither VK_KHR_vertex_attribute_divisor nor VK_EXT_vertex_attribute_divisor";
        return c;
    }
    if (q->feature_known && !q->feature) { c.reason = "vertexAttributeInstanceRateDivisor unavailable"; return c; }
    c.path = khr ? VK_DIVISOR_KHR : VK_DIVISOR_EXT;
    uint32_t m = khr ? q->khr_max : q->ext_max;
    c.max_divisor = m ? m : VK_DIVISOR_MIN_LIMIT;
    c.nonzero_first = khr ? q->khr_nonzero_first : true;
    c.reason = khr ? (q->has_ext ? "KHR listed (EXT too)" : "KHR listed") : (q->has_khr ? "EXT (LARECOMP_VK_DIVISOR=ext)" : "EXT listed");
    return c;
}

// The Vulkan divisor of a stream whose NVN divisor is d: 0 per vertex, 1 every instance, d when the device takes it,
// else 1 (*approx set - the nearest the device draws)
static inline uint32_t vk_divisor_map(const VkDivisorCaps *c, uint32_t d, bool *approx) {
    if (d <= 1) return d;
    if (c->path != VK_DIVISOR_NONE && d <= c->max_divisor) return d;
    if (approx) *approx = true;
    return 1;
}

// A draw from firstInstance with a binding of Vulkan divisor vd, as the driver promises to fetch it
static inline bool vk_divisor_first_ok(const VkDivisorCaps *c, uint32_t vd, uint32_t first_instance) {
    return vd <= 1 || !first_instance || c->nonzero_first;
}

// M08 (LARECOMP_VK_DIVISOR_EXPAND=1, experimental, off): a stream asking for a divisor n > 1 that the driver cannot take
// (vk_divisor_map gave 1) drawn from an expanded copy instead, with divisor 1. Instance i of a draw from firstInstance
// base reads element base + i / n (Vulkan's rule, and GL's: firstInstance itself is not divided), and with divisor 1 it
// reads element base + i - so the copy holds at element base + i what the stream holds at base + i / n. Elements past
// the stream's bound size read zero (as on the Switch). dst: (base + inst) * stride bytes; the first base elements are
// never read and left as they are. Returns the bytes the binding covers.
static inline uint64_t vk_divisor_expand(const uint8_t *src, uint64_t src_size, uint32_t stride, uint32_t n, uint32_t base,
                                         uint32_t inst, uint8_t *dst) {
    if (!n) n = 1;
    for (uint32_t i = 0; i < inst; i++) {
        uint64_t from = ((uint64_t)base + i / n) * stride, to = ((uint64_t)base + i) * stride;
        uint64_t have = from >= src_size ? 0 : src_size - from < stride ? src_size - from : stride;
        if (have) memcpy(dst + to, src + from, have);
        if (have < stride) memset(dst + to + have, 0, stride - have);
    }
    return ((uint64_t)base + inst) * stride;
}

// The bytes a draw of inst instances from firstInstance base reads of a stream read every n-th instance (n >= 1)
static inline uint64_t vk_divisor_reach(uint32_t stride, uint32_t n, uint32_t base, uint32_t inst) {
    if (!n) n = 1;
    return inst ? ((uint64_t)base + (inst - 1) / n + 1) * stride : 0;
}
