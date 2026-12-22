#!/bin/sh
# Unit tests of frame generation's scene camera (runtime/nvn/vulkan/scene_cam.h) under ASan / UBSan.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/scene_cam_tests}
mkdir -p "$OUT"
clang -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra \
    -o "$OUT/test_scene_cam" "$HERE/test_scene_cam.c" -lm
"$OUT/test_scene_cam"
