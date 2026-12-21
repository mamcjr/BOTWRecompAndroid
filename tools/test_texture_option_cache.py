#!/usr/bin/env python3
"""Source-level regression checks for race-free, low-overhead texture option caches."""
from pathlib import Path

source = Path("runtime/nvn/vulkan/textures.c").read_text(encoding="utf-8")

helper_start = source.index("static int cached_env_flag(")
helper_end = source.index("\n}", helper_start)
helper = source[helper_start:helper_end]

def body(start_marker, end_marker):
    start = source.index(start_marker)
    end = source.index(end_marker, start)
    return source[start:end]

scale = body("static uint8_t tex_scale_group(", "\nbool renderer_texture_first_write")
frame_clear = body("bool renderer_texture_frame_fresh(", "\nbool renderer_texture_level_fresh")
level_clear = body("bool renderer_texture_level_fresh(", "\nvoid renderer_texture_mark_presented")
snapshot = body("static bool texture_unchanged(", "\nuint64_t prof_tex_checks")
watch = body('static int watch = -1;', "bool tracked = false;")
bc = body("static bool bc_off(void)", "\nstatic uint8_t")
periodic = body("static bool tex_periodic(void)", "\n// Low RAM")
discard = body("static int tex_discard_mode(void)", "\nstatic bool tex_discard")

checks = {
    "option cache uses acquire/release publication":
        "__atomic_load_n(cache, __ATOMIC_ACQUIRE)" in helper and
        "__atomic_compare_exchange_n(cache, &expected, selected" in helper,
    "environment is read only on the first cache miss":
        helper.index("if (value < 0)") < helper.index("getenv(name)"),
    "cached texture options use checked strtol parsing":
        "static int env_int_value(const char *e, int def)" in source and
        "errno == ERANGE || end == e || *end" in source,
    "texture scaling hot path does not call getenv":
        'cached_env_flag(&on, "LARECOMP_NO_SCALE"' in scale and "getenv(" not in scale,
    "frame-clear option is lazily cached":
        'cached_env_flag(&on, "LARECOMP_FRAME_CLEAR"' in frame_clear,
    "level-target preservation option is lazily cached":
        'cached_env_flag(&keep, "LARECOMP_KEEP_TARGETS"' in level_clear,
    "snapshot option is lazily cached":
        'cached_env_flag(&enabled, "LARECOMP_TEX_SNAPSHOTS"' in snapshot and "getenv(" not in snapshot,
    "page-watch options are lazily cached":
        'cached_env_flag(&watch, "LARECOMP_VK_TEX_WATCH"' in watch and
        'cached_env_flag(&watch_full, "LARECOMP_TEX_WATCH_FULL"' in watch,
    "linear texture sampling policy is lazily cached":
        'cached_env_flag(&lin_every, "LARECOMP_LIN_STAGGER"' in source and
        'getenv("LARECOMP_LIN_STAGGER")' not in source,
    "full texture hashing policy is lazily cached":
        'cached_env_flag(&always_full, "LARECOMP_TEX_FULLHASH"' in source and
        'getenv("LARECOMP_TEX_FULLHASH")' not in source,
    "BC policy is initialized only once":
        "if (value < 0)" in bc and 'getenv("LARECOMP_NO_BC")' in bc and
        "__atomic_compare_exchange_n(&off" in bc,
    "periodic hash low-RAM decision is initialized only once":
        "if (value < 0)" in periodic and "vk_low_ram()" in periodic,
    "discard mode low-RAM decision is initialized only once":
        "if (value < 0)" in discard and "vk_low_ram()" in discard,
    "view death checking option is atomically cached":
        'cached_env_flag(&dv_on, "LARECOMP_CHECK_VIEWS"' in source,
    "view cleanup scan option is atomically cached":
        'cached_env_flag(&check, "LARECOMP_VIEWS_CHECK"' in source,
    "texture diagnostic options are atomically cached":
        'cached_env_flag(&on, "LARECOMP_LOG_TEX_MISS"' in source and
        'cached_env_flag(&on, "LARECOMP_LOG_STALE_UPLOAD"' in source,
    "discard diagnostic counter is atomic":
        "__atomic_fetch_add(&n, 1, __ATOMIC_RELAXED)" in source,
    "texture trace counters are serialized":
        "pthread_mutex_lock(&texture_trace_lock)" in source and
        "pthread_mutex_unlock(&texture_trace_lock)" in source,
    "texture trace logging happens outside its lock":
        source.index("pthread_mutex_unlock(&texture_trace_lock)") <
        source.index('LOG("[texture-trace]'),
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} texture option cache source checks passed")
