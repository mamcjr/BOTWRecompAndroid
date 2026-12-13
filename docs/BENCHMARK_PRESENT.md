# Android presentation timing by game frame

Set `LARECOMP_BENCHMARK_PRESENT_STAGES=1` alongside the existing benchmark setting before launch. Use asynchronous rendering with Android display timing available, frame generation off and a fresh output directory. Keep the option unchanged for the run. This diagnostic adds host clock reads to the presentation path. Compare with a run that has the option unset before drawing conclusions about performance.

The existing `frames.csv` gains ten trailing timestamps only when enabled. All use the host monotonic clock in nanoseconds. The benchmark joins display feedback by presentation ID and game handoff. Missing display feedback, a skipped frame, an acquire retry or an unsupported path leaves stage fields empty. In synchronous mode the enqueue column is empty.

| Interval | What it includes |
|---|---|
| Handoff to enqueue | Admission to the asynchronous request queue, including a possible wait for an earlier present |
| Enqueue to render present start | Time until the render thread starts processing the presentation request, including earlier work |
| Render present start to slot wait | Preparation before the swapchain slot wait |
| Slot wait start to end | Waiting on the previous use of the slot |
| Slot wait end to acquire start | Host work between the two calls |
| Acquire start to end | Host time in the successful image acquisition |
| Acquire end to submit start | Recording the final image and overlay, plus intervening host work |
| Submit start to end | Host time in the final submission helper, including any waits |
| Submit end to present call | Preparation up to the existing queue timestamp immediately before the watchdog and present call |
| Present call to actual presentation | Remaining time to display, which may include GPU execution, scheduling and scanout timing |

The submit timestamps cover the presentation submission only. They cannot establish GPU completion. The duration to return from the present call is recorded separately because it can overlap the final interval and even end after the image is displayed.

## Reading the slowest frames

Run `python3 tools/benchmark_present_stages.py path/to/frames.csv` for one CSV row per scene and repeat. The slowest 1% is selected from display intervals with consecutive frames and presentation IDs inside each measurement window. The low FPS value uses the entire selected tail. The duration columns use only selected intervals with complete timestamps on **both** frames. Compare `complete_pairs` and `slow_pairs` before interpreting them. The tool never replaces a missing sample with a faster one.

For each complete interval, the display period equals the handoff period plus the change in handoff-to-display latency. Each `delta_*_ms` is the current frame's stage duration minus the preceding frame's duration. Positive values stretch the displayed interval and negative values shorten it. The final `present_call_ms` field is an overlapping diagnostic. Exclude it from the sum. A large signed change alone does not identify a causal GPU bottleneck.
