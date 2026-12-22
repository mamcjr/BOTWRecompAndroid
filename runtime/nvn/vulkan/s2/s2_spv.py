#!/usr/bin/env python3
"""The SPIR-V header of Swap2 Neural Frame Generation's and S2NSR's compute passes: s2_spv.h, from s2nfg_cap.comp, s2nfg.comp and s2nsr.comp in this folder (glslc -O,
Vulkan 1.1, checked with spirv-val). Compiled here, not on the phone: shaderc took these passes' compile into the first frame that used them.
Needs glslc and spirv-val: on PATH, in ANDROID_NDK_HOME, or in the Android SDK's newest NDK. --check: write nothing, exit 1 when the header is stale."""
import argparse
import glob
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 's2_spv.h')


def tool(name):
    roots = [os.environ.get('ANDROID_NDK_HOME', '')]
    for sdk in (os.environ.get('ANDROID_HOME', ''), '~/Library/Android/sdk', '~/Android/Sdk'):
        roots += sorted(glob.glob(os.path.join(os.path.expanduser(sdk), 'ndk', '*')), reverse=True) if sdk else []
    found = [p for r in roots if r for p in glob.glob(os.path.join(r, 'shader-tools', '*', name + '*')) if os.access(p, os.X_OK)]
    return found[0] if found else shutil.which(name)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    glslc, val = tool('glslc'), tool('spirv-val')
    if not glslc or not val:
        sys.exit('glslc and spirv-val are needed (the NDK\'s shader-tools)')
    out = ['// SPIR-V of the compute passes in this folder, made by s2_spv.py. Do not edit', '#pragma once', '#include <stdint.h>']
    with tempfile.TemporaryDirectory() as tmp:
        for name in ('s2nfg_cap', 's2nfg', 's2nsr'):
            spv = os.path.join(tmp, name + '.spv')
            subprocess.run([glslc, '-O', '--target-env=vulkan1.1', '-I', HERE, os.path.join(HERE, name + '.comp'), '-o', spv], check=True)
            subprocess.run([val, '--target-env', 'vulkan1.1', spv], check=True)
            data = open(spv, 'rb').read()
            w = struct.unpack(f'<{len(data) // 4}I', data)
            out.append(f'static const uint32_t {name}_spv[] = {{')
            out += [','.join(f'0x{x:08x}' for x in w[i:i + 8]) + ',' for i in range(0, len(w), 8)]
            out.append('};')
    text = '\n'.join(out) + '\n'
    old = open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else ''
    if a.check:
        sys.exit(0 if old == text else 's2_spv.h is stale: run runtime/nvn/vulkan/s2/s2_spv.py')
    if old != text:
        with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
        print('wrote', OUT)


if __name__ == '__main__':
    main()
