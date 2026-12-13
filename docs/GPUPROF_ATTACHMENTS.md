# GPU profile pass attachments

Set `LARECOMP_GPUPROF_ATTACHMENTS=1` with `LARECOMP_GPUPROF_AT` for selected frames. For each pass mark in a profiled frame, the renderer keeps the attachment requests it gave Vulkan and prints them after the `[gpuprof]` report. Nothing is recorded outside profiled frames. The option adds no timestamp, barrier or render-pass change.

Each `[gp-attachments] mark=N` line refers to the zero-based marker index in the same `[gpuprof]` report. Masks use bits 0-7 for color slots, bit 8 for depth and bit 9 for stencil.

| Field | Meaning |
|---|---|
| `area`, `samples`, `slots` | Render area in pixels, sample count and number of color attachments |
| `active` | Attachments bound to an image view |
| `dropped` | Color slots left unbound because their image is bound in another slot |
| `load`, `clear`, `store` | Attachments using `LOAD_OP_LOAD`, `LOAD_OP_CLEAR` and `STORE_OP_STORE` |
| `folded` | Guest clears folded into the pass's load operations |
| `full`, `partial` | Explicit `vkCmdClearAttachments` covering the whole render area or only part of it |
| `formats` | `VkFormat` values for color slots 0-7, depth and stencil, with 0 for unused slots |

These are API requests, not physical tile loads or stores. A driver can still skip, merge or add memory traffic. Pair the masks with the pass times before concluding that an attachment costs bandwidth.
