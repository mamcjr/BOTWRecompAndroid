#!/bin/bash
# End-to-end tests of "a guest plays in the host's world" (runtime/coop_xfer.inc, coop_session.c, coop_save.c) with two
# coop_bot processes under ASan + UBSan (Linux / WSL with clang), on copies of saves; and the unit / fuzz tests.
#   ROMFS=<dir>   an extracted 1.8.2 / 1.9.0 RomFS (only read: the save format)
#   HOST_SAVE / GUEST_SAVE=<save_0 dir>   saves of 1.8.2 / 1.9.0 (only read: copied)
#   OUT=<dir>     scratch (saves and the table cache, game data: keep it OUTSIDE the repo)
#   wsl -d Ubuntu-26.04 -e bash -lc 'bash /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_session.sh'
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
export COOP_ROMFS=${ROMFS:-$REPO/Dump/01007EF00011E000_v182/romfs}
HOST_SAVE=${HOST_SAVE:-$REPO/build/issue333-reporter-save}
GUEST_SAVE=${GUEST_SAVE:-$REPO/backup-saves-2026-11-01/v190-save_0}
OUT=${OUT:-/tmp/coop_session_test}
export BIN=${BIN:-/tmp/coop_bot_asan_bin}
export BOT_CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1}
SAN="$BOT_CFLAGS"
export SAVAGEWIND_COOP_BEACON_TO=
fail=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1"; fail=1; fi; }
want() { if grep -q -- "$2" "$3"; then check "$1" ok; else check "$1" no; tail -15 "$3"; fi; }
rm -rf "$OUT"
mkdir -p "$OUT"
sum() { (cd "$1" && find . -type f -exec sha256sum {} + | sort | sha256sum); }
H0=$(sum "$HOST_SAVE") G0=$(sum "$GUEST_SAVE")
export COOP_TABLE=$OUT/table.bin

echo "== units and fuzz"
clang -std=gnu11 -O1 -g $SAN -D_GNU_SOURCE -Wall -Wno-unused-function -I"$REPO/runtime" -o "$OUT/test_coop_xfer" \
    "$HERE/test_coop_xfer.c" "$REPO/runtime/coop_save.c" "$REPO/runtime/botw_formats.c" -lpthread -lm || exit 1
"$OUT/test_coop_xfer" "$COOP_ROMFS" "$COOP_TABLE" "$HOST_SAVE" "$GUEST_SAVE" && check "unit and fuzz tests" ok || check "unit and fuzz tests" no

sh "$HERE/coop_bot.sh" -D -t 0.1 >/dev/null 2>"$OUT/build.log"   # (build once)
[ -x "$BIN" ] || { cat "$OUT/build.log"; exit 1; }
BOT=$BIN
fresh() {  # host and guest saves of a case, as copies
    rm -rf "$OUT/$1"
    mkdir -p "$OUT/$1/out"
    cp -r "$HOST_SAVE" "$OUT/$1/host" && cp -r "$GUEST_SAVE" "$OUT/$1/guest"
}
host_up() {  # case port [env...]
    local c=$1 p=$2
    shift 2
    env "$@" "$BOT" -H "$p" -c SESS -n Zelda -V "$OUT/$c/host" -t 90 >"$OUT/$c/host.log" 2>&1 &
    HP=$!
    sleep 1
}

echo "== a guest enters, earns, rejoins, leaves"
fresh plain
host_up plain 47710
"$BOT" 127.0.0.1:47710 -c SESS -n Link -v "$OUT/plain/guest" "$OUT/plain/out" -e 7 -L 12 -w "$OUT/plain/rec" -t 60 >"$OUT/plain/guest.log" 2>&1
check "exit code (rc=$?)" "$([ $? = 0 ] && echo ok)"
L=$OUT/plain/guest.log
want "the world came over the network" "the host's world fetched" "$L"
want "entered" 'session: entered (host "Zelda")' "$L"
want "rejoined by itself" "rejoined the host" "$L"
want "same player id and port: no second slot at the host" "new session (player 1)" "$OUT/plain/host.log"
want "the host knows its guest is in its world" "player 1 is in our world" "$OUT/plain/host.log"
want "flags since the save, sent to the guest" "flag MapTower_01 at .* area 00000000" "$L"
want "a flag that turns on later" "flag MapTower_0[3-9] at .* area 00000000" "$L"
want "left: merged" "session: left (host" "$L"
A=$(grep -o "own save [0-9]* rupees" "$L" | grep -o "[0-9]*") B=$(grep -o "own save: [0-9]* rupees" "$L" | tail -1 | grep -o "[0-9]*")
[ -n "$A" ] && [ "$B" = $((A + 7)) ] && check "what the Link earned is home ($A -> $B rupees)" ok || check "what the Link earned is home ($A -> $B)" no
[ -d "$OUT/plain/out/session.done" ] && [ ! -e "$OUT/plain/out/session" ] && [ ! -e "$OUT/plain/out/session.ini" ] && check "the session is over on disk" ok || check "the session is over on disk" no
[ "$(sum "$OUT/plain/host")" = "$H0" ] && check "the host's save untouched" ok || check "the host's save untouched" no
for s in 0 1 2 3 4 5 6 7; do [ -d "$GUEST_SAVE/$s" ] && ! diff -rq "$GUEST_SAVE/$s" "$OUT/plain/guest/$s" >/dev/null && echo "   guest slot $s changed"; done
grep -h "kept beside\|the save before it" "$L" | head -2
kill $HP 2>/dev/null; wait 2>/dev/null

echo "== 5% loss, 60 +- 30 ms, both ways"
fresh loss
host_up loss 47711 SAVAGEWIND_COOP_SIM=60,30,5
SAVAGEWIND_COOP_SIM=60,30,5 "$BOT" 127.0.0.1:47711 -c SESS -n Link -v "$OUT/loss/guest" "$OUT/loss/out" -e 3 -L 8 -w "$OUT/loss/rec" -t 60 >"$OUT/loss/guest.log" 2>&1
check "exit code (rc=$?)" "$([ $? = 0 ] && echo ok)"
grep -h "world fetched" "$OUT/loss/guest.log"
want "entered" "session: entered" "$OUT/loss/guest.log"
want "left: merged" "session: left (host" "$OUT/loss/guest.log"
kill $HP 2>/dev/null; wait 2>/dev/null

echo "== a slow host (16 KB/s) and 20% loss: still whole"
fresh slow
host_up slow 47712 SAVAGEWIND_COOP_XFER_KBPS=16 SAVAGEWIND_COOP_SIM=20,10,20
"$BOT" 127.0.0.1:47712 -c SESS -n Link -v "$OUT/slow/guest" "$OUT/slow/out" -L 2 -t 60 >"$OUT/slow/guest.log" 2>&1
check "exit code (rc=$?)" "$([ $? = 0 ] && echo ok)"
grep -h "world fetched" "$OUT/slow/guest.log"
want "left, nothing changed" "left, nothing changed" "$OUT/slow/guest.log"
kill $HP 2>/dev/null; wait 2>/dev/null

echo "== the guest is killed in the session; the next start merges"
fresh killed
host_up killed 47713
"$BOT" 127.0.0.1:47713 -c SESS -n Link -v "$OUT/killed/guest" "$OUT/killed/out" -e 11 -t 60 >"$OUT/killed/guest.log" 2>&1 &
GP=$!
for i in $(seq 200); do grep -q "session [0-9]* -> " "$OUT/killed/guest.log" && break; sleep 0.1; done
sleep 0.5
kill -9 $GP 2>/dev/null; wait $GP 2>/dev/null
G1=$(sum "$OUT/killed/guest")
[ "$G1" = "$G0" ] && check "killed: the own save as it was" ok || check "killed: the own save as it was" no
[ -e "$OUT/killed/out/session/coop/session.txt" ] && check "killed: the session is pending" ok || check "killed: the session is pending" no
"$BOT" -H 47714 -v "$OUT/killed/guest" "$OUT/killed/out" -K >"$OUT/killed/next.log" 2>&1
want "next start: merged and said" 'kept after a kill (host "Zelda")' "$OUT/killed/next.log"
A=$(grep -o "own save [0-9]* rupees" "$OUT/killed/guest.log" | grep -o "[0-9]*") B=$(grep -o "own save: [0-9]* rupees" "$OUT/killed/next.log" | grep -o "[0-9]*")
[ -n "$A" ] && [ "$B" = $((A + 11)) ] && check "what the Link earned is home ($A -> $B rupees)" ok || check "what the Link earned is home ($A -> $B)" no
"$BOT" -H 47714 -v "$OUT/killed/guest" "$OUT/killed/out" -K >"$OUT/killed/next2.log" 2>&1
grep -q "session: kept\|session: NOT" "$OUT/killed/next2.log" && check "the start after that: nothing pending" no || check "the start after that: nothing pending" ok
kill $HP 2>/dev/null; wait 2>/dev/null

echo "== a session that cannot be merged stays, and the game does not start on it"
fresh stuck
host_up stuck 47715
"$BOT" 127.0.0.1:47715 -c SESS -n Link -v "$OUT/stuck/guest" "$OUT/stuck/out" -e 5 -t 60 >"$OUT/stuck/guest.log" 2>&1 &
GP=$!
for i in $(seq 200); do grep -q "session [0-9]* -> " "$OUT/stuck/guest.log" && break; sleep 0.1; done
kill -9 $GP 2>/dev/null; wait $GP 2>/dev/null
mv "$OUT/stuck/out/session/save_0" "$OUT/stuck/out/session/save_0.away"
"$BOT" -H 47716 -v "$OUT/stuck/guest" "$OUT/stuck/out" -K >"$OUT/stuck/next.log" 2>&1
check "exit code 4 (rc=$?)" "$([ $? = 4 ] && echo ok)"
want "said" "session: NOT merged" "$OUT/stuck/next.log"
[ "$(sum "$OUT/stuck/guest")" = "$G0" ] && [ -e "$OUT/stuck/out/session/coop/session.txt" ] && check "nothing lost" ok || check "nothing lost" no
mv "$OUT/stuck/out/session/save_0.away" "$OUT/stuck/out/session/save_0"
"$BOT" -H 47716 -v "$OUT/stuck/guest" "$OUT/stuck/out" -K >"$OUT/stuck/next2.log" 2>&1
want "repaired: merged at the next start" "kept after a kill" "$OUT/stuck/next2.log"
kill $HP 2>/dev/null; wait 2>/dev/null

echo "== the host goes away in the session: said, kept, left"
fresh gone
host_up gone 47717
"$BOT" 127.0.0.1:47717 -c SESS -n Link -v "$OUT/gone/guest" "$OUT/gone/out" -e 2 -L 45 -t 90 >"$OUT/gone/guest.log" 2>&1 &
GP=$!
for i in $(seq 200); do grep -q "rejoined the host" "$OUT/gone/guest.log" && break; sleep 0.1; done
kill -9 $HP 2>/dev/null
wait $GP; rc=$?
[ $rc = 0 ] && check "left without the host" ok || check "left without the host (rc=$rc)" no
want "the loss is told" "session: host lost" "$OUT/gone/guest.log"
want "merged" "session: left (host" "$OUT/gone/guest.log"

echo "== refusals"
fresh refuse
rm -rf "$OUT/refuse/host"/[0-7]
host_up refuse 47718
"$BOT" 127.0.0.1:47718 -c SESS -n Link -v "$OUT/refuse/guest" "$OUT/refuse/out" -t 40 >"$OUT/refuse/guest.log" 2>&1
want "a host with no save: told" "off, error 4" "$OUT/refuse/guest.log"
kill $HP 2>/dev/null; wait 2>/dev/null
fresh nosave
rm -rf "$OUT/nosave/guest"/[0-7]
host_up nosave 47719
"$BOT" 127.0.0.1:47719 -c SESS -n Link -v "$OUT/nosave/guest" "$OUT/nosave/out" -t 40 >"$OUT/nosave/guest.log" 2>&1
want "a guest with no save: told" "off, error 8" "$OUT/nosave/guest.log"
kill $HP 2>/dev/null; wait 2>/dev/null

grep -l "ERROR: AddressSanitizer\|runtime error\|LeakSanitizer" "$OUT"/*/*.log && check "sanitizers clean" no || check "sanitizers clean" ok
[ "$(sum "$HOST_SAVE")" = "$H0" ] && [ "$(sum "$GUEST_SAVE")" = "$G0" ] && check "the original saves untouched" ok || check "the original saves untouched" no
exit $fail
