#!/bin/sh
# PC compatibility mode, end to end on loopback (Linux / WSL with clang): our net layer in PC mode (SAVAGEWIND_COOP_PC=1, a
# "phone") against `coop_bot -P` (a stand-in for a PC running Savage Wind Co-op 0.3.5: version 111, held-item rotations, the look
# nibble, the host's settings in the name packet, event 39 = revive, events 40..43, 112-byte drops, one enemy). Both ways: the PC hosts
# and the phone joins, then the phone hosts and the PC joins. A PC-mode phone ignores the revive events and keeps the drops.
#   wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_pc_lan.sh'
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
export BIN=${BIN:-/tmp/coop_bot_bin}
sh "$HERE/coop_bot.sh" -D -t 0.1 >/dev/null 2>&1   # (build once)
BOT="$BIN"
CODE=ABCD2345
fail=0
check() { if [ "$2" = ok ]; then echo "PASS $1"; else echo "FAIL $1"; fail=1; fi; }
has() { grep -q "$2" "$1" && return 0 || return 1; }
# "PC: ... <label> N" : the number N of the last PC line of a log
num() { grep "coop_bot: PC:" "$1" | tail -1 | sed -n "s/.*$2 \([0-9][0-9]*\).*/\1/p"; }
atleast1() { [ -n "$1" ] && [ "$1" -ge 1 ] 2>/dev/null; }

# ---- 1. the PC hosts (-P -H), the phone joins in PC mode (no -P: no PC quirks of its own)
PORT=47611
"$BOT" -H $PORT -P -c $CODE -n PcHost -t 16 >/tmp/pc_host.log 2>&1 &
HP=$!
sleep 2
SAVAGEWIND_COOP_PC=1 "$BOT" 127.0.0.1:$PORT -c $CODE -n Phone -a /tmp/pc_phone.rec -t 12 >/tmp/pc_phone.log 2>&1
kill $HP 2>/dev/null; wait 2>/dev/null
has /tmp/pc_phone.log "we are player 1" && check "phone joined a PC host as player 1" ok || check "phone joined a PC host as player 1" no
has /tmp/pc_phone.log "copying player 0: state" && check "phone hears the PC host's state packets (held rotation, version 129)" ok || check "phone hears the PC host's state packets" no
has /tmp/pc_phone.log "PC: pc mode 1, names: 0=PcHost" && check "phone has the PC host's name (name packet with look index, respawn, share options and pad2)" ok || check "phone has the PC host's name" no
atleast1 "$(num /tmp/pc_phone.log 'look bits')" && check "look index seen and stripped" ok || check "look bit seen and stripped" no
atleast1 "$(num /tmp/pc_phone.log 'held rotations')" && check "held-item rotation seen and converted" ok || check "held-item rotation seen and converted" no
atleast1 "$(num /tmp/pc_phone.log 'armor dyes')" && check "armor dye byte seen and cleared" ok || check "armor dye byte seen and cleared" no
atleast1 "$(num /tmp/pc_phone.log 'host settings')" && check "host's enemy life / death mode seen" ok || check "host's enemy life / death mode seen" no
atleast1 "$(num /tmp/pc_phone.log 'revive events ignored')" && check "PC revive events (39) ignored" ok || check "PC revive events (39) ignored" no
atleast1 "$(num /tmp/pc_phone.log 'drops with speed')" && check "112-byte drops accepted" ok || check "112-byte drops accepted" no
atleast1 "$(num /tmp/pc_phone.log 'new events ignored')" && check "PC events 40..43 acknowledged and ignored" ok || check "PC events 40..43 acknowledged and ignored" no
atleast1 "$(num /tmp/pc_phone.log 'remote enemies')" && check "enemy packet from the PC host arrives" ok || check "enemy packet from the PC host arrives" no
has /tmp/pc_phone.log "event 10 (80 bytes) from player 0" && check "the PC's 112-byte drop reaches the game as 80 bytes" ok || check "the PC's 112-byte drop reaches the game as 80 bytes" no
has /tmp/pc_phone.log "event 39" && check "no event 39 reaches the game" no || check "no event 39 reaches the game" ok
has /tmp/pc_host.log "PC: pc mode 1, names: 0=PcHost 1=Phone" && check "PC host has the phone's name" ok || check "PC host has the phone's name" no
[ "$(num /tmp/pc_host.log 'revive events ignored')" = 0 ] && check "the phone sends no event 39 (thrown weapons swallowed)" ok || check "the phone sends no event 39 (thrown weapons swallowed)" no

# ---- 2. the phone hosts in PC mode, the PC joins (-P)
PORT=47612
COOP_BOT_MIXED_FIXTURE=1 "$BOT" -H $PORT -c $CODE -n Phone -t 16 >/tmp/pc2_phone.log 2>&1 &
HP=$!
sleep 2
"$BOT" 127.0.0.1:$PORT -P -c $CODE -n PcGuest -a /tmp/pc2_pc.rec -t 12 >/tmp/pc2_pc.log 2>&1
kill $HP 2>/dev/null; wait 2>/dev/null
has /tmp/pc2_pc.log "we are player 1" && check "PC guest joined the phone's room as player 1" ok || check "PC guest joined the phone's room as player 1" no
has /tmp/pc2_pc.log "PC: pc mode 1, names: 0=Phone" && check "PC guest has the phone's name (pad2 = 1, 1)" ok || check "PC guest has the phone's name" no
has /tmp/pc2_phone.log "PC: pc mode 0, names: 0=Phone 1=PcGuest" && check "phone has the PC guest's name (look index stripped)" ok || check "phone has the PC guest's name" no
atleast1 "$(num /tmp/pc2_phone.log 'held rotations')" && check "phone host: held rotation of the PC guest converted" ok || check "phone host: held rotation of the PC guest converted" no
atleast1 "$(num /tmp/pc2_phone.log 'drops with speed')" && check "phone host: 112-byte drop of the PC guest accepted" ok || check "phone host: 112-byte drop of the PC guest accepted" no
atleast1 "$(num /tmp/pc2_phone.log 'new events ignored')" && check "phone host: PC events 40..43 acknowledged and ignored" ok || check "phone host: PC events 40..43 acknowledged and ignored" no
atleast1 "$(num /tmp/pc2_phone.log 'remote enemies')" && check "phone host: the PC guest's enemy packet arrives" ok || check "phone host: the PC guest's enemy packet arrives" no
[ "$(num /tmp/pc2_pc.log 'revive events ignored')" = 0 ] && check "the phone host sends no event 39" ok || check "the phone host sends no event 39" no
has /tmp/pc2_pc.log "event 10 (80 bytes)" && check "the phone's 80-byte drop arrives at the PC side (112 bytes on the wire)" ok || check "the phone's 80-byte drop arrives" no

# ---- 2b. a PC of Savage Wind Co-op 0.6.0 .. 0.6.2 (protocol 125 only, as strict as it) hosts; the phone (129 first, the others in turn) joins
PORT=47613
SAVAGEWIND_COOP_PC_QUIRKS=1 SAVAGEWIND_COOP_PC_ONLY=125 "$BOT" -H $PORT -P -c $CODE -n OldPc -t 12 >/tmp/pc125_host.log 2>&1 &
HP=$!
sleep 2
SAVAGEWIND_COOP_PC=1 "$BOT" 127.0.0.1:$PORT -c $CODE -n Phone -t 8 >/tmp/pc125_phone.log 2>&1
kill $HP 2>/dev/null; wait 2>/dev/null
has /tmp/pc125_phone.log "we are player 1" && has /tmp/pc125_phone.log "PC host 0 speaks protocol 125" && check "phone joined a 125-only PC host and answers it in 125" ok || check "phone joined a 125-only PC host" no
# ---- 2c. the phone hosts; a 125-only PC joins
PORT=47615
SAVAGEWIND_COOP_PC=1 "$BOT" -H $PORT -c $CODE -n Phone -t 12 >/tmp/pc125h_phone.log 2>&1 &
HP=$!
sleep 2
SAVAGEWIND_COOP_PC_QUIRKS=1 SAVAGEWIND_COOP_PC_ONLY=125 "$BOT" 127.0.0.1:$PORT -P -c $CODE -n OldPc -t 8 >/tmp/pc125h_pc.log 2>&1
kill $HP 2>/dev/null; wait 2>/dev/null
has /tmp/pc125h_pc.log "we are player 1" && has /tmp/pc125h_phone.log "PC player 1 speaks protocol 125" && check "a 125-only PC guest joined the phone's room" ok || check "a 125-only PC guest joined the phone's room" no

# ---- 2d. a PC of Savage Wind Co-op 0.6.9 .. 0.7.0 (protocol 128 only) hosts; the phone joins
PORT=47616
SAVAGEWIND_COOP_PC_QUIRKS=1 SAVAGEWIND_COOP_PC_ONLY=128 "$BOT" -H $PORT -P -c $CODE -n Pc128 -t 12 >/tmp/pc128_host.log 2>&1 &
HP=$!
sleep 2
SAVAGEWIND_COOP_PC=1 "$BOT" 127.0.0.1:$PORT -c $CODE -n Phone -t 8 >/tmp/pc128_phone.log 2>&1
kill $HP 2>/dev/null; wait 2>/dev/null
has /tmp/pc128_phone.log "we are player 1" && has /tmp/pc128_phone.log "PC host 0 speaks protocol 128" && check "phone joined a 128-only PC host and answers it in 128" ok || check "phone joined a 128-only PC host" no
# the runs above without PC_ONLY: the newest, 129
has /tmp/pc_phone.log "PC host 0 speaks protocol 129" && has /tmp/pc2_phone.log "PC player 1 speaks protocol 129" && check "the newest PC is answered in 129, as host and as guest" ok || check "the newest PC is answered in 129" no

# ---- 3. a room without the PC mode on the phone's side: the PC's protocol 111 is not understood (the old behaviour, unchanged)
PORT=47613
"$BOT" -H $PORT -P -c $CODE -n PcHost -t 8 >/tmp/pc3_host.log 2>&1 &
HP=$!
sleep 2
"$BOT" 127.0.0.1:$PORT -c $CODE -n Phone -t 6 >/tmp/pc3_phone.log 2>&1
kill $HP 2>/dev/null; wait 2>/dev/null
has /tmp/pc3_phone.log "we are player -1" && ! has /tmp/pc3_phone.log "we are player 1" && check "without PC mode the phone does not hear a PC (protocol 129 != 104)" ok || check "without PC mode the phone does not hear a PC" no
exit $fail
