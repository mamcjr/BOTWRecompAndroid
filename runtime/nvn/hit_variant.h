// Which of a material's programs is its damage variant (the red flash of a hit), known when the game sets them.
// A material's programs are set one after the other into an array; the damage variant is the second after the program the
// mesh is drawn with, and shares its vertex shader (BOTW 1.9.0: all 25 of Link's meshes, 361 programs of the 3529 set up to
// the first scene). It is told to that program (NvnProgram.hit), for vulkan/hit_warm.inc to make it before the first hit.
// Included from runtime/nvn/objects.c and tools/test_hit_variant.c.
#pragma once
#include <stdint.h>
#include <string.h>

#include "nvn.h"

// A hash of what a shader is: its first instructions, and where its constants are. Compared before a variant is made: the
// game may have unloaded the model and put something else there.
static inline uint64_t nvn_shader_check(const NvnShaderStage *s) {
    uint64_t h = 1469598103934665603ull, w;
    for (int i = 0; i < 0x80; i += 8) {
        memcpy(&w, (const uint8_t *)(uintptr_t)s->code_addr + 0x30 + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
    }
    return ((h ^ s->const_offset) * 0x100000001B3ull) ^ s->const_size;
}
static inline uint64_t nvn_hit_check(const NvnShaderStage hit[2]) {
    return nvn_shader_check(&hit[0]) * 3 + nvn_shader_check(&hit[1]);
}

typedef struct { NvnProgram *p; uint64_t guest; } NvnHitPrev;  // (the two programs a thread set last; [0]: two back)

// p, just set, is the guest's program at `guest`.
static inline void nvn_note_hit_variant(NvnHitPrev last[2], NvnProgram *p, uint64_t guest) {
    NvnProgram *b = last[0].p;
    uint64_t step = guest - last[1].guest;
    if (b && step && step <= 0x400 && last[1].guest - last[0].guest == step &&  // (in one array: evenly spaced)
        HOST(NvnProgram, last[0].guest) == b &&                                 // (not finalized since)
        p->stage_mask == 3 && b->stage_mask == 3 && b->stages[0].code_addr == p->stages[0].code_addr &&
        b->stages[1].code_addr != p->stages[1].code_addr) {
        b->hit[0] = p->stages[0];
        b->hit[1] = p->stages[1];
        b->hit_check = nvn_hit_check(b->hit);
        __atomic_store_n(&b->hit_known, 1, __ATOMIC_RELEASE);
        p->is_hit = 1;
    }
    last[0] = last[1];
    last[1].p = p, last[1].guest = guest;
}
