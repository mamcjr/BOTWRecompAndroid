// SPDX-License-Identifier: MIT
// A reversible, bounded encoding for LSFG's RGBA8 input. The final game color
// conversion is replayed afterwards, rather than approximating it here.
#pragma once
static const char hud_encode_glsl[] =
    "#version 450\n"
    "layout(set=0,binding=0) uniform sampler2D scene;\n"
    "layout(location=0) out vec4 o;\n"
    "void main(){ vec3 c=max(texelFetch(scene,ivec2(gl_FragCoord.xy),0).rgb,vec3(0));"
    "o=vec4(sqrt(c/(vec3(1)+c)),1); }\n";

static const char hud_compose_glsl[] =
    "#version 450\n"
    "layout(set=0,binding=0) uniform sampler2D generated;\n"
    "layout(set=0,binding=1) uniform sampler2D black;\n"
    "layout(set=0,binding=2) uniform sampler2D white;\n"
    "layout(location=0) out vec4 o;\n"
    "void main(){ ivec2 p=ivec2(gl_FragCoord.xy);"
    "vec3 e=clamp(texelFetch(generated,p,0).rgb,vec3(0),vec3(254.0/255.0)); e*=e;"
    "vec3 scene=e/max(vec3(1)-e,vec3(1.0/65536.0));"
    "vec3 b=texelFetch(black,p,0).rgb;"
    "vec3 t=max(texelFetch(white,p,0).rgb-b,vec3(0));"
    "o=vec4(b+t*scene,1); }\n";
