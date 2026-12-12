// Host test for paired GLSL screen-linear emulation. Pass an output prefix to validate with glslc.
#include <assert.h>
#include "../runtime/nvn/maxwell/translate.c"

static ShaderInfo *emit(int stage, const ShaderKey *key, uint32_t used, uint32_t flat, uint32_t linear) {
    Ctx *c = calloc(1, sizeof *c);
    c->info = calloc(1, sizeof *c->info);
    c->key = key;
    c->stage = stage;
    c->info->stage = stage;
    if (stage == STAGE_FRAGMENT) {
        c->in_attr_mask = used;
        c->flat_mask = flat;
        c->noperspective_mask = linear;
        c->omap_target = 15;
        c->reg_used[0] = true;
        sp(&c->body, "    r0 = as_type<uint>(in.v0[0]);\n");
    } else c->out_attr_mask = used;
    return glsl_finish(c, false, false);
}

static void save(const char *prefix, const char *ext, const char *source) {
    char path[1024];
    int n = snprintf(path, sizeof path, "%s.%s", prefix, ext);
    assert(n > 0 && (size_t)n < sizeof path);
    FILE *f = fopen(path, "w");
    assert(f && fputs(source, f) >= 0 && fclose(f) == 0);
}

int main(int argc, char **argv) {
    uint8_t sph[0x80] = {0};
    sph[0x48] = 3;
    sph[0x4a] = 0xc0;
    sph[0x4c] = 0x99;  // modes 2,1,2,1: not screen-linear
    assert(maxwell_screen_linear_mask(sph, sizeof sph) == 5);
    assert(maxwell_screen_linear_mask(sph, sizeof sph - 1) == 0);

    const uint32_t used = 7, flat = 2, linear = 11;
    ShaderKey fk = {.glsl = 1};
    ShaderInfo *baseline = emit(STAGE_FRAGMENT, &fk, used, flat, linear);
    assert(baseline->linear_input_mask == 0);
    assert(strstr(baseline->msl, "noperspective in vec4 v0;"));
    fk.emulate_linear_inputs = true;
    ShaderInfo *fs = emit(STAGE_FRAGMENT, &fk, used, flat, linear);
    assert(fs->linear_input_mask == 1);
    assert(strstr(fs->msl, "layout(location = 0) in vec4 linear_v0;"));
    assert(strstr(fs->msl, "vec4 v0 = linear_v0 * gl_FragCoord.w;"));
    assert(strstr(fs->msl, "flat in vec4 v1;"));
    assert(strstr(fs->msl, "layout(location = 2) in vec4 v2;"));
    assert(!strstr(fs->msl, "linear_v1") && !strstr(fs->msl, "linear_v3"));
    ShaderKey vk = {.glsl = 1, .linear_output_mask = fs->linear_input_mask};
    ShaderInfo *vs = emit(STAGE_VERTEX, &vk, used, 0, 0);
    assert(strstr(vs->msl, "v0 *= gl_Position.w;"));
    assert(!strstr(vs->msl, "v1 *= gl_Position.w;") && !strstr(vs->msl, "v2 *= gl_Position.w;"));
    if (argc == 2) { save(argv[1], "vert", vs->msl); save(argv[1], "frag", fs->msl); }
    maxwell_free(vs);
    maxwell_free(fs);
    maxwell_free(baseline);
    puts("PASS: screen-linear GLSL, flat/unused/perspective preserved");
}
