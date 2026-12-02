#!/bin/sh
# Unit tests of the PC compatibility mode (runtime/coop_net.c, tools/test_coop_pc.c) under ASan / UBSan; then, when asked, the loopback run
# against coop_bot -P (tools/test_coop_pc_lan.sh).
#   wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_pc.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/coop_net_tests}
mkdir -p "$OUT"
clang -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -D_GNU_SOURCE -Wall -Wno-unused-function \
    -I"$HERE/../runtime" -o "$OUT/test_coop_pc" "$HERE/test_coop_pc.c" -lpthread -lm
"$OUT/test_coop_pc"
[ "${LAN:-0}" = 1 ] && sh "$HERE/test_coop_pc_lan.sh"
exit 0
