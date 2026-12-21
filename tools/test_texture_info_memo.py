#!/usr/bin/env python3
"""Source-level guard for the per-frame sampled-texture memo in exec.c."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/exec.c").read_text(encoding="utf-8")
checks = {
    "memo stores texture scale": "float sx, sy;" in source,
    "memo stores texture extent": "uint32_t gen, width, height;" in source,
    "cache hit reuses scale": "sc[0] = memo[ms].sx; sc[1] = memo[ms].sy;" in source,
    "cache hit reuses extent": "wh[0] = memo[ms].width; wh[1] = memo[ms].height;" in source,
    "scale lookup remains on cache miss": "renderer_texture_scale(e->tex, &sc[0], &sc[1]);" in source,
    "scene-upscale override remains": "view = scene_up_view(e); sc[0] = scene_up.sx; sc[1] = scene_up.sy;" in source,
    "view-generation invalidation remains": "memo[ms].gen == vk_view_gen" in source,
}
for name, passed in checks.items():
    print(("PASS" if passed else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
