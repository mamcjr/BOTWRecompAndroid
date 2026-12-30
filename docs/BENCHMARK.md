# Built-in benchmark diagnostics

## From the menu

Settings > Video > Benchmark (Android, game version 1.9.0) runs the same sequence for the player, with the settings they have at that moment, frame rate limit and frame generation included. `runtime/benchmark.h` is its interface and `runtime/ui/benchmark_ui.mm` its screens.

- The places are in `assets/benchmark/scenes.txt`: Hateno Village, Zora's Domain and Hyrule Field, a 40 s window each. The camera goes round once in the warm-up, which prepares the shaders the turn needs, and once in the window.
- The save is made on the phone (`runtime/bench_save.c`) from the initial values in the player's own `Pack/Bootup.pack` plus the short list in `assets/benchmark/save.txt`, so the APK carries nothing of the game's. The run mounts it from `benchmark/save`; the player's saves are neither read nor written.
- The player's controls are off. The strip over the game shows the place, the step and a Stop button; the back button, Esc or B stops it when pressed twice.
- It ends on the start screen with the report on the Video page. "Copy result" gives it as text. `benchmark/report.json` and `report.csv` keep the last run; the traces and `frames.csv` are not written.
- A change of the frame rate target in the window doesn't fail the place: the heat lowering it is part of what the player gets. Going to the background starts the place's warm-up again.
- Multiplayer has to be off.

`tools/test_bench_save.c` checks the generated save on a computer with an extracted 1.9.0 RomFS.

## From a scene file

`LARECOMP_BENCHMARK=<scene file>` enables the harness; without it the counters, clocks and trace allocations are disabled. Scenes use scratch saves and scratch settings. `tools/benchmark-scenes.txt` documents the scene format; a scene can also have `turn = 360` (the camera goes round once in the warm-up and once in the window; 0, 360 or 720, either way) and `title = <the place's name>`; `tools/benchmark-scenes-extended.txt` is a 12-scene set of loaded places, described in `tools/benchmark-scenes-extended.md`.

Set `target_fps = 120` before the first `[scene]` to test throughput. Accepted values are 30 (default), 60 and 120. The harness writes this target to its scratch settings and records it in `passport.pass` as `cap30`, `cap60` or `cap120`. An effective target change during the measurement, including a thermal or display fallback, invalidates that repeat. A lower measured frame rate with an unchanged target is a valid result.

Report format 2 adds a bounded cooling gate at the title before every scene/repeat: `thermal_max = 0..6` (Android thermal status, default -1 disables it), `thermal_wait_s = 1..3600` (default 300). An unavailable status or timeout gives `harness_error` at `cooling`, with elapsed wait and observed statuses. It does not silently proceed with a hot device. The title is still rendered while waiting.

Link's height is checked against the scene's `pos` Y (tolerance 2 units) after the settle and at the measured window's start and end; outside it the repeat is `harness_error` at `position` (fallen, swimming, standing on a roof). `report.json` and `report.csv` record `y_settle`, `y_window_start` and `y_window_end`.

Link's place is checked against the scene's `pos` after the settle, on every frame of the camera turn and the warm-up, and at the window's start and end: taken more than 3 units away in X/Z (an event, or the game's own warp) is `harness_error` at `position` with where he went. The camera turn's 30 s count only in the world: the short event after a load, and a load, stop the clock (an event over 30 s is `harness_error` at `camera`). When the camera is set, the time of day must be the scene's (within 0.5 of 360); otherwise `harness_error` at `hold_time`.

A scene can also make Link run laps from the warm-up on, with the camera turning to where he goes. A still picture leaves out what that costs: places coming into view, other materials, pipelines not built yet. `run = <radius>` (3 to 200) is a circle around `pos`. `route = X Z, X Z, ...` is 2 to 32 points of your own, and more `route` lines add points; a line with over 126 characters of points is refused. When something stops him for 1.5 s he jumps, and the next time he lets go of what he holds and takes the next point. In these scenes his place is checked against the route's reach plus 30 units in X/Z and 40 in height, the camera's drift is not checked, and running less than 2 units per second over the window is `harness_error` at `check`. A scene with laps can't have `turn`: both steer the camera. `moved` in the report is the distance he ran, and a `[benchmark] run` line logs where he is every 0.25 s.

Slots from before the paraglider (`IsGet_PlayerStole2` false) are left out of the scratch copy: in them the game takes Link back to the Great Plateau and keeps its own time. A save with no other slot is `harness_error` at `save`. The player's save is never changed.

`LARECOMP_LOG_BENCHMARK=1` logs a `[benchmark] trace` line (step, Link's position, the time, the camera's angles and error) every second from the arrival to the window, and every frame of the camera turn.

Between scenes, a 60-second watchdog bounds the wait for guest threads to stop during reboot. A timeout writes `harness_error` at `reboot` and exits the run; it cannot safely reset guest memory while an old thread is still alive.

`frames.csv` includes title, arrival, camera, warmup and measured-window frames; `window=1` selects the latter. Cold-start activity is therefore retained without weakening the warmup. Every row has the selected frame budget comparison and raw counter deltas. `report.json` aggregates measured-window rows only. `game_period_ms` (also the legacy `frame_ms`) is the game's present-to-present wall period, not a scanout interval. CPU work uses the existing pacer signal: game wall time minus kernel blocking, maxed with render work; it is not pure scheduled CPU time. GPU busy samples use the existing cumulative timestamp queries and are asynchronous estimates; a >100 ms hitch and its next frame have unknown GPU samples. Headroom is budget minus max(CPU,GPU); unknown input yields an empty CSV cell / no percentile sample, never zero.

Actual presentation timestamps come from `VK_GOOGLE_display_timing`. The present ID is joined to the game's exact handoff timestamp across the render queue. `display_period_ms` requires consecutive game frames, consecutive present IDs and monotonic actual timestamps. Window presentation percentiles require both endpoints in the window. Missing feedback stays empty and is counted; no CPU timestamp substitutes for scanout. The harness drains feedback for one second after the window. These extension timestamps describe Android presentation timing, not an independently measured panel scanout.

Counters record completed shader/program/pipeline jobs (worker elapsed time, possibly overlapping), blocking pipeline waits, CPU waits on the GPU timeline, CPU texture upload work (including decode), guest texture bytes uploaded, BC/ASTC CPU decode, and guest storage/file reads (count, successful bytes and elapsed time). BC render-target readback decodes are included. Upload duration includes decode: do not add them. File I/O on other guest threads and worker builds are correlations within the interval, not an exclusive critical-path decomposition. Operations spanning a boundary are charged to their completion interval; the first interval starts at benchmark boot. No counters are reset while workers run.

For each game period over 1000/target_fps ms, `likely_cause` chooses the largest measured stall covering at least 25% of the excess and 0.1 ms: pipeline wait, GPU wait above the window median, texture decode, upload excluding decode, or file read. Otherwise completed builds give `pipeline_activity` (correlation), then `unknown`. Raw values remain available for every category, so this heuristic cannot turn a coincident worker build into a proven blocking cause. Small pacing jitter also counts as over budget, with no hidden epsilon. Counts and raw counter totals are in each result's `long_frame_causes` and `window_counters`.

The cumulative relaxed-atomic counters and largest-stall / 25%-excess heuristic are adapted from [SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp/tree/257b1f3), `runtime/perfcount.h` and `tools/perf_routes.py`. This implementation uses an absolute frame budget instead of twice the median, includes BC decoding, gates collection behind the benchmark flag, and labels background compilation as activity. Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors; Copyright (c) 2026 Peiikai (LAS Recomp). MIT permission and copyright notice: `third_party/licenses/SavageWindRecomp.txt`.

## Checking render resolution on Android

Set `LARECOMP_BENCHMARK_CONFIG=1` to log the scale every two seconds. In each `[matrix-scale]` line, `render` is the composited image including the HUD. `scene` is the scaled size of a full 1600×900 scene target. Individual passes can use smaller targets. The line also records the shadow and frame generation settings. For example, at 2× on a 3120×1440 display with unlocked aspect and screen output, the full scene is 3900×1800 and the composited image is 3120×1440.

Run `cc -std=gnu11 tools/test_output_scale.c runtime/nvn/output_scale.c -lm -o test-scale && ./test-scale` from the repository root to check these sizes.
