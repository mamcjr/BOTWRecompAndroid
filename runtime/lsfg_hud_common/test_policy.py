#!/usr/bin/env python3
"""Compile and exercise the production scene-only policy without Vulkan."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent


class SceneOnlyPolicyTest(unittest.TestCase):
    def test_production_policy(self):
        self.assertTrue((ROOT / 'policy.h').exists(), 'shared scene-only policy missing')
        code = r'''
#include <assert.h>
#include "policy.h"
int main(void) {
    assert(hud_layer_input(false, false) == HUD_INPUT_WHOLE_FRAME);
    assert(hud_layer_input(false, true) == HUD_INPUT_WHOLE_FRAME);
    assert(hud_layer_input(true, true) == HUD_INPUT_SCENE);
    assert(hud_layer_input(true, false) == HUD_INPUT_ORIGINAL_ONLY);
    HudLayerMode m = {0};
    assert(!hud_layer_mode_update(&m, 1, false));
    assert(!m.enabled);
    assert(!hud_layer_mode_update(&m, 1, true));
    assert(!m.enabled); /* menu changes take effect next original frame */
    assert(hud_layer_mode_update(&m, 2, true));
    assert(m.enabled);
    assert(!hud_layer_mode_update(&m, 2, false));
    assert(m.enabled);
    assert(!hud_layer_mode_update(&m, 3, true));
    assert(hud_layer_mode_update(&m, 4, false));
    assert(!m.enabled);
    HudLayerMode initial_on = {0};
    assert(hud_layer_mode_update(&initial_on, 0, true));
    HudLayerState s = {0};
    assert(!hud_layer_ready(&s, 1, 10));
    hud_layer_scene(&s, 1, 100);
    hud_layer_draw(&s, 1, 200, false); /* unrelated minimap target */
    hud_layer_draw(&s, 1, 100, true);
    assert(hud_layer_finish(&s, 1, 100, 10));
    assert(hud_layer_ready(&s, 1, 10));
    assert(hud_layer_present_ready(&s, 1));
    assert(!hud_layer_ready(&s, 1, 11));
    assert(!hud_layer_present_ready(&s, 2));
    hud_layer_invalidate(&s, 100);
    assert(!hud_layer_present_ready(&s, 1));
    hud_layer_scene(&s, 2, 100);
    assert(!hud_layer_finish(&s, 2, 100, 11));
    hud_layer_draw(&s, 2, 100, false);
    hud_layer_draw(&s, 2, 100, true);
    assert(!hud_layer_finish(&s, 2, 100, 11));
    assert(hud_layer_affine_blend(5, 6, 1));
    assert(hud_layer_affine_blend(5, 2, 1));
    assert(hud_layer_affine_blend(9, 5, 1));
    assert(!hud_layer_affine_blend(7, 6, 1));
    assert(!hud_layer_affine_blend(5, 9, 1));
    assert(!hud_layer_affine_blend(5, 6, 4));
    assert(hud_layer_replay_memory(3, 0));
    assert(!hud_layer_replay_memory(0, 1));
    assert(hud_layer_output_size(1920, 1080, 1920, 1080));
    assert(!hud_layer_output_size(1920, 1080, 72, 72));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='lsfg-hud-policy-') as directory:
            source = Path(directory) / 'test.c'
            binary = Path(directory) / 'test'
            source.write_text(code)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT), str(source), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
