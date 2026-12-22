// Swap2 Neural Super Resolution (s2nsr.c): the 3D scene's upscale with a Snapdragon's NPU. Video > Upscaler
#pragma once
#include "vk.h"
bool vk_nsr_offered(const char **why);  // this APK and phone have the NPU's helper
int vk_nsr_status(const char **why);    // 1 in use, 2 being built or not used yet, -1 failed (*why)
// The scene (its whole image) upscaled to ow x oh: a new image, ready to sample; NULL: another upscaler this frame.
// Records into vk_cmd(), outside any pass
TexBackend *vk_nsr_upscale(TexBackend *in, uint32_t ow, uint32_t oh);
