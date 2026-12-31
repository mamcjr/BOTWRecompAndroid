#!/usr/bin/env python3
"""Host checks of the on-screen controls' layout (runtime/ui/touch_controls.mm, touch_layout.h) at generic window
sizes, landscape and, with Video > Portrait, upright: every control of both layouts on screen and hit where it is
drawn, the sticks apart, the editor's bar inside. Also the in-game menu's scale (runtime/ui/menu.mm menu_render, as
written there) and the start screen's (runtime/ui/launcher.mm launcher_run): upright with Portrait, a 16:9 band as
wide as the window; in landscape, the window's height, Portrait on or off.
No game files, phone, SDL or Vulkan required.
Usage: python3 tools/test_touch_layout.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import re
import subprocess

root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--cxx', default='clang++')
args = p.parse_args()
out = root / 'build/touch-layout-tests'
out.mkdir(parents=True, exist_ok=True)

# Extract the same default positions, sizes and hit rectangles that the Android UI uses, not a second layout.
source = (root / 'runtime/ui/touch_controls.mm').read_text()
def function(marker):
    start = source.index(marker)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]
constants = re.search(r'enum \{ K_A,.*?K_N \};', source, re.S).group()
buttons = re.search(r'enum \{ TB_A = 0,.*?TB_DOWN \};', source, re.S).group()
controls = re.search(r'typedef struct \{ float x, y, r;.*?\} Ctl;', source).group()
icons = re.search(r'enum \{ I_MOVE,.*?I_N \};', source, re.S).group()
ic_start = source.index('static const struct { int bit; float x, y, r; } IC')
ic_table = source[ic_start:source.index('\n};', ic_start) + 3]
# the in-game menu's scale, the expression menu_render uses (tw, th: the output's size)
menu_source = (root / 'runtime/ui/menu.mm').read_text()
menu_render = menu_source[menu_source.index('void menu_render('):]
menu_scale = re.search(r'\n\s*float scale = ([^;]*);\n\s*if \(scale < 0\.45f\) scale = 0\.45f;', menu_render).group(1)
# the start screen's layout scale, the expression launcher_run uses (ds: the window's size)
launcher_source = (root / 'runtime/ui/launcher.mm').read_text()
launcher_scale = re.search(r'\n\s*float s = ([^;]*);\n\s*ImGui::GetIO\(\)\.FontGlobalScale = s \* 0\.5f;', launcher_source).group(1)
helpers = '\n'.join(function(marker) for marker in [
    'static void default_pos(', 'static void pos_of(', 'static float size_scale(', 'static float size_of(',
    'static float stick_radius(', 'static int edit_bar(', 'static int layout(', 'static bool in_ctl(',
])
(out / 'touch.cpp').write_text('''#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#define __ANDROID__ 1
#include "runtime/settings.h"
#include "runtime/ui/touch_layout.h"
''' + constants + '\n' + buttons + '\n' + icons + '\n' + controls + '''
enum { C_MENU=101, C_DONE=102, C_RESET=103, C_CANCEL=104, C_SMALLER=106, C_BIGGER=107 };
''' + ic_table + '''
Settings g_settings;
static float disp_w, disp_h, edit_pos[K_N][2], edit_size[K_N];
static bool editing;
static int edit_sel = -1;
''' + helpers + '''
static float menu_scale(uint32_t tw, uint32_t th) {
    float scale = ''' + menu_scale + ''';
    if (scale < 0.45f) scale = 0.45f;
    return scale;
}
struct ImVec2 { float x, y; };
static float launcher_scale(float w, float h) {
    ImVec2 ds = {w, h};
    return ''' + launcher_scale + ''';
}
static int failures;
static void expect_near(const char *what, float w, float h, bool portrait, float got, float want) {
    if (fabsf(got - want) > 1e-4f * want) {
        printf("FAIL: %s at %gx%g, Portrait %s: %g, expected %g\\n", what, w, h, portrait ? "on" : "off", got, want);
        failures++;
    }
}
int main(void) {
    // landscape (either setting: the window's height is the unit), then upright with Video > Portrait
    const float sizes[][3] = {{1920,1080,0}, {2560,1080,0}, {2400,1080,1}, {1920,1200,0},
                              {1080,1920,1}, {720,2880,1}, {360,780,1}, {1080,1350,1}};
    for (auto &s : sizes) {
        disp_w=s[0]; disp_h=s[1]; g_settings.portrait=s[2]!=0;
        for (int k=0;k<K_N;k++) g_settings.touch_pos[k][0]=g_settings.touch_pos[k][1]=-1;
        Ctl c[32]; int n=layout(c); assert(n==17);
        float u=touch_layout_span(disp_w,disp_h,g_settings.portrait)/100;
        for (int i=0;i<n;i++) {
            assert(c[i].x>=0 && c[i].x<=disp_w && c[i].y>=0 && c[i].y<=disp_h);
            assert(in_ctl(&c[i], c[i].x, c[i].y));
            float rx=c[i].rect?c[i].w/2:c[i].r, ry=c[i].rect?c[i].h/2:c[i].r;
            // Preserve the baseline face buttons' half-unit edge bleed, but no control may move off screen.
            assert(c[i].x-rx>=-0.6f*u && c[i].x+rx<=disp_w+0.6f*u);
            assert(c[i].y-ry>=0 && c[i].y+ry<=disp_h);
        }
        float lx,ly,rx,ry; default_pos(K_STICK,&lx,&ly); default_pos(K_RSTICK,&rx,&ry);
        assert(rx-lx > 2*stick_radius());
        for (int k=0;k<I_N;k++) {
            float r=(k==I_MOVE?0.13f:IC[k].r)*touch_layout_span(disp_w,disp_h,g_settings.portrait);
            float x=IC[k].x*disp_w, y=IC[k].y*disp_h;
            assert(x-r>=0 && x+r<=disp_w && y-r>=0 && y+r<=disp_h);
        }
        editing=true; edit_sel=K_A; n=edit_bar(c);
        for (int i=0;i<n;i++) assert(c[i].x-c[i].w/2>=0 && c[i].x+c[i].w/2<=disp_w);
        editing=false;
    }
    // the in-game menu: upright with Portrait, a 16:9 band as wide as the window (1080x2400: 1080x607.5, scale 0.5625);
    // in landscape the window's height, Portrait on or off (a 4:3 tablet does not shrink); never below 0.45
    const float menu_sizes[][4] = {{1080,2400,1,0.5625f}, {1440,3120,1,0.75f}, {1600,2560,1,0.8333333f},
                                   {360,780,1,0.45f}, {2400,1080,1,1.0f}, {2048,1536,1,1.4222222f},
                                   {2048,1536,0,1.4222222f}, {1920,1080,0,1.0f}, {1080,2400,0,2.2222222f}};
    for (auto &s : menu_sizes) {
        g_settings.portrait=s[2]!=0;
        expect_near("menu scale", s[0], s[1], g_settings.portrait, menu_scale((uint32_t)s[0], (uint32_t)s[1]), s[3]);
    }
    // the start screen: the same band (scale 1 at 720 px), so with Portrait on a landscape 4:3 tablet keeps its size
    const float launcher_sizes[][4] = {{1080,2400,1,0.84375f}, {1440,3120,1,1.125f}, {2400,1080,1,1.5f},
                                       {2048,1536,1,2.1333333f}, {2048,1536,0,2.1333333f}, {1280,720,1,1.0f},
                                       {1920,1080,0,1.5f}};
    for (auto &s : launcher_sizes) {
        g_settings.portrait=s[2]!=0;
        expect_near("start screen scale", s[0], s[1], g_settings.portrait, launcher_scale(s[0], s[1]), s[3]);
    }
    return failures ? 1 : 0;
}
''')
subprocess.run([args.cxx, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(root), str(out / 'touch.cpp'), '-o', str(out / 'touch')], check=True)
subprocess.run([str(out / 'touch')], check=True)
print('PASS: touch layout: classic and icon controls, hit areas, sticks and editor bar at 8 window sizes; menu scale at 9, start screen scale at 7')
