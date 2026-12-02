#!/bin/sh
# Unit and fuzz tests of the co-op internet layer (runtime/coop_wire.inc, coop_stun.inc, coop_net.c) under ASan / UBSan.
#   wsl -d Ubuntu-26.04 -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_net_units.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/coop_net_tests}
mkdir -p "$OUT"
gcc -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-function \
    -I"$HERE/../runtime" -o "$OUT/test_coop_wire" "$HERE/test_coop_wire.c"
"$OUT/test_coop_wire"
clang -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -D_GNU_SOURCE -Wall -Wno-unused-function \
    -I"$HERE/../runtime" -o "$OUT/test_coop_net_units" "$HERE/test_coop_net_units.c" -lpthread -lm
"$OUT/test_coop_net_units"
