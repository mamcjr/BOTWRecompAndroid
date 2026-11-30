#!/bin/bash
# End-to-end tests of co-op over the internet with network namespaces (needs root: Linux / WSL, ip, nft, python3, clang):
#   wsl -d Ubuntu-26.04 -u root -e bash -lc 'bash /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_net_nat.sh'
#   bash tools/test_coop_net_nat.sh [case ...]     cases: loopback6 interop broadcast mtu frag nat_easy nat_noreply nat_sym v6fw session
#
#   h (host phone) -- rh (router: NAT + firewall) -- core ("the internet", two STUN servers) -- rg -- g (guest phone)
# The NATs are nftables masquerade (the source port kept when it can be: one mapping for every destination, as home NATs
# do) with a stateful firewall that drops unsolicited packets (the filtering of a port-restricted cone NAT: only who
# the phone sent to can answer). "random" makes the mapping depend on the destination (a symmetric NAT).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
export BIN=${BIN:-/tmp/coop_bot_bin}
sh "$HERE/coop_bot.sh" -D -t 0.1 >/dev/null 2>&1   # (build once)
BOT=$BIN
STUN="python3 $HERE/stun_test_server.py"
W=/tmp/coop_nat_test
mkdir -p $W
PIDS=""
fail=0
declare -a RESULTS
check() { if [ "$2" = ok ]; then echo "PASS $1"; RESULTS+=("PASS $1"); else echo "FAIL $1"; RESULTS+=("FAIL $1"); fail=1; fi; }
bg() { "$@" & PIDS="$PIDS $!"; }
stop_all() { for p in $PIDS; do kill $p 2>/dev/null; done; wait 2>/dev/null; PIDS=""; }
teardown() { stop_all; for n in h rh core rg g a b; do ip netns del cn_$n 2>/dev/null; done; }
trap teardown EXIT
teardown

mkns() { for n in "$@"; do ip netns add cn_$n; ip -n cn_$n link set lo up; done; }
# link NS_A DEV_A ADDR_A NS_B DEV_B ADDR_B  (veth; addresses with /prefix; v6 ones without DAD)
link() {
    ip -n cn_$1 link add $2 type veth peer name $5 netns cn_$4
    for side in "$1 $2 $3" "$4 $5 $6"; do set -- $side; ip -n cn_$1 addr add $3 dev $2 $(case $3 in *:*) echo nodad;; esac); ip -n cn_$1 link set $2 up; done
}
# routers: forwarding, the stateful firewall, the NAT (mode: easy | random | none)
router() {  # NS INSIDE_DEV OUTSIDE_DEV MODE family
    ip netns exec cn_$1 sysctl -qw net.ipv4.ip_forward=1 net.ipv6.conf.all.forwarding=1
    local rand=""; [ "$4" = random ] && rand=" random"
    ip netns exec cn_$1 nft -f - <<EOF
table inet fw {
    chain pre {
        type filter hook prerouting priority -150;
        iifname "$3" ct state new drop
    }
}
EOF
    if [ "$4" != none ]; then
        ip netns exec cn_$1 nft -f - <<EOF
table ip nat {
    chain post {
        type nat hook postrouting priority 100;
        oifname "$3" masquerade$rand
    }
}
EOF
    fi
}
# wait_for FILE PATTERN SECONDS -> 0 when the pattern shows up
wait_for() { local i=0; while [ $i -lt $(($3 * 10)) ]; do grep -q "$2" "$1" 2>/dev/null && return 0; sleep 0.1; i=$((i + 1)); done; return 1; }

# ---------------------------------------------------------------- 1. IPv6 on the loopback (a true IPv6 peer: the address book)
case_loopback6() {
    echo "== loopback6: a guest at [::1] reaches a dual-stack host (true IPv6 peer through the address book)"
    SAVAGEWIND_COOP_BEACON_TO= $BOT -H 47100 -c LOOPCODE -n Host -t 14 >$W/l6_host.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    $BOT "[::1]:47100" -c LOOPCODE -n Guest -t 10 >$W/l6_guest.log 2>&1
    grep -q "we are player 1" $W/l6_guest.log && grep -q "joined from \[::1\]:" $W/l6_host.log && check "IPv6 loopback: guest joins through [::1]" ok || check "IPv6 loopback: guest joins through [::1]" no
    grep -q "(IPv6 + IPv4)" $W/l6_host.log && check "the game socket is dual stack" ok || check "the game socket is dual stack" no
    local n=$(grep -o "received [0-9]*" $W/l6_guest.log | tail -1 | cut -d' ' -f2)
    [ "${n:-0}" -gt 50 ] && check "IPv6 loopback: the guest receives the host's state ($n)" ok || check "IPv6 loopback: the guest receives the host's state ($n)" no
    # the same host, a v4 guest too, both at once
    $BOT 127.0.0.1:47100 -c LOOPCODE -n Guest4 -t 6 >$W/l6_guest4.log 2>&1
    grep -q "we are player 2" $W/l6_guest4.log && check "IPv4 guest of the same dual-stack host" ok || check "IPv4 guest of the same dual-stack host" no
    stop_all
    # the AF_INET fallback (SAVAGEWIND_COOP_V4ONLY=1, also what a loopback / one-interface room uses): as before IPv6
    SAVAGEWIND_COOP_V4ONLY=1 $BOT -H 47102 -c LOOPCODE -n Host -t 9 >$W/l6_host3.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    $BOT 127.0.0.1:47102 -c LOOPCODE -n Guest -t 5 >$W/l6_guest3.log 2>&1
    grep -q "we are player 1" $W/l6_guest3.log && ! grep -q "IPv6 + IPv4" $W/l6_host3.log && check "IPv4-only socket (SAVAGEWIND_COOP_V4ONLY=1) still works" ok || check "IPv4-only socket still works" no
    SAVAGEWIND_COOP_V4ONLY=1 $BOT "[::1]:47102" -c LOOPCODE -n Guest -t 3 >$W/l6_guest3b.log 2>&1
    grep -q "did not start" $W/l6_guest3b.log && check "an IPv6 address on an IPv4-only socket is refused, not guessed" ok || check "an IPv6 address on an IPv4-only socket is refused" no
    stop_all
    # a name that resolves to IPv6 only, and a literal without brackets
    SAVAGEWIND_COOP_BEACON_TO= $BOT -H 47101 -c LOOPCODE -n Host -t 9 >$W/l6_host2.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    $BOT "::1" -c LOOPCODE -n Guest -t 5 >$W/l6_guest2.log 2>&1   # (no port: 47000: nobody there, so only the parse is checked)
    grep -q "UDP port" $W/l6_guest2.log && check "bare IPv6 literal accepted as an address" ok || check "bare IPv6 literal accepted as an address" no
    stop_all
}

# ---------------------------------------------------------------- 2. interop: plain peers, old peers
case_interop() {
    echo "== interop: packed and plain peers on the loopback"
    wire() { grep "wire:" "$1" | tail -1; }
    # a plain host (the old form only) with a packed guest: the guest adopts plain
    SAVAGEWIND_COOP_PLAIN=1 $BOT -H 47110 -c IOP -n Host -t 12 >$W/io_host.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    $BOT 127.0.0.1:47110 -c IOP -n Guest -t 8 >$W/io_guest.log 2>&1
    grep -q "we are player 1" $W/io_guest.log && check "packed guest joins a plain host" ok || check "packed guest joins a plain host" no
    stop_all
    # a packed host, a plain guest: the host answers it plain
    $BOT -H 47111 -c IOP -n Host -t 12 >$W/io_host2.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    SAVAGEWIND_COOP_PLAIN=1 $BOT 127.0.0.1:47111 -c IOP -n Guest -t 8 >$W/io_guest2.log 2>&1
    grep -q "we are player 1" $W/io_guest2.log && check "plain guest joins a packed host" ok || check "plain guest joins a packed host" no
    local hostwire=$(wire $W/io_host2.log)
    echo "   host (answering a plain guest): $hostwire"
    stop_all
    # an old host that drops packed frames and sends plain: the guest, never answered, tries plain after 4 s
    SAVAGEWIND_COOP_PLAIN=1 SAVAGEWIND_COOP_DROP_PACKED=1 $BOT -H 47112 -c IOP -n Host -t 20 >$W/io_host3.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    $BOT 127.0.0.1:47112 -c IOP -n Guest -t 14 >$W/io_guest3.log 2>&1
    grep -q "we are player 1" $W/io_guest3.log && check "guest of an old host that cannot unpack falls back to plain" ok || check "guest of an old host that cannot unpack falls back to plain" no
    stop_all
    # both packed: real traffic sizes
    $BOT -H 47113 -c IOP -n Host -t 14 >$W/io_host4.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    $BOT 127.0.0.1:47113 -c IOP -n Guest -t 10 >$W/io_guest4.log 2>&1
    echo "   packed host:  $(wire $W/io_host4.log)"
    echo "   packed guest: $(wire $W/io_guest4.log)"
    echo "   plain guest:  $(wire $W/io_guest2.log)"
    stop_all
}

# ---------------------------------------------------------------- 3. the LAN beacon through the dual-stack socket
case_broadcast() {
    echo "== broadcast: the room beacon reaches 255.255.255.255 from the dual-stack socket"
    mkns a b
    link a e0 10.7.0.1/24 b e0 10.7.0.2/24
    ip -n cn_a route add 255.255.255.255 dev e0   # (a phone has a default route; a bare namespace needs this for the limited broadcast)
    ip netns exec cn_a $BOT -H 47120 -c BCAST -n Host -r "Dual stack room" -t 12 >$W/bc_host.log 2>&1 & PIDS="$PIDS $!"
    sleep 2
    ip netns exec cn_b $BOT -D -t 5 >$W/bc_disc.log 2>&1
    grep -q 'room "Dual stack room" at 10.7.0.1:47120, 1/4 players, code needed, same build' $W/bc_disc.log && check "beacon to 255.255.255.255 heard on the LAN" ok || check "beacon to 255.255.255.255 heard on the LAN" no
    ip netns exec cn_b $BOT 10.7.0.1:47120 -c BCAST -n Guest -t 5 >$W/bc_guest.log 2>&1
    grep -q "we are player 1" $W/bc_guest.log && check "guest joins the room it discovered" ok || check "guest joins the room it discovered" no
    stop_all; teardown
}

# ---------------------------------------------------------------- 4. a path of 1280 bytes that drops IP fragments
case_mtu() {
    echo "== mtu: MTU 1280 and fragments dropped: plain 1472-byte datagrams die, packed ones pass"
    mkns a b
    link a e0 10.8.0.1/24 b e0 10.8.0.2/24
    ip -n cn_a link set e0 mtu 1280; ip -n cn_b link set e0 mtu 1280
    for n in a b; do ip netns exec cn_$n nft -f - <<EOF
table ip fragdrop {
    chain pre {
        type filter hook prerouting priority -450;
        ip frag-off & 0x3fff != 0 counter drop
    }
}
EOF
    done
    # plain (as before packing): the state packet is 1472 bytes
    SAVAGEWIND_COOP_PLAIN=1 ip netns exec cn_a $BOT -H 47130 -c MTU -n Host -t 14 >$W/mtu_host_plain.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    SAVAGEWIND_COOP_PLAIN=1 ip netns exec cn_b $BOT 10.8.0.1:47130 -c MTU -n Guest -t 9 >$W/mtu_guest_plain.log 2>&1
    local dropped=$(ip netns exec cn_a nft list ruleset | grep -o "packets [0-9]*" | head -1 | cut -d' ' -f2)
    grep -q "we are player 1" $W/mtu_guest_plain.log && check "plain datagrams over MTU 1280 (expected to fail)" no || check "plain datagrams over MTU 1280 do not get through (fragments dropped: ${dropped:-0})" ok
    stop_all
    ip netns exec cn_a nft flush ruleset; ip netns exec cn_b nft flush ruleset
    for n in a b; do ip netns exec cn_$n nft -f - <<EOF
table ip fragdrop {
    chain pre {
        type filter hook prerouting priority -450;
        ip frag-off & 0x3fff != 0 counter drop
    }
}
EOF
    done
    ip netns exec cn_a $BOT -H 47131 -c MTU -n Host -t 16 >$W/mtu_host.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    ip netns exec cn_b $BOT 10.8.0.1:47131 -c MTU -n Guest -t 11 >$W/mtu_guest.log 2>&1
    local fragsA=$(ip netns exec cn_a nft list ruleset | grep -o "packets [0-9]*" | head -1 | cut -d' ' -f2)
    local fragsB=$(ip netns exec cn_b nft list ruleset | grep -o "packets [0-9]*" | head -1 | cut -d' ' -f2)
    grep -q "we are player 1" $W/mtu_guest.log && check "packed datagrams over MTU 1280 + dropped fragments: guest joins" ok || check "packed datagrams over MTU 1280 + dropped fragments: guest joins" no
    local n=$(grep -o "received [0-9]*" $W/mtu_guest.log | tail -1 | cut -d' ' -f2)
    [ "${n:-0}" -gt 50 ] && check "packed over MTU 1280: state keeps flowing ($n received), fragments seen: host side ${fragsA:-0}, guest side ${fragsB:-0}" ok || check "packed over MTU 1280: state keeps flowing ($n received)" no
    [ "${fragsA:-0}" = 0 ] && [ "${fragsB:-0}" = 0 ] && check "no IP fragment was ever sent" ok || check "no IP fragment was ever sent" no
    stop_all; teardown
}

# ---------------------------------------------------------------- 4b. fragments on real sockets, with frames lost
case_frag() {
    echo "== frag: frames of 24 bytes (every datagram in 3 or more fragments), 3% of the frames lost on the path"
    mkns a b
    link a e0 10.9.0.1/24 b e0 10.9.0.2/24
    ip netns exec cn_b nft -f - <<EOF
table ip lossy {
    chain pre {
        type filter hook prerouting priority -450;
        numgen random mod 100 < 3 counter drop
    }
}
EOF
    SAVAGEWIND_COOP_WIRE_FRAG=24 ip netns exec cn_a $BOT -H 47140 -c FRAG -n Host -t 16 >$W/fr_host.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    SAVAGEWIND_COOP_WIRE_FRAG=24 ip netns exec cn_b $BOT 10.9.0.1:47140 -c FRAG -n Guest -t 11 >$W/fr_guest.log 2>&1
    grep -q "we are player 1" $W/fr_guest.log && check "fragmented datagrams (24-byte frames, 3% frame loss): guest joins" ok || check "fragmented datagrams: guest joins" no
    local n=$(grep -o "received [0-9]*" $W/fr_guest.log | tail -1 | cut -d' ' -f2)
    [ "${n:-0}" -gt 60 ] && check "fragmented datagrams: the state keeps flowing ($n received, lost fragments cost only their datagram)" ok || check "fragmented datagrams: the state keeps flowing ($n)" no
    echo "   guest: $(grep 'wire:' $W/fr_guest.log | tail -1)"
    stop_all; teardown
}

# ---------------------------------------------------------------- 5. two phones behind two NATs
nat_topology() {  # MODE_H MODE_G
    mkns h rh core rg g
    link h eth0 192.168.1.2/24 rh in 192.168.1.1/24
    link rh out 198.51.100.2/24 core toh 198.51.100.1/24
    link rg out 203.0.113.2/24 core tog 203.0.113.1/24
    link g eth0 192.168.2.2/24 rg in 192.168.2.1/24
    ip -n cn_h route add default via 192.168.1.1; ip -n cn_g route add default via 192.168.2.1
    ip -n cn_rh route add default via 198.51.100.1; ip -n cn_rg route add default via 203.0.113.1
    ip netns exec cn_core sysctl -qw net.ipv4.ip_forward=1
    ip -n cn_core addr add 192.0.2.10/32 dev lo; ip -n cn_core addr add 192.0.2.20/32 dev lo
    router rh in out $1; router rg in out $2
}
STUNARGS="-S 192.0.2.10:3478 -S2 192.0.2.20:3478"
# run_pair HOSTNS GUESTNS use_reply expect  (invite and reply through files)
run_pair() {
    local name=$1 hns=$2 gns=$3 use_reply=$4 stunargs=$5
    rm -f $W/reply.txt $W/host.log $W/guest.log; : > $W/reply.txt
    ip netns exec cn_$hns $BOT -H 47000 -c "ROOM$$" -n Host $stunargs -R $W/reply.txt ${HOST_X:-} -t 50 >$W/host.log 2>&1 & PIDS="$PIDS $!"
    wait_for $W/host.log "invite BOTW-" 15 || { check "$name: the host made an invite code" no; return 1; }
    local code=$(grep -o "invite BOTW-[A-Z2-7-]*" $W/host.log | tail -1 | cut -d' ' -f2)
    ip netns exec cn_$gns $BOT -I "$code" -n Guest $stunargs ${GUEST_X:-} -t 45 >$W/guest.log 2>&1 & PIDS="$PIDS $!"
    wait_for $W/guest.log "reply BOTW-" 15 || { echo "   (the guest made no reply code)"; }
    if [ "$use_reply" = yes ]; then
        local reply=$(grep -o "reply BOTW-[A-Z2-7-]*" $W/guest.log | tail -1 | cut -d' ' -f2)
        echo "$reply" > $W/reply.txt
    fi
    wait_for $W/guest.log "we are player 1" 25 && sleep 11   # (the bots report every 5 s)
    return 0
}
connected() { grep -q "we are player 1" $W/guest.log && grep -q "player 1 joined from" $W/host.log; }
bots_see_each_other() {
    local g=$(grep -o "received [0-9]*" $W/guest.log | tail -1 | cut -d' ' -f2)
    local h=$(grep -o "received [0-9]*" $W/host.log | tail -1 | cut -d' ' -f2)
    [ "${g:-0}" -gt 20 ] && [ "${h:-0}" -gt 20 ]
}
case_nat_easy() {
    echo "== nat_easy: both behind a cone NAT (one mapping per socket), invite + reply code"
    nat_topology easy easy
    ip netns exec cn_core $STUN 192.0.2.10:3478 192.0.2.20:3478 >$W/stun.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    run_pair nat_easy h g yes "$STUNARGS"
    grep -q "STUN ready, public 198.51.100.2:47000" $W/host.log && check "nat_easy: the host's public address seen by STUN is the NAT's, port kept" ok || check "nat_easy: the host's public address seen by STUN" no
    grep -q "NAT ok" $W/host.log && check "nat_easy: two STUN servers saw the same port: easy NAT" ok || check "nat_easy: NAT type detection says easy" no
    connected && check "nat_easy: guest behind NAT 2 joins the host behind NAT 1 (invite + reply)" ok || check "nat_easy: guest joins (invite + reply)" no
    bots_see_each_other && check "nat_easy: both bots receive the other's state" ok || check "nat_easy: both bots receive the other's state" no
    grep "the host answered through" $W/guest.log | head -1 | sed 's/^/   /'
    grep "reply code" $W/host.log | head -1 | sed 's/^/   /'
    stop_all; teardown
}
case_nat_noreply() {
    echo "== nat_noreply: the same without the guest's reply code (both NATs closed): it must not connect"
    nat_topology easy easy
    ip netns exec cn_core $STUN 192.0.2.10:3478 192.0.2.20:3478 >$W/stun.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    run_pair nat_noreply h g no "$STUNARGS"
    sleep 8
    connected && check "nat_noreply: connected without a reply code (unexpected: a NAT without filtering?)" no || check "nat_noreply: no connection without the reply code (both NATs filter), as expected" ok
    grep -c "no answer from the host" $W/guest.log >/dev/null && grep "probing" $W/guest.log | tail -1 | sed 's/^/   /'
    # now the reply code arrives late: the host punches for 30 s, the guest keeps probing slowly
    local reply=$(grep -o "reply BOTW-[A-Z2-7-]*" $W/guest.log | tail -1 | cut -d' ' -f2)
    echo "$reply" > $W/reply.txt
    wait_for $W/guest.log "we are player 1" 25
    connected && check "nat_noreply: a late reply code still connects (the guest probes on, slowly)" ok || check "nat_noreply: a late reply code still connects" no
    stop_all; teardown
}
case_nat_sym() {
    echo "== nat_sym: both behind symmetric NATs (masquerade random): direct connection fails, and says why"
    nat_topology random random
    ip netns exec cn_core $STUN 192.0.2.10:3478 192.0.2.20:3478 >$W/stun.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    run_pair nat_sym h g yes "$STUNARGS"
    sleep 10
    grep -q "NAT hard (symmetric)" $W/host.log && check "nat_sym: the host detects a hard (symmetric) NAT" ok || check "nat_sym: the host detects a hard NAT" no
    grep -q "NAT hard (symmetric)" $W/guest.log && check "nat_sym: the guest detects a hard (symmetric) NAT" ok || check "nat_sym: the guest detects a hard NAT" no
    connected && check "nat_sym: connected through two symmetric NATs (unexpected)" no || check "nat_sym: no direct connection through two symmetric NATs, as expected" ok
    stop_all; teardown
}

# ---------------------------------------------------------------- 6. IPv6 only, stateful firewalls on both sides
case_v6fw() {
    echo "== v6fw: IPv6 only (no IPv4 anywhere), mobile-style stateful firewalls: the invite carries only IPv6"
    mkns h rh core rg g
    link h eth0 2001:db8:1::2/64 rh in 2001:db8:1::1/64
    link rh out 2001:db8:a::2/64 core toh 2001:db8:a::1/64
    link rg out 2001:db8:b::2/64 core tog 2001:db8:b::1/64
    link g eth0 2001:db8:2::2/64 rg in 2001:db8:2::1/64
    ip -n cn_h -6 route add default via 2001:db8:1::1; ip -n cn_g -6 route add default via 2001:db8:2::1
    ip -n cn_rh -6 route add default via 2001:db8:a::1; ip -n cn_rg -6 route add default via 2001:db8:b::1
    ip -n cn_core -6 route add 2001:db8:1::/64 via 2001:db8:a::2; ip -n cn_core -6 route add 2001:db8:2::/64 via 2001:db8:b::2
    ip netns exec cn_core sysctl -qw net.ipv6.conf.all.forwarding=1
    ip -n cn_core addr add 2001:db8:9::10/128 dev lo nodad; ip -n cn_core addr add 2001:db8:9::20/128 dev lo nodad
    router rh in out none; router rg in out none
    ip netns exec cn_core $STUN "[2001:db8:9::10]:3478" "[2001:db8:9::20]:3478" >$W/stun.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    run_pair v6fw h g yes "-S [2001:db8:9::10]:3478 -S2 [2001:db8:9::20]:3478"
    local inv=$(grep -o "invite BOTW-[A-Z2-7-]*" $W/host.log | tail -1 | cut -d' ' -f2)
    grep -q "public ?" $W/host.log && check "v6fw: no IPv4 address anywhere (as intended)" ok || check "v6fw: no IPv4 address anywhere" no
    connected && check "v6fw: guest joins the host over IPv6 through two stateful firewalls (invite + reply)" ok || check "v6fw: guest joins over IPv6 (invite + reply)" no
    bots_see_each_other && check "v6fw: both bots receive the other's state" ok || check "v6fw: both bots receive the other's state" no
    grep "the host answered through" $W/guest.log | head -1 | sed 's/^/   /'
    grep "joined from" $W/host.log | head -1 | sed 's/^/   /'
    stop_all; teardown
}

# ---------------------------------------------------------------- 7. the host's world through both NATs (coop_session.c)
case_session() {
    echo "== session: a guest behind a NAT enters the host's world, and rejoins through the same hole after its reboot"
    local repo=$HERE/..
    export COOP_ROMFS=${ROMFS:-$repo/Dump/01007EF00011E000_v182/romfs} COOP_TABLE=$W/table.bin
    rm -rf $W/ses; mkdir -p $W/ses/out
    cp -r "${HOST_SAVE:-$repo/build/issue333-reporter-save}" $W/ses/host; cp -r "${GUEST_SAVE:-$repo/backup-saves-2026-11-01/v190-save_0}" $W/ses/guest
    nat_topology easy easy
    ip netns exec cn_core $STUN 192.0.2.10:3478 192.0.2.20:3478 >$W/stun.log 2>&1 & PIDS="$PIDS $!"
    sleep 1
    HOST_X="-V $W/ses/host" GUEST_X="-v $W/ses/guest $W/ses/out -e 5 -L 14"
    run_pair session h g yes "$STUNARGS"
    wait_for $W/guest.log "session: left" 30
    grep -h "world fetched" $W/guest.log | sed 's/^/   /'
    grep -q "session: entered" $W/guest.log && check "session: the world came through both NATs" ok || check "session: the world came through both NATs" no
    grep -h "rejoined the host" $W/guest.log | sed 's/^/   /'
    grep -q "rejoined the host" $W/guest.log && grep -q "new session (player 1)" $W/host.log && check "session: rejoined through the same hole" ok || check "session: rejoined through the same hole" no
    grep -q "session: left (host" $W/guest.log && check "session: left and merged" ok || check "session: left and merged" no
    HOST_X= GUEST_X=
    stop_all; teardown
}

CASES=${*:-"loopback6 interop broadcast mtu frag nat_easy nat_noreply nat_sym v6fw session"}
for c in $CASES; do
    stop_all
    case_$c
done
echo
echo "---- summary"
printf '%s\n' "${RESULTS[@]}"
exit $fail
