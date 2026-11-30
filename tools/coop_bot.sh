#!/bin/sh
# Builds tools/coop_bot.c with runtime/coop_net.c (Linux / WSL Ubuntu with clang: coop_net.c uses its extensions) and runs it with the given arguments.
# From Windows:  wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/coop_bot.sh 192.168.1.4 -c P1TESTE'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
BIN=${BIN:-/tmp/coop_bot_bin}
stale=0
for f in "$HERE/coop_bot.c" "$HERE/../runtime/coop_net.c" "$HERE/../runtime/coop_net.h" "$HERE/../runtime/coop_wire.inc" "$HERE/../runtime/coop_stun.inc" \
    "$HERE/../runtime/coop_xfer.inc" "$HERE/../runtime/coop_session.c" "$HERE/../runtime/coop_session.h" "$HERE/../runtime/coop_save.c" \
    "$HERE/../runtime/coop_save.h" "$HERE/../runtime/botw_formats.c"; do
    [ "$f" -nt "$BIN" ] && stale=1
done
if [ ! -x "$BIN" ] || [ $stale = 1 ]; then
    # (BOT_CFLAGS: e.g. the sanitizers)
    # shellcheck disable=SC2086
    clang -std=gnu11 -O1 -g -Wall -D_GNU_SOURCE ${BOT_CFLAGS:-} -I"$HERE/../runtime" -o "$BIN" \
        "$HERE/coop_bot.c" "$HERE/../runtime/coop_net.c" "$HERE/../runtime/coop_session.c" "$HERE/../runtime/coop_save.c" \
        "$HERE/../runtime/botw_formats.c" -lpthread -lm
fi
exec "$BIN" "$@"
