# Bounded Mali render-pass splits

On Android with the ARM Mali driver, `LARECOMP_MALI_TILE_SPLIT=1` lets an asynchronous render pass with depth and at least three bound color attachments continue past the default 3 ms submission threshold. The next timed checkpoint at or beyond 6 ms since the last submission still submits. A pass that has drawn with in-place attachment feedback keeps the normal threshold. The checkpoints run every 32 draws, so these thresholds measure CPU translation time and do not cap elapsed GPU time.

The flag is off by default. An explicit `LARECOMP_VK_SPLIT_US` takes precedence. Pass boundaries, menu exclusions, guest fence submissions, Vulkan barriers, and both classic and dynamic rendering paths retain their normal handling.

[#586](https://github.com/mamcjr/BOTWRecompAndroid/pull/586) also addresses timed splits. This experiment keeps a bounded delay and limits it to passes with multiple attached color targets and depth. Run it independently of #586's render-pass merge/split suppression when comparing results.

## A/B on Android

Compare A (`0`, baseline with counters) and B (`1`, deferred with the same counters) using the same build and driver. Start each run in a fresh process. Use a scratch save when collecting automated benchmark data.

```sh
pkg=com.botwrecomp.android
activity="$pkg/com.botwrecompandroid.BOTWRecompAndroidActivity"
adb shell am force-stop "$pkg"
adb shell am start -n "$activity" --es env LARECOMP_MALI_TILE_SPLIT=0
# Repeat with 1 after force-stopping the app.
adb logcat -v threadtime -s BOTWRecompAndroid
```

Keep the rendering mode, feedback setting, frame cap, resolution and scale, driver, save, and starting temperature fixed. Use the same camera and route. Record cold-cache behavior separately, then alternate at least three warm A/B pairs. Include an outdoor scene with vegetation or decals, an indoor scene, and a menu transition. Compare same-frame images for color, depth, and decals. Use the [benchmark diagnostics](BENCHMARK.md) to capture median, p95, and p99 game, GPU, and CPU times. Record GPU clocks, temperature, hitches, and PSS when available.

The startup `[mali-tiles]` line gives the selected policy. Periodic lines count timed splits, splits in the qualifying passes, qualifying pass starts, color attachment LOAD operations within those passes, and deferred checkpoints. Normalize the counts by the number of frames in each sample window. Requested LOAD operations indicate when the renderer asked Vulkan to preserve content. Physical memory traffic requires hardware counters. Fewer splits can reduce tile writeback and reloads, while delaying submission can leave the GPU idle or increase a pass's intermediate geometry footprint.

## Verification

Run `python3 tools/test_mali_tile_split.py` to compile and exercise the production decision logic with a simulated clock, including the default, opt-in, explicit timing override, menu, feedback, and Qualcomm paths. The test exercises submission decisions and counters. Mali hardware A/B, visual parity, sustained pacing, and Android validation remain pending.
