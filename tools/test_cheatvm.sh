#!/bin/sh
# Host tests of runtime/cheatvm.c (the cheat file parser and VM) under ASan / UBSan.
#   wsl -d Ubuntu-26.04 -e bash -lc 'sh /mnt/d/.../tools/test_cheatvm.sh [<a cheat .txt>]'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/cheatvm_tests}
mkdir -p "$OUT"
gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra \
    -I"$HERE/../runtime" -o "$OUT/test_cheatvm" "$HERE/test_cheatvm.c" -lm
"$OUT/test_cheatvm" "$@"
