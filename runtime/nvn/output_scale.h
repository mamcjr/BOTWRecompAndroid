// Output resolution (runtime/nvn/output_scale.c), shared by the Metal and Vulkan backends.
#pragma once
#include <stdbool.h>

typedef struct {
    double sx, sy;             // the final image's render-target scale (relative to the game's 1920x1080 sizes)
    double scene_sx, scene_sy; // the 3D scene's render targets' scale (vulkan/textures.c RS_SCENE)
    double shape;              // window aspect / 16:9 when the camera is widened, else 1
    double vx, vy, vw, vh;     // where the image is drawn in the window (pixels)
} OutScale;

// dw x dh: the window's drawable size in pixels; now: seconds; gpu_ms: GPU time of the last frame (< 0: unknown)
void output_scale(double dw, double dh, bool reshape_allowed, double now, double gpu_ms, OutScale *o);
double output_scale_dynamic_factor(void);

// The game's window crop (nvnWindowSetCrop, nvn/objects.c) for the texture it presents, in that texture's pixels: in
// handheld mode BOTW draws its 1280x720 image into the top-left of its 1920x1080 display images and crops the window to
// it. output_window_crop: the part to show as uv origin and size (0..1, top-left origin); false when it is all of it.
void output_window_crop_set(const int crop[4], unsigned tex_w, unsigned tex_h);
bool output_window_crop(float uv[4]);
