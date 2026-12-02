#!/usr/bin/env python3
"""c2_vlan_test.py - #25 C2: 802.1Q-tagged ARP and ICMP to the DUT, from test-pc.

  c2_vlan_test.py <iface> <dut-ip> <src-ip> <vid> [count]

Runs on the lab server (root, AF_PACKET). Frames carry an 802.1Q header
built here (no VLAN device is created on the shared host): `count` ARP
requests for <dut-ip>, then, if the DUT's MAC is known from an ARP reply
(or given as DUT_MAC=aa:bb:..), `count` ICMP echo requests to it. Prints
one line: vid, frames sent, ARP replies, ICMP echo replies.

  vid 5: the DUT has no VLAN 5, so it must not reply (expect 0 / 0).
  vid 0: priority-tagged (PCP 5), the untagged network's; the DUT must
         reply (expect count / count).
"""
import os
import random
import socket
import struct
import sys
import time


def csum(b):
    if len(b) % 2:
        b += b'\0'
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    s = (s >> 16) + (s & 0xFFFF)
    s += s >> 16
    return ~s & 0xFFFF


iface, dut, src, vid = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
count = int(sys.argv[5]) if len(sys.argv) > 5 else 5
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0003))
s.bind((iface, 0))
mac = s.getsockname()[4]
tci = struct.pack('!HH', 0x8100, (5 << 13 if vid == 0 else 0) | (vid & 0x0FFF))


def tagged(dst, ethertype, payload):
    f = dst + mac + tci + struct.pack('!H', ethertype) + payload
    return f + b'\0' * max(0, 64 - len(f))


def drain_replies(seconds, ident, dut_mac):
    arp = icmp = 0
    s.settimeout(0.1)
    end = time.time() + seconds
    while time.time() < end:
        try:
            f = s.recv(2048)
        except socket.timeout:
            continue
        et = f[12:14]
        off = 14
        if et == b'\x81\x00':            # a tagged reply (not expected from the DUT)
            et = f[16:18]
            off = 18
        if et == b'\x08\x06' and f[off + 6:off + 8] == b'\x00\x02' and \
                f[off + 14:off + 18] == socket.inet_aton(dut):
            arp += 1
            dut_mac[0] = f[off + 8:off + 14]
        elif et == b'\x08\x00' and f[off + 9] == 1 and f[off + 12:off + 16] == socket.inet_aton(dut):
            ihl = (f[off] & 0x0F) * 4
            ic = f[off + ihl:off + ihl + 8]
            if len(ic) == 8 and ic[0] == 0 and struct.unpack('!H', ic[4:6])[0] == ident:
                icmp += 1
    return arp, icmp


arp_req = struct.pack('!HHBBH', 1, 0x0800, 6, 4, 1) + mac + socket.inet_aton(src) + \
    b'\0' * 6 + socket.inet_aton(dut)
dut_mac = [bytes.fromhex(os.environ['DUT_MAC'].replace(':', ''))] if 'DUT_MAC' in os.environ \
    else [None]
for _ in range(count):
    s.send(tagged(b'\xff' * 6, 0x0806, arp_req))
    time.sleep(0.1)
arp_replies, _ = drain_replies(2, -1, dut_mac)

ident = random.randint(1, 0xFFFE)
icmp_replies = 0
if dut_mac[0] is not None:
    for seq in range(count):
        icmp = struct.pack('!BBHHH', 8, 0, 0, ident, seq) + b'slmos-c2-vlan' * 4
        icmp = icmp[:2] + struct.pack('!H', csum(icmp)) + icmp[4:]
        ip = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(icmp), seq, 0, 64, 1, 0,
                         socket.inet_aton(src), socket.inet_aton(dut))
        ip = ip[:10] + struct.pack('!H', csum(ip)) + ip[12:]
        s.send(tagged(dut_mac[0], 0x0800, ip + icmp))
        time.sleep(0.1)
    _, icmp_replies = drain_replies(2, ident, dut_mac)
print('vlan_test: vid %d (pcp %d) on %s to %s: arp sent %d replies %d; icmp sent %d replies %d'
      % (vid, 5 if vid == 0 else 0, iface, dut, count, arp_replies,
         count if dut_mac[0] is not None else 0, icmp_replies))
