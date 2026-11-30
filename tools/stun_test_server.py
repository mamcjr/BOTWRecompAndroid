#!/usr/bin/env python3
"""A tiny STUN server (RFC 8489 Binding only) for tests with no internet (tools/test_coop_net_nat.sh).

    stun_test_server.py ADDR:PORT [ADDR:PORT ...]      e.g.  10.9.0.1:3478  [2001:db8:9::1]:3478

Answers every Binding request with a Binding success response carrying the XOR-MAPPED-ADDRESS (the source address
and port the request arrived from), for IPv4 and IPv6, and prints one line per request. Runs until killed.
"""
import selectors
import socket
import struct
import sys

COOKIE = 0x2112A442


def parse(arg):
    host, _, port = arg.rpartition(":")
    return host.strip("[]"), int(port)


def answer(data, src):
    if len(data) < 20 or data[0] & 0xC0 or struct.unpack("!HHI", data[:8])[0] != 0x0001 or struct.unpack("!I", data[4:8])[0] != COOKIE:
        return None
    txid = data[8:20]
    ip, port = src[0], src[1]
    if ip.startswith("::ffff:"):
        ip = ip[7:]
    if ":" in ip:
        raw = socket.inet_pton(socket.AF_INET6, ip)
        key = struct.pack("!I", COOKIE) + txid
        value = struct.pack("!BBH", 0, 2, port ^ (COOKIE >> 16)) + bytes(a ^ b for a, b in zip(raw, key))
    else:
        raw = socket.inet_pton(socket.AF_INET, ip)
        value = struct.pack("!BBH", 0, 1, port ^ (COOKIE >> 16)) + bytes(a ^ b for a, b in zip(raw, struct.pack("!I", COOKIE)))
    attr = struct.pack("!HH", 0x0020, len(value)) + value
    return struct.pack("!HHI", 0x0101, len(attr), COOKIE) + txid + attr


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    sel = selectors.DefaultSelector()
    for arg in sys.argv[1:]:
        host, port = parse(arg)
        fam = socket.AF_INET6 if ":" in host else socket.AF_INET
        s = socket.socket(fam, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind((host, port))
        sel.register(s, selectors.EVENT_READ)
        print("stun_test_server: listening on %s:%d" % (host, port), flush=True)
    while True:
        for key, _ in sel.select():
            s = key.fileobj
            data, src = s.recvfrom(2048)
            resp = answer(data, src)
            if resp:
                s.sendto(resp, src)
                print("stun_test_server: %s:%d -> %s" % (s.getsockname()[0], s.getsockname()[1], src[:2]), flush=True)


if __name__ == "__main__":
    sys.exit(main())
