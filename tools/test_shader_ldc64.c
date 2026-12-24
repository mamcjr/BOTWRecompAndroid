// Synthetic Maxwell programs, no game data: LDC.64 (two words of a constant buffer) into any register around its address's.
// Build: cc -O2 -Iruntime/nvn/maxwell tools/test_shader_ldc64.c runtime/nvn/maxwell/translate.c -lm -o build/test_shader_ldc64
#include "shader.h"
#include <stdio.h>
#include <string.h>

enum { RZ = 255, PT = 7 };
static uint64_t ldc(int d, int a, int off, int words) {  // LDC d, c3[a + off]
    return 0xef90000000000000ull | (words == 2 ? 5ull : 4ull) << 48 | 3ull << 36 | (uint64_t)(off & 0xFFFF) << 20 | (uint64_t)PT << 16 | (uint64_t)a << 8 | (uint64_t)d;
}

// Where the shader's text gives the register its word of c3 (NULL: nowhere)
static const char *reads(const char *text, int reg, int address, int off) {
    char what[64];
    snprintf(what, sizeof what, "r%d = cbr(cb3, (r%d) + %du)", reg, address, off);
    return strstr(text, what);
}

int main(void) {
    const int address = 8, off = 0x2d0;
    int bad = 0;
    for (int glsl = 0; glsl < 2; glsl++)
        for (int d = address - 2; d <= address + 2; d++) {
            // header, then LDC r8, c3[0x10]; LDC.64 rd, c3[r8 + 0x2d0]; EXIT (every fourth word is the scheduler's)
            uint64_t blob[24] = {0};
            blob[17] = ldc(address, RZ, 0x10, 1), blob[18] = ldc(d, address, off, 2), blob[19] = 0xe30000000007000full;
            ShaderKey key = {.glsl = glsl != 0};
            ShaderInfo *s = maxwell_translate((const uint8_t *)blob, sizeof blob, STAGE_VERTEX, &key);
            if (!s->msl) { fprintf(stderr, "%s\n", s->error); return 1; }
            const char *first = reads(s->msl, d, address, off), *second = reads(s->msl, d + 1, address, off + 4);
            // The word written over the address has to come last; else any order does
            const bool ok = first && second && (d != address || second < first) && (d + 1 != address || first < second);
            if (!ok) fprintf(stderr, "%s: LDC.64 r%d, c3[r%d + 0x%x]\n", glsl ? "GLSL" : "Metal", d, address, off), bad++;
            maxwell_free(s);
        }
    if (bad) return 1;
    puts("LDC.64 around its address register PASS");
    return 0;
}
