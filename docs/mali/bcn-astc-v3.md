# Experimental GPU BC → ASTC transcode

Set `LARECOMP_BCN_ASTC_V3=1` before startup to opt in. An unset or zero value keeps the upstream upload policy. When the device can sample the source BC format directly, it keeps that format.

The experiment uses Leegao's [BC decoders and ASTC shader v3](https://github.com/leegao/bcn_layer/tree/88b682777d6a9cae1f8787edd3cc1a1ebd98527b) for sampled block-linear BC2, BC3 and BC7 textures without native support. It requires Android, Vulkan 1.2, ASTC LDR, shaderFloat16, shaderInt8 and support for the destination image. It preserves UNORM versus sRGB and leaves BC1, BC4, BC5 and BC6H on the existing paths. Preparation or ASTC image allocation failure falls back to CPU decode. Render targets, sparse or linear textures and unsupported dimensions are excluded. A later copy or render use restores the regular backing from the original BC blocks. See the [vendored shaders](../../third_party/bcn_layer_shader_v3/README.md) for provenance and reproduction.

The overlap with [#579](https://github.com/mamcjr/BOTWRecompAndroid/pull/579) is BC3. That proposal encodes BC3 and BC5_UNORM on the CPU. If it lands, the useful comparison for BC3 is CPU ASTC versus GPU ASTC at the same resolution, rather than comparing both to RGBA8. The GPU path also covers BC2 and BC7.

## Reproduce the on-device comparison

Run the same build twice per pair, toggling only the switch. Use the same save, settings, driver, starting temperature, and internal resolution. Log the exact APK commit and device/driver. Collect cold startup and warm 120-second runs separately, alternating order across at least three pairs. Use the project's [benchmark harness](../BENCHMARK.md) for per-frame GPU/CPU times and upload counters, and sample Android PSS with `adb shell dumpsys meminfo com.botwrecomp.android`.

```sh
pkg=com.botwrecomp.android
activity="$pkg/com.botwrecompandroid.BOTWRecompAndroidActivity"
mode=1 # Repeat with 0 for the baseline
adb shell am force-stop "$pkg"
adb shell am start -n "$activity" --es env "LARECOMP_BCN_ASTC_V3=$mode"
```

Check `[bcn-astc-v3]` startup and upload messages. Compare frame time p50/p95/p99, peak PSS and Vulkan allocated memory separately, time to load, and upload hitches. Capture matching frames with foliage, clouds, particles and UI. Check BC3 alpha separately from RGB and compare cutout edges. Repeat with a Vulkan validation build to look for copy, view and synchronization errors.

The host test checks production format mapping and command recording for one-, two- and three-batch uploads, including odd mip dimensions and a nonzero layer. ASTC 4×4 uses 16 bytes per full 4×4 block versus 64 bytes for RGBA8, excluding allocation alignment, staging and metadata. Recompression is lossy. On-device visual results, process memory and frame-time measurements are pending.
