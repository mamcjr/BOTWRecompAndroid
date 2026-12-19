#!/usr/bin/env python3
"""Host checks of the on-screen controls' layout (runtime/ui/touch_controls.mm, touch_layout.h) at generic window
sizes, landscape and, with Video > Portrait, upright: every control of both layouts on screen and hit where it is
drawn, the sticks apart, the editor's bar inside. No game files, phone, SDL or Vulkan required.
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
helpers = '\n'.join(function(marker) for marker in [
    'static void default_pos(', 'static void pos_of(', 'static float size_scale(', 'static float size_of(',
    'static float stick_radius(', 'static int edit_bar(', 'static int layout(', 'static bool in_ctl(',
])
(out / 'touch.cpp').write_text('''#include <cassert>
#include <cmath>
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
    return 0;
}
''')
subprocess.run([args.cxx, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(root), str(out / 'touch.cpp'), '-o', str(out / 'touch')], check=True)
subprocess.run([str(out / 'touch')], check=True)
print('PASS: touch layout: classic and icon controls, hit areas, sticks and editor bar at 8 window sizes')
