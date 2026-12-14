// Integer texture formats in GLSL (ShaderKey.tex_uint / tex_sint): a TLDS from a slot bound to an integer view gets a
// usampler / isampler and keeps the texel's bits; without them the GLSL is unchanged. Writes the three fragment
// shaders to argv[1] for a SPIR-V check (glslc + spirv-dis: the OpTypeImage sampled types).
#include "../runtime/nvn/maxwell/translate.c"

static int failures;

static char *translate(uint32_t tex_uint, uint32_t tex_sint) {
    uint8_t blob[0x80 + 32] = {0};
    uint32_t omap = 15;
    memcpy(blob + 0x78, &omap, 4);  // c0 = r0..r3
    // TLDS.LZ 2D (info 2), texture 8 (handle 0x20), r0 <- r1, r2, x only, 32-bit results; EXIT; BRA self
    uint64_t tlds = 0xda00000000000000ull | 2ull << 53 | 8ull << 36 | 0xFFull << 28 | 2ull << 20 | 7ull << 16 | 1ull << 8;
    uint64_t code[4] = {0, tlds, 0xe30000000007000full, 0xe2400fffff87000full};
    memcpy(blob + 0x80, code, sizeof code);
    ShaderKey key = {.glsl = 1, .tex_uint = tex_uint, .tex_sint = tex_sint};
    ShaderInfo *s = maxwell_translate(blob, sizeof blob, STAGE_FRAGMENT, &key);
    if (!s->msl) { printf("FAIL translate: %s\n", s->error); exit(1); }
    char *g = strdup(s->msl);
    maxwell_free(s);
    return g;
}

static void expect(const char *name, const char *glsl, const char *want, bool present) {
    bool ok = (strstr(glsl, want) != NULL) == present;
    printf("%s %s: %s\"%s\"\n", ok ? "ok  " : "FAIL", name, present ? "" : "no ", want);
    failures += !ok;
}

static void save(const char *dir, const char *name, const char *glsl) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.frag", dir, name);
    FILE *f = fopen(path, "w");
    if (f) { fputs(glsl, f); fclose(f); }
}

int main(int argc, char **argv) {
    char *flt = translate(0, 0), *u = translate(1, 0), *i = translate(0, 1), *other = translate(2, 0);
    expect("float", flt, "uniform sampler2D t0;", true);
    expect("float", flt, "BitsToFloat(texelFetch", false);
    expect("uint", u, "uniform usampler2D t0;", true);
    expect("uint", u, "uintBitsToFloat(texelFetch(t0", true);
    expect("sint", i, "uniform isampler2D t0;", true);
    expect("sint", i, "intBitsToFloat(texelFetch(t0", true);
    bool same = !strcmp(flt, other);
    printf("%s another slot's bit: GLSL unchanged\n", same ? "ok  " : "FAIL");
    failures += !same;
    if (argc > 1) { save(argv[1], "tex_float", flt); save(argv[1], "tex_uint", u); save(argv[1], "tex_sint", i); }
    if (failures) { printf("test_tex_int: %d check(s) failed\n", failures); return 1; }
    printf("test_tex_int: all passed\n");
    return 0;
}
