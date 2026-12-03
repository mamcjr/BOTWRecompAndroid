#!/bin/sh
# A host removes one guest without dropping the other, then allows a new session to join.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
pids=
cleanup() {
    for pid in $pids; do kill "$pid" 2>/dev/null || :; done
    wait || :
    if [ "$ok" = 1 ]; then rm -r "$tmp"; else echo "Logs: $tmp"; fi
}
ok=0
trap cleanup EXIT
export BIN="$tmp/bot"
export BOT_CFLAGS="${BOT_CFLAGS:--fsanitize=address,undefined -fno-sanitize-recover=all}"
sh "$here/coop_bot.sh" -D -t 0.1 >/dev/null || test -x "$BIN"
port=47639
code=KICKTEST
wait_text() {
    tries=0
    until grep -q "$1" "$2"; do
        tries=$((tries + 1))
        [ "$tries" -lt 40 ] || { echo "Timed out waiting for $1 in $2"; return 1; }
        sleep .1
    done
}
COOP_BOT_REMOVE_FIRST=4 "$BIN" -H "$port" -c "$code" -n Host -t 13 >"$tmp/host" 2>&1 &
host=$!; pids="$host"
"$BIN" "127.0.0.1:$port" -c "$code" -n Removed -t 7 >"$tmp/removed" 2>&1 &
removed=$!; pids="$pids $removed"
wait_text 'we are player 1' "$tmp/removed"
"$BIN" "127.0.0.1:$port" -c "$code" -n Survivor -f 0 -t 8 >"$tmp/survivor" 2>&1 &
survivor=$!; pids="$pids $survivor"
wait_text 'we are player 2' "$tmp/survivor"
rc=0; wait "$removed" || rc=$?
[ "$rc" = 5 ]
grep -q 'removed by host' "$tmp/removed"
grep -q 'the host removed player 1' "$tmp/host"
"$BIN" "127.0.0.1:$port" -c "$code" -n Rejoined -t 6 >"$tmp/rejoined" 2>&1 &
rejoined=$!; pids="$pids $rejoined"
wait "$survivor"
wait "$rejoined"
grep -q 'copying player 0: state' "$tmp/survivor"
grep -q 'we are player 1' "$tmp/rejoined"
if grep -HE 'runs co-op protocol|runtime error:|ERROR: AddressSanitizer' "$tmp/host" "$tmp/removed" "$tmp/survivor" "$tmp/rejoined"; then exit 1; fi
echo 'PASS removal of one guest, survivor stays connected and new session joins'
ok=1
