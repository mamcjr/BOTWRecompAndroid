#!/bin/sh
# Builds tools/coop_bot.c with runtime/coop_net.c (Linux / WSL Ubuntu with clang: coop_net.c uses its extensions) and runs it with the given arguments.
# From Windows:  wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/coop_bot.sh 192.168.1.4 -c P1TESTE'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
BIN=${BIN:-/tmp/coop_bot_bin}
if [ ! -x "$BIN" ] || [ "$HERE/coop_bot.c" -nt "$BIN" ] || [ "$HERE/../runtime/coop_net.c" -nt "$BIN" ]; then
    clang -std=gnu11 -O1 -g -Wall -D_GNU_SOURCE -I"$HERE/../runtime" -o "$BIN" \
        "$HERE/coop_bot.c" "$HERE/../runtime/coop_net.c" -lpthread -lm
fi
exec "$BIN" "$@"
