#!/bin/sh
# Exercise a four-player mixed room, a PC host and both published Android dialect-103 builds.
# Optional arguments: paths to coop_bot binaries built from v0.6.0-beta and v0.6.1-beta.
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
export BIN="$tmp/coop_bot"
export BOT_CFLAGS="${BOT_CFLAGS:--fsanitize=address,undefined -fno-sanitize-recover=all}"
sh "$here/coop_bot.sh" -D -t 0.1 >/dev/null || test -x "$BIN"
bot=$BIN
code=ABCD2345

start() {
    label=$1
    executable=$2
    shift 2
    COOP_BOT_MIXED_FIXTURE=1 "$executable" "$@" -c "$code" -n "$label" -t 7 -a "$tmp/$label.rec" >"$tmp/$label.log" 2>&1 &
    pids="$pids $!"
}
finish() {
    for pid in $pids; do wait "$pid"; done
    pids=
}
expect() {
    if ! grep -Fq "$2" "$tmp/$1.log"; then echo "FAIL $1: expected $2"; exit 1; fi
}
clean_logs() {
    if grep -HE 'runs co-op protocol|runtime error:|ERROR: AddressSanitizer' "$tmp"/*.log; then exit 1; fi
}
join() {
    guest=$1
    start "$@"
    tries=0
    until grep -Eq 'we are player [1-7]' "$tmp/$guest.log"; do
        tries=$((tries + 1))
        if [ "$tries" -ge 20 ]; then echo "FAIL $guest: did not join"; exit 1; fi
        sleep 0.1
    done
}

port=47621
start PhoneHost "$bot" -H "$port"
join PhoneOne "$bot" "127.0.0.1:$port"
join PcGuest "$bot" "127.0.0.1:$port" -P
join PhoneTwo "$bot" "127.0.0.1:$port"
finish
expect PhoneHost 'visible 0xe, held 0xe, mixed 1'
expect PhoneOne 'visible 0xd, held 0xd, mixed 1'
expect PcGuest 'visible 0xb, held 0xb, mixed 1'
expect PhoneTwo 'visible 0x7, held 0x7, mixed 1'
expect PhoneOne 'event 10 (80 bytes) from player 2'
expect PhoneTwo 'event 39 (92 bytes) from player 1'
expect PcGuest 'event 10 (80 bytes) from player 1'
if grep -Eq 'event 39 .*from player 2' "$tmp/PhoneOne.log"; then exit 1; fi
echo 'PASS Android host, three phones and one PC: state, held items and event translation'

port=47622
start PcHost "$bot" -P -H "$port"
SAVAGEWIND_COOP_PC=1 join GuestOne "$bot" "127.0.0.1:$port"
SAVAGEWIND_COOP_PC=1 join GuestTwo "$bot" "127.0.0.1:$port"
finish
expect PcHost 'visible 0x6, held 0x6, mixed 1'
expect GuestOne 'visible 0x5, held 0x5, mixed 1'
expect GuestTwo 'visible 0x3, held 0x3, mixed 1'
expect GuestTwo 'event 10 (80 bytes) from player 1'
echo 'PASS PC host and two phones: multi-guest state and events'

port=47623
for old in "$@"; do
    port=$((port + 1))
    start "NewHost$port" "$bot" -H "$port"
    join "Legacy$port" "$old" "127.0.0.1:$port" -f 2
    join "LegacyPc$port" "$bot" "127.0.0.1:$port" -P
    mkdir "$tmp/save-$port" "$tmp/world-$port"
    rc=0
    "$old" "127.0.0.1:$port" -c "$code" -n "World$port" -t 5         -v "$tmp/save-$port" "$tmp/world-$port" >"$tmp/World$port.log" 2>&1 || rc=$?
    if [ "$rc" != 4 ]; then echo "FAIL legacy world request: expected refusal, got exit $rc"; exit 1; fi
    expect "World$port" 'session: off, error 5'
    finish
    expect "NewHost$port" 'event 10 (80 bytes) from player 2'
    expect "Legacy$port" 'we are player 1'
    expect "LegacyPc$port" 'we are player 2'
    expect "Legacy$port" 'copying player 2: state'
    expect "Legacy$port" 'event 10 (80 bytes) from player 2'
    port=$((port + 1))
    start "OldHost$port" "$old" -H "$port" -f 1
    join "NewPhone$port" "$bot" "127.0.0.1:$port"
    finish
    expect "OldHost$port" 'copying player 1: state'
    expect "OldHost$port" 'event 10 (80 bytes) from player 1'
    expect "NewPhone$port" 'visible 0x1'
    echo "PASS legacy Android in both roles: $old"
done
clean_logs
ok=1
