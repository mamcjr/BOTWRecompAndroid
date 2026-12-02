# Shared scene-only LSFG helpers

These MIT helpers are shared by TOTKDroid and BOTWRecompAndroid. LSFG itself
retains its existing GPL-3.0-or-later license; these files do not change it.

- `policy.h`: capture lifecycle, replay eligibility, strict input choice and frame-boundary mode latching.
- `shaders.h`: bounded scene encoding/decoding; HUD draws replay directly on generated scenes in the original target format. The legacy affine shader is not used by the new path.
- `menu.h`: shared toggle label, help text, default and existing option-row call.
- `test_policy.py`: host tests using the production C policy.

The source of changes is TOTKDroid's directory. Copy changes byte-for-byte to
the same directory in BOTWRecompAndroid and run the host test in both projects.
Both repositories intentionally carry a self-contained snapshot; builds must
not depend on a sibling checkout or an absolute local path. Cross-project
reviews must compare these directory contents to prevent drift.

Game shader signatures, Vulkan state capture/replay, resource ownership,
configuration I/O and translated catalogs stay in each host. Mode changes must
reset optical-flow and prepared-output history. When separation is requested
but the scene is unavailable, show an original frame and break history rather
than interpolate a frame containing HUD. Render-time capture and replay stay
on the GPU, before transient bindings expire.
