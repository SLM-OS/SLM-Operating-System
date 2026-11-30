#!/usr/bin/env python3
"""On-the-wire DHCP lease time for the Linux reference (#25).

Runs ON the Linux DUT as root. Sniffs <if> with an AF_PACKET socket while
`dhclient -1 -4 <if>` runs, and reports the time from the first DHCPDISCOVER
the DUT sends to the DHCPACK it receives. This matches the SLM-OS definition
(dhcp_start() to bound, which is DISCOVER..ACK plus local processing), so the
two sides can be compared; the older dhcp_10.jsonl timed the whole dhclient
process and is kept for the record.

Usage: dhcp_wire_time.py <if> <tries>   -> JSON lines {"try","dhcp_s","addr"}
"""
import json
import socket
import struct
import subprocess
import sys
import threading
import time


def dhcp_type(frame):
    if len(frame) < 14 + 20 + 8 + 240 or frame[12:14] != b"\x08\x00":
        return None
    ihl = (frame[14] & 0x0F) * 4
    if frame[14 + 9] != 17:
        return None
    u = 14 + ihl
    sport, dport = struct.unpack("!HH", frame[u:u + 4])
    if {sport, dport} != {67, 68}:
        return None
    opts = frame[u + 8 + 240:]
    i = 0
    while i + 1 < len(opts):
        code = opts[i]
        if code == 0:
            i += 1
            continue
        if code == 255:
            break
        ln = opts[i + 1]
        if code == 53 and ln >= 1:
            return opts[i + 2]
        i += 2 + ln
    return None


def one(ifname):
    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.ntohs(0x0003))
    s.bind((ifname, 0))
    s.settimeout(0.2)
    times = {}
    stop = threading.Event()

    def sniff():
        while not stop.is_set():
            try:
                f = s.recv(2048)
            except socket.timeout:
                continue
            t = dhcp_type(f)
            if t is not None and t not in times:
                times[t] = time.monotonic()

    th = threading.Thread(target=sniff)
    th.start()
    subprocess.run(["dhclient", "-r", ifname], capture_output=True)
    subprocess.run(["ip", "addr", "flush", "dev", ifname])
    times.clear()
    subprocess.run(["timeout", "30", "dhclient", "-1", "-4", ifname], capture_output=True)
    time.sleep(0.3)
    stop.set()
    th.join()
    s.close()
    addr = subprocess.run(["ip", "-4", "-br", "addr", "show", ifname],
                          capture_output=True, text=True).stdout.split()
    if 1 in times and 5 in times:
        return round(times[5] - times[1], 6), (addr[2] if len(addr) > 2 else "")
    return None, (addr[2] if len(addr) > 2 else "")


def main():
    ifname, tries = sys.argv[1], int(sys.argv[2])
    for n in range(1, tries + 1):
        dt, addr = one(ifname)
        print(json.dumps({"try": n, "dhcp_s": dt, "addr": addr}), flush=True)
        time.sleep(2)


if __name__ == "__main__":
    main()
