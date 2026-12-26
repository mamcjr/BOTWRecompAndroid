// Fast ARM64/NEON HLE implementation of BOTW v1.9.0 sead::SZSDecompressor::decomp & streamDecomp.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Cpu Cpu;

// Exact 0x1c-byte layout matching sead::SZSDecompressor::StreamDecompContext in BOTW v1.9.0
// (verified at 0x700131d574 readHeader_ and 0x700131d674 streamDecomp).
typedef struct Yaz0StreamCtx {
    uint8_t *destp;          // +0x00
    int32_t destCount;       // +0x08
    int32_t forceDestCount;  // +0x0c
    uint8_t flagMask;        // +0x10
    uint8_t flagByte;        // +0x11
    uint8_t packHigh;        // +0x12
    uint8_t _pad13;          // +0x13
    int32_t step;            // +0x14 (0 = flag/literal, 1 = backref byte 2, 2 = backref len byte 3)
    uint16_t lzOffset;       // +0x18 (1-based match distance, 1..4096)
    uint8_t headerSize;      // +0x1a (16 down to 0)
    uint8_t _pad1b;          // +0x1b
} Yaz0StreamCtx;

_Static_assert(sizeof(Yaz0StreamCtx) == 0x20, "Yaz0StreamCtx size mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, destp) == 0x00, "destp offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, destCount) == 0x08, "destCount offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, forceDestCount) == 0x0c, "forceDestCount offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, flagMask) == 0x10, "flagMask offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, flagByte) == 0x11, "flagByte offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, packHigh) == 0x12, "packHigh offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, step) == 0x14, "step offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, lzOffset) == 0x18, "lzOffset offset mismatch");
_Static_assert(offsetof(Yaz0StreamCtx, headerSize) == 0x1a, "headerSize offset mismatch");

#ifdef __cplusplus
extern "C" {
#endif

// Core host decompressor routines (also tested standalone by tools/test_yaz0_fast.c).
// src_max_bytes: upper bound on readable source bytes, or (size_t)-1 when caller trusts header/data
// (e.g. inside the 4 GB guest window).
int32_t yaz0_decomp_fast(uint8_t *dst, uint32_t dst_size, const uint8_t *src, size_t src_max_bytes);
int32_t yaz0_stream_decomp_fast(Yaz0StreamCtx *ctx, const uint8_t *src, uint32_t src_len, uint64_t dst_floor);

bool yaz0_hle_should_enable(const char *env_val, int game_version, bool codemods_active);
bool yaz0_hle_enabled(void);

// Native/Recompiled CPU entry wrappers at 0x700131d840 (decomp) & 0x700131d674 (streamDecomp).
bool yaz0_decomp_190_cpu(Cpu *c);
bool yaz0_stream_decomp_190_cpu(Cpu *c);

#ifdef __cplusplus
}
#endif
