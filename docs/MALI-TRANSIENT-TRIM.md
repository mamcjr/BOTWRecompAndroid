# Opt-in transient buffer trimming on Mali

A burst of uploads, such as during a fast travel, can grow the Vulkan transient ring. The default policy checks for excess idle buffers on the allocation slow path after 300 presents. The opt-in policy checks during submissions, at most once per second, using the host clock so that low frame rates do not extend the idle window. It keeps up to two regular-size chunks for reuse and can release oversized chunks after about 10 seconds of inactivity. When choosing a free chunk, it prefers the smallest that fits.

Retirement uses the completed submission sequence. Guest copybacks are drained before any retired allocation is destroyed. The log reports the capacity of the buffers released by the application's allocator. Android PSS and driver heap block usage are separate measurements.

This flag is off by default. It uses the existing Android Mali driver check and requires no additional Vulkan extensions.

## Validation

Run the allocator-mock test with:

    python3 tools/test_mali_transient_trim.py

With a synthetic burst of six chunks totaling 640 MiB, the baseline submission retains all 640 MiB. The opt-in submission returns 512 MiB and leaves two regular chunks totaling 128 MiB at the same completed sequence and clock value. The test also covers recent use, in-flight chunks, copyback ordering, and best-fit versus legacy selection. Android hardware measurements are pending.

For a device A/B, install one build and use its full commit SHA in the results. Start a new process for each setting. Switch between `0` and `1` while holding the other launch options fixed:

    pkg=com.botwrecomp.android
    adb shell am force-stop "$pkg"
    adb shell am start -n "$pkg/com.botwrecompandroid.BOTWRecompAndroidActivity" \
        --es env LARECOMP_MALI_TRANSIENT_TRIM=0

On each run, load the same save, use the same camera and preset, and fast travel to the same destination. Capture the process log and sample PSS before fast travel, at arrival, and 15, 30 and 60 seconds afterward with `adb shell dumpsys meminfo "$pkg"`. Compare the `[mali-ring]` messages and the existing ring and GPU memory counters. Repeat three times per setting from similar thermal and cache conditions. Record the GPU model and driver, actual render extent, peak and settled PSS, retained ring capacity, p95/p99 frame time and any visual or validation errors. [Built-in benchmark diagnostics](BENCHMARK.md)
