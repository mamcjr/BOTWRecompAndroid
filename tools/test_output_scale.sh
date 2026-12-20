#!/bin/sh
# Build and run the dynamic output-scale controller tests without Android or a Vulkan device.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${TMPDIR:-/tmp}/botw-output-scale-test
mkdir -p "$OUT"
CC=${CC:-clang}
"$CC" -std=gnu11 -O1 -g -Wall -Wextra -D_DEFAULT_SOURCE -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -I"$ROOT/runtime" \
    "$ROOT/tools/test_output_scale.c" "$ROOT/runtime/nvn/output_scale.c" \
    -lm -lpthread -o "$OUT/test_output_scale"
"$OUT/test_output_scale"
