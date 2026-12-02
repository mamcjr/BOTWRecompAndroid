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
    const uint16_t small_indices[] = {0, 1, 2};
    const uint32_t far_indices[] = {0, 1, 3};
    unsigned copied[6];
    assert(botw_hud_snapshot_indices(small_indices, 2, 3, 3, copied));
    assert(copied[0] == 0 && copied[1] == 1 && copied[2] == 2);
    assert(!botw_hud_snapshot_indices(far_indices, 4, 3, 3, copied));
    assert(!botw_hud_snapshot_indices(small_indices, 1, 3, 3, copied));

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
    const uint8_t gpu_writes[] = {0, 1, 0};
    assert(botw_hud_cpu_pages(gpu_writes, 3, 4096, 16, 6, true, 4, 4));
    assert(!botw_hud_cpu_pages(gpu_writes, 3, 4096, 4096, 6, true, 4, 4));
    assert(!botw_hud_cpu_pages(gpu_writes, 3, 4096, 4090, 12, true, 4, 4));
    assert(!botw_hud_cpu_pages(NULL, 3, 4096, 16, 6, true, 4, 4));
    assert(!botw_hud_cpu_pages(gpu_writes, 3, 4096, 12280, 16, true, 4, 4));
    assert(!botw_hud_cpu_pages(gpu_writes, 3, 4096, UINT64_MAX - 4, 16, true, 4, 4));
    assert(!botw_hud_cpu_pages(gpu_writes, 3, 4096, 16, 6, false, 4, 4));
    assert(!botw_hud_cpu_pages(gpu_writes, 3, 4096, 16, 6, true, 5, 4));

    // A real wait timeout cancels the original frame even when the renderer already staged the geometry.
    HudLayerState capture = {0};
    uint64_t host_visible = 4;
    assert(!botw_hud_geometry_sync_result(&capture, &host_visible, 5, false));
    assert(capture.phase == HUD_LAYER_INVALID && host_visible == 4);
    hud_layer_scene(&capture, 8, 1);
    assert(botw_hud_geometry_sync_result(&capture, &host_visible, 5, true));
    assert(capture.phase == HUD_LAYER_COLLECTING && host_visible == 5);
    assert(!botw_hud_geometry_sync_result(&capture, &host_visible, 6, false));
    assert(capture.phase == HUD_LAYER_INVALID && host_visible == 5);
    assert(botw_hud_stage_may_store(true, false, false));
    assert(botw_hud_stage_may_store(true, true, true));
    assert(!botw_hud_stage_may_store(true, true, false));
    assert(!botw_hud_stage_may_store(false, false, false));
    puts("PASS: BOTW HUD geometry, target selection and GPU-write provenance");
    return 0;
}
