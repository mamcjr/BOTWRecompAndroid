# BCn transcode shaders

These files come from [leegao/bcn_layer at shader-v3](https://github.com/leegao/bcn_layer/tree/88b682777d6a9cae1f8787edd3cc1a1ebd98527b).
The ASTC encoder is by Lee Gao (MIT, 2026). The S3TC and BC7 decode shaders and their headers are from Granite by
Hans-Kristian Arntzen and retain their MIT notices. See [LICENSE](LICENSE) for the layer's license.

The build embeds the three SPIR-V modules. Generate them with [Slang 2026.10.2](https://github.com/shader-slang/slang/releases/tag/v2026.10.2)
and the `glslc` and `spirv-val` from Android NDK r30.

```sh
generated=$(mktemp -d)
slangc astc_encoder.slang -target glsl -line-directive-mode none > "$generated/astc_encoder.comp"
glslc -O --target-env=vulkan1.1 -c "$generated/astc_encoder.comp" -o astc_encoder.spv
for shader in s3tc bc7; do
  glslc -O --target-env=vulkan1.1 -I . -c "$shader.comp" -o "$shader.spv"
done
for shader in s3tc bc7 astc_encoder; do
  spirv-val --target-env vulkan1.1 "$shader.spv"
done
```
