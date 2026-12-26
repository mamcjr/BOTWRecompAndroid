# Built-in benchmark diagnostics

`LARECOMP_BENCHMARK=<scene file>` enables the harness; without it the counters, clocks and trace allocations are disabled. Scenes use scratch saves and scratch settings. `tools/benchmark-scenes.txt` documents the scene format; `tools/benchmark-scenes-extended.txt` is a 12-scene set of loaded places, described in `tools/benchmark-scenes-extended.md`.

Set `target_fps = 120` before the first `[scene]` to test throughput. Accepted values are 30 (default), 60 and 120. The harness writes this target to its scratch settings and records it in `passport.pass` as `cap30`, `cap60` or `cap120`. An effective target change during the measurement, including a thermal or display fallback, invalidates that repeat. A lower measured frame rate with an unchanged target is a valid result.

Report format 2 adds a bounded cooling gate at the title before every scene/repeat: `thermal_max = 0..6` (Android thermal status, default -1 disables it), `thermal_wait_s = 1..3600` (default 300). An unavailable status or timeout gives `harness_error` at `cooling`, with elapsed wait and observed statuses. It does not silently proceed with a hot device. The title is still rendered while waiting.

## Determinism and Interference Lockdown

During an active benchmark run (`LARECOMP_BENCHMARK`), external and UI mutators are isolated so scene measurements reflect deterministic workload execution:

- **Input, touch, pause menu, and motion:** Live gamepad, keyboard, raw-pad JNI, touch controls, `AC_BACK` pause menu open, and gyro/accelerometer motion are blocked (`LARECOMP_NO_USER_INPUT=0` can opt out on debug runs).
- **Render overrides:** `motion = 0`, `thermal_cap = 0`, `frame_generation = 0`, and `hdr_paper_white_auto = 0` are forced; `LARECOMP_PASS_RING` diagnostic ring capture is suppressed unless explicitly set via environment variable.
- **HDR display state freeze:** Once initialized, `HDR` paper-white, peak luminance, and display brightness updates from `HdrSdrRatioChangedListener` / `ContentObserver` are frozen so `setWindowHdrMode()` and `vkDeviceWaitIdle` backend refreshes cannot stall mid-window.
- **Pipeline cache autosave isolation:** Background pipeline cache growth saves (`pcache_autosave_poll` / `fsync`) are suppressed during warmup and the measured window, then flushed cleanly after each scene repeat completes.
- **Warmup, DVFS stability, and pan validation:** `warmup_s` defaults to `25` seconds; optional `dvfs_stable_s` and `dvfs_stable_pct` (default `3.0%`) hold warmup extension up to `warmup_max_s` until rolling 5-second frametime averages stabilize. `TM_STEP = 0` is re-asserted every tick, and `pan_deg_per_s` validates final camera yaw within pan tolerance. Optional `screenshot = 1` captures one clean engine frame (`<scene>_r<rep>.png`, converted cleanly to 8-bit `sRGB` from both SDR and `HDR10` / `FP16` swapchains) strictly after the measured window ends (`S_MEASURED`).

## Target FPS, Cooling, and Scene State Checks

`LARECOMP_TARGET_FPS` supports numeric caps (`1..300`) as well as `0` or `uncapped` (`budget_ms = 0`, disabling budget stall attribution and headroom calculation while still recording all timing percentiles and presentation intervals). Default budget without override is `1000/30` ms (or `g_settings.fps_mode`-derived target when applicable).

Link's height is checked against the scene's `pos` Y (tolerance 2 units) after the settle and at the measured window's start and end; outside it the repeat is `harness_error` at `position` (fallen, swimming, standing on a roof). `report.json` and `report.csv` record `y_settle`, `y_window_start` and `y_window_end`.

Link's place is checked against the scene's `pos` after the settle, on every frame of the camera turn and the warm-up, and at the window's start and end: taken more than 3 units away in X/Z (an event, or the game's own warp) is `harness_error` at `position` with where he went. The camera turn's 30 s count only in the world: the short event after a load, and a load, stop the clock (an event over 30 s is `harness_error` at `camera`). When the camera is set, the time of day must be the scene's (within 0.5 of 360); otherwise `harness_error` at `hold_time`.

Slots from before the paraglider (`IsGet_PlayerStole2` false) are left out of the scratch copy: in them the game takes Link back to the Great Plateau and keeps its own time. A save with no other slot is `harness_error` at `save`. The player's save is never changed.

`LARECOMP_LOG_BENCHMARK=1` logs a `[benchmark] trace` line (step, Link's position, the time, the camera's angles and error) every second from the arrival to the window, and every frame of the camera turn.

Between scenes, a 60-second watchdog bounds the wait for guest threads to stop during reboot. A timeout writes `harness_error` at `reboot` and exits the run; it cannot safely reset guest memory while an old thread is still alive.

## Frames, Display Timing, Refresh Tracking, and Window Validity

`frames.csv` includes title, arrival, camera, warmup and measured-window frames; `window=1` selects the latter. Cold-start activity is therefore retained without weakening the warmup. Every row includes `refresh_hz`, `vsync_ms`, target budget comparison, and raw counter deltas (plus optional present-stage timestamps when `LARECOMP_BENCHMARK_PRESENT_STAGES=1`). `report.json` aggregates measured-window rows only (`win[]` grows dynamically for high-refresh / `>130 FPS` uncapped runs). `game_period_ms` (also the legacy `frame_ms`) is the game's present-to-present wall period, not a scanout interval. CPU work uses the existing pacer signal: game wall time minus kernel blocking, maxed with render work; it is not pure scheduled CPU time. GPU busy samples use the existing cumulative timestamp queries and are asynchronous estimates; a `>100 ms` hitch and its next frame have unknown GPU samples (`-1` internally, excluded from percentiles). Headroom is budget minus `max(CPU,GPU)`; unknown input yields an empty CSV cell / no percentile sample, never zero.

Actual presentation timestamps come from `VK_GOOGLE_display_timing`, drained completely on `VK_INCOMPLETE` and kept in sync with live OS `DisplayManager` refresh-rate updates. The present ID is joined to the game's exact handoff timestamp across the render queue. `display_period_ms` tracks visible hold intervals across monotonic actual timestamps. When `present_id > prev_present_id + 1`, SurfaceFlinger coalesced/dropped queued frames are accumulated into `dropped_presents`. Missing feedback stays empty and is counted; no CPU timestamp substitutes for scanout. The harness drains feedback for one second after the window and records:

- `refresh_hz_min`, `refresh_hz_max`, `refresh_change_count`: live display refresh bounds during the window; a refresh shift (`>= 1.5 Hz`) marks the repeat `"invalid_refresh_change"`.
- `display_feedback_coverage_pct`: share of window presents with resolved display timing (`missing_display` and excess `dropped_presents` reduce coverage); when display timing is active, coverage `< 95.0%` marks the repeat `"low_feedback_coverage"`.
- Actual-period VSync buckets relative to live `vsync_ms`: `display_vsync_le_1v`, `display_vsync_le_2v`, `display_vsync_le_3v`, `display_vsync_gt_3v` and their percentages (`<= 1.25V`, `<= 2.25V`, `<= 3.25V`).

## Cache Passport, Power Telemetry, and Environment Audit

`report.json` splits shader and pipeline cache classification into `spirv_cache_state`, `pipeline_cache_state`, and combined `shader_cache_at_start`, captured atomically before the measured window (`spirv_files` excludes `.fp16.spv` and `.smeta`, which are reported separately as `spirv_fp16_files` and `spirv_smeta_files`; `pipeline_file`, `pipeline_bytes`, and `pipeline_loaded_bytes` are included alongside `build_type` and `passport.settings`). `env_diag` records whether any profiling/override env flags or `settings.log_file=1` contaminated the run (`"0"` overrides are treated as inactive).

`power_window` integrates 1 Hz Android battery/current telemetry across `S_WINDOW` (`mean_watts`, `energy_j`, `mj_per_frame`, `samples`, `valid_samples`, `usb_confounded`). Any sample with `plugged > 0` sets `usb_confounded: true` and reports `null` for `mean_watts`, `energy_j`, and `mj_per_frame` so USB-powered distortion is never mistaken for battery draw.

## Counters and Attribution

Counters record completed shader/program/pipeline jobs (worker elapsed time, possibly overlapping), blocking pipeline waits, CPU waits on the GPU timeline, CPU texture upload work (including decode), guest texture bytes uploaded, BC/ASTC CPU decode, and guest storage/file reads (count, successful bytes and elapsed time). BC render-target readback decodes are included. Upload duration includes decode: do not add them. File I/O on other guest threads and worker builds are correlations within the interval, not an exclusive critical-path decomposition. Operations spanning a boundary are charged to their completion interval; the first interval starts at benchmark boot. No counters are reset while workers run; `skipped_draws`, `skipped_building`, and `shader_compiles` use monotonic atomic totals so window deltas cannot miss or double-count across threads.

When `budget_ms > 0`, for each game period over `budget_ms + budget_eps_ms`, `likely_cause` chooses the largest measured stall covering at least 25% of the excess and 0.1 ms: pipeline wait, GPU wait above the window median, texture decode, upload excluding decode, or file read. Otherwise completed builds give `pipeline_activity` (correlation), then `unknown`. Counts and raw counter totals are in each result's `long_frame_causes` and `window_counters`.

The cumulative relaxed-atomic counters and largest-stall / 25%-excess heuristic are adapted from [SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp/tree/257b1f3), `runtime/perfcount.h` and `tools/perf_routes.py`. This implementation uses an absolute frame budget instead of twice the median, includes BC decoding, gates collection behind the benchmark flag, and labels background compilation as activity. Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors; Copyright (c) 2026 Peiikai (LAS Recomp). MIT permission and copyright notice: `third_party/licenses/SavageWindRecomp.txt`.

## Checking render resolution on Android

Set `LARECOMP_BENCHMARK_CONFIG=1` to log the scale every two seconds. In each `[matrix-scale]` line, `render` is the composited image including the HUD. `scene` is the scaled size of a full 1600×900 scene target. Individual passes can use smaller targets. The line also records the shadow and frame generation settings. For example, at 2× on a 3120×1440 display with unlocked aspect and screen output, the full scene is 3900×1800 and the composited image is 3120×1440.

Run `cc -std=gnu11 tools/test_output_scale.c runtime/nvn/output_scale.c -lm -o test-scale && ./test-scale` from the repository root to check these sizes.
