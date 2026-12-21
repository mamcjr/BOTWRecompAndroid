#!/usr/bin/env python3
"""Source-level regression checks for deferred host RGBA texture uploads."""

from pathlib import Path

source = Path("runtime/nvn/vulkan/textures.c").read_text(encoding="utf-8")
start = source.index("void renderer_upload_rgba(")
end = source.index("\n}\n", start) + 3
body = source[start:end]

checks = {
    "rejects null texture and pixels": "!t || !rgba" in body,
    "rejects zero dimensions": "!w || !h" in body,
    "guards width multiplication": "w > UINT32_MAX / 4" in body,
    "requires a valid RGBA row stride": "stride < w * 4" in body and "(stride & 3)" in body,
    "guards height-times-stride overflow": "(size_t)h > SIZE_MAX / (size_t)stride" in body,
    "skips queue drain for unbound textures": body.index("if (!t->backend) return;") < body.index("vk_async_drain();"),
    "rechecks backend after queue drain": body.index("vk_async_drain();") < body.index("TexBackend *b = t->backend;"),
    "handles allocation failure": "if (!copy) return;" in body,
    "copies only after validation and allocation": body.index("if (!copy) return;") < body.index("memcpy(copy, rgba, bytes);"),
}

failed = [name for name, ok in checks.items() if not ok]
for name, ok in checks.items():
    print(f'{"PASS" if ok else "FAIL"}: {name}')
print(f"{len(checks) - len(failed)}/{len(checks)} checks passed")
raise SystemExit(bool(failed))
