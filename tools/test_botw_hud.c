// The observed fullscreen draw geometry and final target selection used by the BOTW LSFG capture.
#include <assert.h>
#include <stdio.h>

#include "../runtime/nvn/vulkan/botw_hud_geometry.h"

int main(void) {
    assert(botw_hud_final_target(true, 1920, 1080, 1920, 1080));
    assert(!botw_hud_final_target(true, 1920, 1080, 48, 48));
    assert(!botw_hud_final_target(true, 1920, 1080, 24, 24));
    assert(!botw_hud_final_target(true, 1920, 1080, 165, 1080));
    assert(!botw_hud_final_target(false, 1920, 1080, 1920, 1080));

    const float scene[4][3] = {{-0.5f, 0.5f, 0}, {1.5f, 0.5f, 0}, {-0.5f, -1.5f, 0}};
    const unsigned scene_indices[] = {0, 1, 2};
    const unsigned missing_corner[] = {0, 1, 0};
    const unsigned wrong_index[] = {0, 1, 3};
    assert(botw_hud_scene_triangle(scene, scene_indices));
    assert(!botw_hud_scene_triangle(scene, missing_corner));
    assert(!botw_hud_scene_triangle(scene, wrong_index));

    const float quad[4][3] = {{-0.5f, 0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}};
    const unsigned clockwise[] = {0, 1, 2, 2, 1, 3};
    const unsigned counterclockwise[] = {0, 2, 1, 2, 3, 1};
    const unsigned repeated_triangle[] = {0, 1, 2, 0, 1, 2};
    const unsigned wrong_diagonal[] = {0, 1, 2, 0, 1, 3};
    assert(botw_hud_final_quad(quad, clockwise, false));
    assert(botw_hud_final_quad(quad, counterclockwise, true));
    assert(!botw_hud_final_quad(quad, clockwise, true));
    assert(!botw_hud_final_quad(quad, repeated_triangle, false));
    assert(!botw_hud_final_quad(quad, wrong_diagonal, false));
    const float partial[4][3] = {{-0.5f, 0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, -0.5f, 0}, {0.25f, -0.5f, 0}};
    assert(!botw_hud_final_quad(partial, clockwise, false));
    puts("PASS: BOTW HUD geometry and final target selection");
    return 0;
}
