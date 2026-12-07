#!/bin/sh
# Host tests of runtime/cheatreloc.c and cheatvm.c's relocation, under ASan / UBSan.
#   wsl -d Ubuntu-26.04 -e bash -lc 'sh /mnt/d/.../tools/test_cheatreloc.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/cheatreloc_tests}
mkdir -p "$OUT"
gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra \
    -I"$HERE/../runtime" -o "$OUT/test_cheatreloc" "$HERE/test_cheatreloc.c" -lm
"$OUT/test_cheatreloc"
