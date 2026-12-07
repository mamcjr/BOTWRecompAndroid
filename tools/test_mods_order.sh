#!/bin/sh
# Host test of the mods' order (runtime/mods.c). wsl -d Ubuntu-26.04 -e bash -lc 'sh /mnt/d/.../tools/test_mods_order.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/mods_order_tests}
mkdir -p "$OUT"
clang -std=gnu11 -O1 -g -fsanitize=address,undefined -D__ANDROID__ -Wall -Wextra -Wno-unused-result \
    -I"$HERE/../runtime" -o "$OUT/test_mods_order" "$HERE/test_mods_order.c" "$HERE/../runtime/mods.c" -lm
"$OUT/test_mods_order"
