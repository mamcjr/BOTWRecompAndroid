// Swap2 Neural Frame Generation (s2nfg.c) and the scene's camera and depth it shares with the S2NSR upscaler (s2nsr.c)
#pragma once
#include "vk.h"
#include "scene_cam.h"

// This frame's 3D scene as its G-buffer pass drew it (s2_scene_draw), for the rest of the frame
typedef struct {
    uint64_t frame;       // the frame it is of, + 1 (0: none)
    CamM4 view, vp;
    bool zero_one, yup;   // the clip space's depth is 0..1; NDC y points up at the image's top row
    NvnTexture *depth;
    float w, h;           // the part of the depth target drawn (its dynamic resolution), in the image's texels
} SceneNow;

bool s2_scene_wanted(void);  // something needs the camera: S2NFG on, or S2NSR the upscaler
void s2_scene_draw(const void *cbuf, uint64_t size, int slot, NvnTexture *depth, float vw, float vh);  // a G-buffer draw
bool s2_scene_done(void);    // this frame's camera is known already
const SceneNow *s2_scene(void);              // NULL: no camera this frame
VkImageView s2_scene_depth(uint32_t *w, uint32_t *h);  // the depth target's view and size

// Frame generation: at the scene's composite (outside any pass), then at the present
bool vk_nfg_on(void);
bool vk_nfg_after(void);     // the generated frame goes after the game's (extrapolation), not before
bool vk_nfg_capture(void);          // true: this frame's depth was taken now, the composite's draw follows
void vk_nfg_scene(TexBackend *b);   // the final image with the scene in it and no HUD yet
int vk_nfg_frame(TexBackend *game, TexBackend **gen, uint64_t *hold_ns, uint64_t vsync_ns);
void vk_nfg_record(void);     // extrapolation: the generated frame's GPU work, after the game's frame was presented
int vk_nfg_status(const char **why);         // as vk_fg_status (lsfg/lsfg_present.c)
int vk_framegen_status(const char **why);    // of the generator chosen (g_settings.fg_engine)
