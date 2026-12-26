// Fast ARM64/NEON HLE implementation of BOTW v1.9.0 sead::SZSDecompressor::decomp & streamDecomp.
// Rollback: LARECOMP_HLE_YAZ0=0 falls back to the guest AArch64 interpreter/native instructions.
#include "yaz0_fast.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#ifndef YAZ0_STANDALONE_TEST
#include "../codemods.h"
#include "../rt.h"
#else
#include "../cpu.h"
#endif

static _Atomic uint64_t g_yaz0_calls;
static _Atomic uint64_t g_yaz0_stream_calls;
static _Atomic uint64_t g_yaz0_out_bytes;
static _Atomic uint64_t g_yaz0_ns;

static inline uint64_t mono_ns_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline uint32_t load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

// Fast back-reference copy handling both non-overlapping (>=16) and overlapping (1..15) RLE distances.
static inline void yaz0_copy_match(uint8_t *dst, uint32_t dist, uint32_t len) {
    if (dist == 1) {
        uint8_t b = dst[-1];
        if (len <= 32) {
#if defined(__aarch64__) || defined(__ARM_NEON)
            uint8x16_t v = vdupq_n_u8(b);
            while (len >= 16) {
                vst1q_u8(dst, v);
                dst += 16;
                len -= 16;
            }
            if (len >= 8) {
                vst1_u8(dst, vget_low_u8(v));
                dst += 8;
                len -= 8;
            }
            while (len--) *dst++ = b;
            return;
#else
            while (len--) *dst++ = b;
            return;
#endif
        }
        memset(dst, b, len);
        return;
    }

    if (dist == 2) {
        uint16_t pat;
        memcpy(&pat, dst - 2, 2);
#if defined(__aarch64__) || defined(__ARM_NEON)
        uint8x16_t v = vreinterpretq_u8_u16(vdupq_n_u16(pat));
        while (len >= 16) {
            vst1q_u8(dst, v);
            dst += 16;
            len -= 16;
        }
        if (len >= 8) {
            vst1_u8(dst, vget_low_u8(v));
            dst += 8;
            len -= 8;
        }
#endif
        while (len >= 2) {
            memcpy(dst, &pat, 2);
            dst += 2;
            len -= 2;
        }
        if (len) *dst = (uint8_t)(pat & 0xFF);
        return;
    }

    if (dist >= 16) {
        const uint8_t *src = dst - dist;
#if defined(__aarch64__) || defined(__ARM_NEON)
        while (len >= 16) {
            vst1q_u8(dst, vld1q_u8(src));
            src += 16;
            dst += 16;
            len -= 16;
        }
        if (len >= 8) {
            vst1_u8(dst, vld1_u8(src));
            src += 8;
            dst += 8;
            len -= 8;
        }
#else
        while (len >= 8) {
            memcpy(dst, src, 8);
            src += 8;
            dst += 8;
            len -= 8;
        }
#endif
        if (len >= 4) {
            memcpy(dst, src, 4);
            src += 4;
            dst += 4;
            len -= 4;
        }
        while (len--) *dst++ = *src++;
        return;
    }

    if (dist >= 8) {
        while (len >= 8) {
            memcpy(dst, dst - dist, 8);
            dst += 8;
            len -= 8;
        }
        if (len >= 4) {
            memcpy(dst, dst - dist, 4);
            dst += 4;
            len -= 4;
        }
        while (len--) {
            *dst = dst[-((ptrdiff_t)dist)];
            dst++;
        }
        return;
    }

    if (dist >= 4) {
        while (len >= 4) {
            memcpy(dst, dst - dist, 4);
            dst += 4;
            len -= 4;
        }
        while (len--) {
            *dst = dst[-((ptrdiff_t)dist)];
            dst++;
        }
        return;
    }

    // dist == 3: copy 3 bytes first so dst[-6..-1] holds two copies of the 3-byte period [A B C A B C].
    if (len >= 9) {
        dst[0] = dst[-3];
        dst[1] = dst[-2];
        dst[2] = dst[-1];
        dst += 3;
        len -= 3;
        while (len >= 6) {
            memcpy(dst, dst - 6, 6);
            dst += 6;
            len -= 6;
        }
    }
    while (len--) {
        *dst = dst[-3];
        dst++;
    }
}

int32_t yaz0_decomp_fast(uint8_t *dst, uint32_t dst_size, const uint8_t *src, size_t src_max_bytes) {
    if (!dst || !src || src_max_bytes < 16) return -1;
    if (src[0] != 'Y' || src[1] != 'a' || src[2] != 'z' || src[3] != '0') return -1;

    uint32_t uncomp_size = load_be32(src + 4);
    if (uncomp_size > dst_size) return -2;
    if (uncomp_size == 0) return 0;

    uint8_t *const dst_start = dst;
    uint8_t *const dst_end = dst + uncomp_size;
    const uint8_t *const src_end = (src_max_bytes == (size_t)-1) ? NULL : (src + src_max_bytes);
    const uint8_t *p = src + 16;

    uint32_t mask = 0;
    uint8_t flag = 0;

    while (dst < dst_end) {
        if (mask == 0) {
            if (src_end && p >= src_end) return -1;
            flag = *p++;
            mask = 0x80u;
            // Fast 8-literal burst for uncompressed / lightly compressed chunks.
            if (flag == 0xFFu && (size_t)(dst_end - dst) >= 8 && (!src_end || (size_t)(src_end - p) >= 8)) {
                memcpy(dst, p, 8);
                p += 8;
                dst += 8;
                mask = 0;
                continue;
            }
        }

        if (flag & mask) {
            if (src_end && p >= src_end) return -1;
            *dst++ = *p++;
        } else {
            if (src_end && (size_t)(src_end - p) < 2) return -1;
            uint8_t b1 = *p++;
            uint8_t b2 = *p++;
            uint32_t dist = (((uint32_t)(b1 & 0x0Fu)) << 8 | (uint32_t)b2) + 1u;
            uint32_t len = (b1 >> 4) + 2u;
            if ((b1 >> 4) == 0u) {
                if (src_end && p >= src_end) return -1;
                len = (uint32_t)(*p++) + 0x12u;
            }
            if (dist > (uint32_t)(dst - dst_start)) return -1;
            uint32_t rem = (uint32_t)(dst_end - dst);
            if (len > rem) len = rem;
            yaz0_copy_match(dst, dist, len);
            dst += len;
        }
        mask >>= 1;
    }

    return (int32_t)uncomp_size;
}

// Matches sead::SZSDecompressor::readHeader_ (0x700131d574). Returns bytes consumed (>= 0) or -1 on bad magic.
static int32_t yaz0_read_header(Yaz0StreamCtx *ctx, const uint8_t *src, uint32_t src_len) {
    static const char k_magic[4] = {'0', 'z', 'a', 'Y'};  // prev 13..16 -> prev - 13 = 0..3
    uint32_t consumed = 0;
    while (ctx->headerSize != 0) {
        if (consumed >= src_len) return (int32_t)consumed;
        uint8_t prev = ctx->headerSize;
        uint8_t next = (uint8_t)(prev - 1u);
        ctx->headerSize = next;
        uint8_t byte = src[consumed];
        if (prev >= 13u && prev <= 16u) {
            if ((char)byte != k_magic[prev - 13u]) return -1;
        } else if (next >= 8u) {
            // next in {11, 10, 9, 8} -> shift (24, 16, 8, 0) matching lsl ((next << 3) & 31)
            uint32_t shift = ((uint32_t)next & 3u) << 3;
            ctx->destCount |= (int32_t)((uint32_t)byte << shift);
        }
        consumed++;
        if (next == 0) {
            if (ctx->forceDestCount >= 1 && ctx->forceDestCount < ctx->destCount)
                ctx->destCount = ctx->forceDestCount;
            break;
        }
    }
    return (int32_t)consumed;
}

int32_t yaz0_stream_decomp_fast(Yaz0StreamCtx *ctx, const uint8_t *src, uint32_t src_len, uint64_t dst_floor) {
    if (!ctx || !src) return -1;

    if (ctx->headerSize != 0) {
        if (src_len == 0) return -1;
        int32_t h_used = yaz0_read_header(ctx, src, src_len);
        if (h_used < 0) return -1;
        src_len -= (uint32_t)h_used;
        src += h_used;
        if (src_len == 0) {
            if (ctx->headerSize != 0) return -1;
            if (ctx->destCount == 0 && ctx->forceDestCount == 0) return 0;
            // Match streamDecomp 0x700131d838 when src ends cleanly at byte 16.
            return ctx->destCount;
        }
    }

    int32_t dest_count = ctx->destCount;
    int32_t step = ctx->step;
    uint8_t *dst = ctx->destp;
    uint16_t dist = ctx->lzOffset;
    uint8_t mask = ctx->flagMask;
    uint8_t flag = ctx->flagByte;
    uint8_t pack_high = ctx->packHigh;

    if (dest_count >= 1) {
        while (src_len > 0) {
            if (step == 1) {
                uint8_t b2 = *src;
                uint32_t new_dist = (((uint32_t)(pack_high & 0x0Fu)) << 8 | (uint32_t)b2) + 1u;
                dist = (uint16_t)new_dist;
                if ((pack_high & 0xF0u) == 0u) {
                    step = 2;
                } else {
                    uint32_t len = (uint32_t)(pack_high >> 4) + 2u;
                    if ((int32_t)len > dest_count) {
                        if (ctx->forceDestCount == 0) return -2;
                        len = (uint32_t)(dest_count & 0xFFFF);
                    }
                    if ((uintptr_t)dst < (uintptr_t)(dst_floor + new_dist)) return -1;
                    yaz0_copy_match(dst, new_dist, len);
                    dst += len;
                    dest_count -= (int32_t)len;
                    step = 0;
                }
            } else if (step == 2) {
                uint32_t len = (uint32_t)(*src) + 0x12u;
                if ((int32_t)len > dest_count) {
                    if (ctx->forceDestCount == 0) return -2;
                    len = (uint32_t)(dest_count & 0xFFFF);
                }
                if ((uintptr_t)dst < (uintptr_t)(dst_floor + dist)) return -1;
                yaz0_copy_match(dst, dist, len);
                dst += len;
                dest_count -= (int32_t)len;
                step = 0;
            } else {
                // step == 0
                if (mask == 0) {
                    flag = *src++;
                    src_len--;
                    mask = 0x80u;
                    if (src_len == 0) break;
                }
                if (mask == 0x80u && flag == 0xFFu && dest_count >= 8 && src_len >= 8) {
                    memcpy(dst, src, 8);
                    dst += 8;
                    src += 8;
                    dest_count -= 8;
                    src_len -= 8;
                    mask = 0;
                    if (dest_count <= 0 || src_len == 0) break;
                    continue;
                }
                uint8_t cur = *src;
                if (flag & mask) {
                    *dst++ = cur;
                    dest_count--;
                    mask >>= 1;
                } else {
                    pack_high = cur;
                    step = 1;
                    mask >>= 1;
                }
            }

            src_len--;
            if (src_len == 0) break;
            src++;
            if (dest_count <= 0) break;
        }
    }

    ctx->destCount = dest_count;
    ctx->step = step;
    ctx->destp = dst;
    ctx->lzOffset = dist;
    ctx->flagMask = mask;
    ctx->flagByte = flag;
    ctx->packHigh = pack_high;

    // 0x700131d7ec: if stream finished all destCount bytes with >= 0x21 (33) trailing src bytes
    // and forceDestCount == 0, return -1.
    if (dest_count == 0 && src_len >= 0x21u && ctx->forceDestCount == 0) return -1;
    return dest_count;
}

bool yaz0_hle_should_enable(const char *env_val, int game_version, bool codemods_active) {
    bool on = !env_val || !*env_val || atoi(env_val) != 0;
    return on && game_version == 190 && !codemods_active;
}

#ifndef YAZ0_STANDALONE_TEST

bool yaz0_hle_enabled(void) {
    static int env_on = -1;
    if (env_on < 0) {
        const char *e = getenv("LARECOMP_HLE_YAZ0");
        env_on = (!e || !*e || atoi(e) != 0) ? 1 : 0;
    }
    return yaz0_hle_should_enable(env_on ? "1" : "0", g_game_version, g_codemods_active);
}

static inline void yaz0_maybe_log(uint64_t t0_ns, int32_t bytes_done, bool is_stream) {
    static int log_on = -1;
    if (log_on < 0) log_on = getenv("LARECOMP_LOG_YAZ0") != NULL;
    if (!log_on || bytes_done <= 0) return;

    uint64_t dt = mono_ns_now() - t0_ns;
    uint64_t c = atomic_fetch_add_explicit(&g_yaz0_calls, 1, memory_order_relaxed) + 1;
    if (is_stream) atomic_fetch_add_explicit(&g_yaz0_stream_calls, 1, memory_order_relaxed);
    uint64_t tot_b = atomic_fetch_add_explicit(&g_yaz0_out_bytes, (uint64_t)bytes_done, memory_order_relaxed) + (uint64_t)bytes_done;
    uint64_t tot_ns = atomic_fetch_add_explicit(&g_yaz0_ns, dt, memory_order_relaxed) + dt;
    if (c == 1 || (c % 200) == 0) {
        double ms = (double)tot_ns / 1e6;
        double mb = (double)tot_b / (1024.0 * 1024.0);
        double mbps = tot_ns ? ((double)tot_b / (1024.0 * 1024.0)) / ((double)tot_ns / 1e9) : 0.0;
        LOG("[yaz0] calls=%llu (stream=%llu) out=%.1f MB time=%.2f ms avg=%.1f MB/s\n",
            (unsigned long long)c,
            (unsigned long long)atomic_load_explicit(&g_yaz0_stream_calls, memory_order_relaxed),
            mb, ms, mbps);
    }
}

bool yaz0_decomp_190_cpu(Cpu *c) {
    if (!yaz0_hle_enabled()) return false;
    uint64_t dst_addr = c->x[0], src_addr = c->x[2];
    uint32_t dst_size = (uint32_t)c->x[1];
    if (dst_addr < GUEST_LO || src_addr < GUEST_LO || src_addr > GUEST_HI - 16 || dst_addr > GUEST_HI - dst_size)
        return false;

    uint64_t t0 = mono_ns_now();
    uint8_t *dst = (uint8_t *)(uintptr_t)dst_addr;
    const uint8_t *src = (const uint8_t *)(uintptr_t)src_addr;
    size_t max_src = (size_t)(GUEST_HI - src_addr);
    int32_t res = yaz0_decomp_fast(dst, dst_size, src, max_src);
    yaz0_maybe_log(t0, res > 0 ? res : 0, false);
    c->x[0] = (uint64_t)(uint32_t)res;
    return true;
}

bool yaz0_stream_decomp_190_cpu(Cpu *c) {
    if (!yaz0_hle_enabled()) return false;
    uint64_t ctx_addr = c->x[0], src_addr = c->x[1];
    uint32_t src_len = (uint32_t)c->x[2];
    if (ctx_addr < GUEST_LO || ctx_addr > GUEST_HI - sizeof(Yaz0StreamCtx) || src_addr < GUEST_LO ||
        src_addr > GUEST_HI - src_len)
        return false;

    Yaz0StreamCtx *ctx = (Yaz0StreamCtx *)(uintptr_t)ctx_addr;
    if ((uint64_t)(uintptr_t)ctx->destp < GUEST_LO || (uint64_t)(uintptr_t)ctx->destp > GUEST_HI)
        return false;

    uint64_t t0 = mono_ns_now();
    uint8_t *dst_before = ctx->destp;
    int32_t res = yaz0_stream_decomp_fast(ctx, (const uint8_t *)(uintptr_t)src_addr, src_len, GUEST_LO);
    int32_t wrote = (ctx->destp > dst_before) ? (int32_t)(ctx->destp - dst_before) : 0;
    yaz0_maybe_log(t0, wrote, true);
    c->x[0] = (uint64_t)(uint32_t)res;
    return true;
}

#endif
