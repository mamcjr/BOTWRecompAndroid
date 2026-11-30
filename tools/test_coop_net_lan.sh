#!/bin/sh
# LAN discovery + unique-name test on one PC (Linux / WSL with clang). Hosts a room with coop_bot, lists it with
# `coop_bot -D`, then joins guests: a name clash must be refused (exit 3, "already in use"), two distinct names both join.
# WSL2 does not loop broadcasts back to the sender, so the beacon is also sent to 127.0.0.1 (SAVAGEWIND_COOP_BEACON_TO).
#   wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_net_lan.sh'
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
export BIN=${BIN:-/tmp/coop_bot_bin}
sh "$HERE/coop_bot.sh" -D -t 0.1 >/dev/null 2>&1   # (build once)
BOT="$BIN"
PORT=47555
CODE=TESTCODE
fail=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1"; fail=1; fi; }

SAVAGEWIND_COOP_BEACON_TO=127.0.0.1 "$BOT" -H $PORT -c $CODE -n Host -t 40 >/tmp/lan_host.log 2>&1 &
HP=$!
sleep 2
"$BOT" -D -t 5 >/tmp/lan_disc.log 2>&1
grep -q "room \"Host\" at 127.0.0.1:$PORT, 1/4 players, code needed, same build" /tmp/lan_disc.log && check "discovery lists the room" ok || check "discovery lists the room" no

"$BOT" 127.0.0.1:$PORT -c $CODE -n host -t 8 >/tmp/lan_g_dup_host.log 2>&1; rc=$?
[ $rc = 3 ] && grep -q "already in use" /tmp/lan_g_dup_host.log && check "guest named like the host is refused" ok || check "guest named like the host is refused (rc=$rc)" no

"$BOT" 127.0.0.1:$PORT -c $CODE -n Ana -t 12 >/tmp/lan_g_ana.log 2>&1 &
G1=$!
sleep 4
"$BOT" 127.0.0.1:$PORT -c $CODE -n ANA -t 8 >/tmp/lan_g_dup_guest.log 2>&1; rc=$?
[ $rc = 3 ] && grep -q "already in use" /tmp/lan_g_dup_guest.log && check "guest named like another guest is refused" ok || check "guest named like another guest is refused (rc=$rc)" no
"$BOT" 127.0.0.1:$PORT -c $CODE -n Bob -t 6 >/tmp/lan_g_bob.log 2>&1; rc=$?
[ $rc = 0 ] && grep -q "we are player 2" /tmp/lan_g_bob.log && check "second distinct name joins as player 2" ok || check "second distinct name joins (rc=$rc)" no
grep -q "we are player 1" /tmp/lan_g_ana.log && check "first guest joined as player 1" ok || check "first guest joined as player 1" no
kill $G1 $HP 2>/dev/null; wait 2>/dev/null
exit $fail
