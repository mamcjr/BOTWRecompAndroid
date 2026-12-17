// Host test of runtime/nvn/vulkan/glsl_input_att.h:
//   gcc -O2 -Wall -Iruntime/nvn tools/test_glsl_input_att.c -o /tmp/gia && /tmp/gia
#include "vulkan/glsl_input_att.h"

static int fails, runs;

#define CHECK(c) do { runs++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static const char *REAL =
    "#version 450\n"
    "layout(set = 1, binding = 37) uniform sampler2D t5;\n"
    "ivec3 tsize5(int l) { return ivec3(textureSize(t5, l), 1); }\n"
    "void main() {\n"
    "  uint r27 = 0u, r28 = 0u;\n"
    "  { vec4 t = texture(t5, vec2(uintBitsToFloat(r27), uintBitsToFloat(r28)));\n"
    "    o0 = t; }\n"
    "}\n";

static char *run(const char *src, const uint8_t *slot, const uint8_t *att, int n, char *why) {
    why[0] = 0;
    return glsl_input_att(src, slot, att, n, why, 200);
}

int main(void) {
    char why[200];
    uint8_t s5[] = {5}, a1[] = {1};
    // the real form
    char *o = run(REAL, s5, a1, 1, why);
    CHECK(o != NULL);
    if (o) {
        CHECK(strstr(o, "layout(input_attachment_index = 1, set = 1, binding = 37) uniform subpassInput t5;"));
        CHECK(strstr(o, "{ vec4 t = subpassLoad(t5);"));
        CHECK(strstr(o, "ivec3 tsize5(int l) { return ivec3(1, 1, 1); }"));
        CHECK(!strstr(o, "texture("));
        CHECK(!strstr(o, "sampler2D"));
        CHECK(strstr(o, "o0 = t; }"));
        free(o);
    } else printf("  why: %s\n", why);
    // sampler type variants
    {
        const char *iv = "layout(set = 1, binding = 40) uniform isampler2D t8;\nvoid main(){ ivec4 a = texture(t8, vec2(0.5, 0.5)); }\n";
        uint8_t s[] = {8}, a[] = {0};
        o = run(iv, s, a, 1, why);
        CHECK(o && strstr(o, "input_attachment_index = 0, set = 1, binding = 40) uniform isubpassInput t8;") && strstr(o, "a = subpassLoad(t8);"));
        free(o);
        const char *uv = "layout(set = 1, binding = 40) uniform usampler2D t8;\nvoid main(){ uvec4 a = texture(t8, vec2(0.5, 0.5)); }\n";
        o = run(uv, s, a, 1, why);
        CHECK(o && strstr(o, "uniform usubpassInput t8;"));
        free(o);
        const char *sh = "layout(set = 1, binding = 40) uniform sampler2DShadow t8;\nvoid main(){ float a = texture(t8, vec3(0)); }\n";
        o = run(sh, s, a, 1, why);
        CHECK(!o && strstr(why, "not 2D"));
        const char *s3 = "layout(set = 1, binding = 40) uniform sampler3D t8;\nvoid main(){ vec4 a = texture(t8, vec3(0)); }\n";
        o = run(s3, s, a, 1, why);
        CHECK(!o);
        const char *ar = "layout(set = 1, binding = 40) uniform sampler2DArray t8;\nvoid main(){ vec4 a = texture(t8, vec3(0)); }\n";
        o = run(ar, s, a, 1, why);
        CHECK(!o);
    }
    // tsize5( used elsewhere: refused
    {
        char *src = malloc(strlen(REAL) + 100);
        strcpy(src, REAL);
        strcpy(src + strlen(src) - 2, "  ivec3 z = tsize5(0);\n}\n");
        o = run(src, s5, a1, 1, why);
        CHECK(!o && strstr(why, "tsize5"));
        free(src);
    }
    // textureLod / texelFetch / textureGather / textureSize: refused
    {
        const char *uses[] = {"textureLod(t5, vec2(0), 0.0)", "texelFetch(t5, ivec2(0), 0)", "textureGather(t5, vec2(0))",
                              "textureGrad(t5, vec2(0), vec2(0), vec2(0))", "textureOffset(t5, vec2(0), ivec2(1))",
                              "textureProj(t5, vec3(0))", "vec4(textureQueryLevels(t5))", "vec4(textureSize(t5, 0), 0, 0)"};
        for (unsigned i = 0; i < sizeof uses / sizeof *uses; i++) {
            char src[600];
            snprintf(src, sizeof src, "layout(set = 1, binding = 37) uniform sampler2D t5;\nvoid main(){ vec4 a = texture(t5, vec2(0)); vec4 b = %s; }\n", uses[i]);
            o = run(src, s5, a1, 1, why);
            CHECK(!o && strstr(why, "t5"));
            if (o) { printf("  accepted: %s\n", uses[i]); free(o); }
        }
        // texture() with no coordinate list / the sampler passed on
        o = run("layout(set = 1, binding = 37) uniform sampler2D t5;\nvec4 f(sampler2D s){ return vec4(0); }\nvoid main(){ vec4 a = f(t5); vec4 b = texture(t5, vec2(0)); }\n", s5, a1, 1, why);
        CHECK(!o);
    }
    // t5 versus t50, t5x and tsize50: whole tokens only
    {
        const char *src =
            "layout(set = 1, binding = 37) uniform sampler2D t5;\n"
            "layout(set = 1, binding = 82) uniform sampler2D t50;\n"
            "ivec3 tsize5(int l) { return ivec3(textureSize(t5, l), 1); }\n"
            "ivec3 tsize50(int l) { return ivec3(textureSize(t50, l), 1); }\n"
            "void main(){ vec4 a = texture(t5, vec2(0)); vec4 b = texture(t50, vec2(1)); ivec3 z = tsize50(0); }\n";
        o = run(src, s5, a1, 1, why);
        CHECK(o != NULL);
        if (o) {
            CHECK(strstr(o, "uniform subpassInput t5;"));
            CHECK(strstr(o, "uniform sampler2D t50;"));
            CHECK(strstr(o, "texture(t50, vec2(1))"));
            CHECK(strstr(o, "a = subpassLoad(t5);"));
            CHECK(strstr(o, "ivec3 tsize5(int l) { return ivec3(1, 1, 1); }"));
            CHECK(strstr(o, "ivec3 tsize50(int l) { return ivec3(textureSize(t50, l), 1); }"));
            free(o);
        } else printf("  why: %s\n", why);
        // and the other way: slot 50 only, t5 stays
        uint8_t s50[] = {50};
        o = run(src, s50, a1, 1, why);
        CHECK(!o && strstr(why, "tsize50"));  // (this shader calls tsize50 outside its helper)
        o = run("layout(set = 1, binding = 37) uniform sampler2D t5;\nlayout(set = 1, binding = 82) uniform sampler2D t50;\n"
                "void main(){ vec4 a = texture(t5, vec2(0)); vec4 b = texture(t50, vec2(1)); }\n", s50, a1, 1, why);
        CHECK(o && strstr(o, "uniform sampler2D t5;") && strstr(o, "uniform subpassInput t50;") && strstr(o, "texture(t5, vec2(0))") &&
              strstr(o, "b = subpassLoad(t50);"));
        free(o);
    }
    // nested parentheses in the arguments; a call that is part of a longer expression; two calls
    {
        const char *src =
            "layout(set = 1, binding = 37) uniform sampler2D t5;\n"
            "void main(){ vec4 a = texture(t5, vec2(f(g(1.0, (2.0))), (uintBitsToFloat(r28) * (1.0 + h(3))))).xyzw * 2.0;"
            " vec4 b = texture (t5 , vec2(0)); float c = texture(t5, vec2(1)).w; }\n";
        o = run(src, s5, a1, 1, why);
        CHECK(o != NULL);
        if (o) {
            CHECK(strstr(o, "vec4 a = subpassLoad(t5).xyzw * 2.0;"));
            CHECK(strstr(o, "vec4 b = subpassLoad(t5);"));
            CHECK(strstr(o, "float c = subpassLoad(t5).w; }"));
            CHECK(!strstr(o, "texture"));
            free(o);
        } else printf("  why: %s\n", why);
        // unbalanced
        o = run("layout(set = 1, binding = 37) uniform sampler2D t5;\nvoid main(){ vec4 a = texture(t5, vec2(0); }\n", s5, a1, 1, why);
        CHECK(!o);
    }
    // two slots at once
    {
        const char *src =
            "layout(set = 1, binding = 37) uniform sampler2D t5;\n"
            "layout(set = 1, binding = 38) uniform sampler2D t6;\n"
            "ivec3 tsize5(int l) { return ivec3(textureSize(t5, l), 1); }\n"
            "ivec3 tsize6(int l) { return ivec3(textureSize(t6, l), 1); }\n"
            "void main(){ vec4 a = texture(t5, vec2(0)); vec4 b = texture(t6, vec2(0)); }\n";
        uint8_t s[] = {5, 6}, a[] = {2, 0};
        o = run(src, s, a, 2, why);
        CHECK(o && strstr(o, "input_attachment_index = 2, set = 1, binding = 37) uniform subpassInput t5;") &&
              strstr(o, "input_attachment_index = 0, set = 1, binding = 38) uniform subpassInput t6;") &&
              strstr(o, "a = subpassLoad(t5);") && strstr(o, "b = subpassLoad(t6);"));
        free(o);
    }
    // not in the shader / no layout
    o = run("void main(){}\n", s5, a1, 1, why);
    CHECK(!o);
    o = run("uniform sampler2D t5;\nvoid main(){ vec4 a = texture(t5, vec2(0)); }\n", s5, a1, 1, why);
    CHECK(!o);
    printf("%d checks, %d failed\n", runs, fails);
    return fails != 0;
}
