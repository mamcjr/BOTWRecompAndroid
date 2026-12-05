#!/bin/sh
# Unit tests of the frame generation pacer (runtime/nvn/vulkan/lsfg/lsfg_pacer.c, tools/test_lsfg_pacer.c) under ASan / UBSan.
#   wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_lsfg_pacer.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/lsfg_pacer_tests}
mkdir -p "$OUT"
clang -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -D_GNU_SOURCE -Wall \
    -o "$OUT/test_lsfg_pacer" "$HERE/test_lsfg_pacer.c" "$HERE/../runtime/nvn/vulkan/lsfg/lsfg_pacer.c" -lm
"$OUT/test_lsfg_pacer"
