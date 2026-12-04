#!/usr/bin/env python3
"""Raw TCP shell check (no telnet negotiation): connect to <ip>:<port>,
wait for the prompt, send one command, print everything received until the
next prompt after the reply (or a timeout). Bytes >= 0x80 and IAC sequences
are printed as \\xNN so the transcript is exact."""
import socket, sys, time
ip, port, cmd = sys.argv[1], int(sys.argv[2]), sys.argv[3]
s = socket.create_connection((ip, port), timeout=10)
s.settimeout(0.3)
def read_until(pred, limit):
    buf, end = b"", time.time() + limit
    while time.time() < end:
        try:
            d = s.recv(65536)
            if not d:
                break
            buf += d
            if pred(buf):
                break
        except socket.timeout:
            pass
    return buf
banner = read_until(lambda b: b.rstrip().endswith(b"slmos>"), 8)
s.sendall(cmd.encode() + b"\r\n")
reply = read_until(lambda b: b.count(b"slmos>") >= 1 and b.rstrip().endswith(b"slmos>"), 90)
s.close()
def show(b):
    return "".join(chr(c) if (32 <= c < 127 or c in (10, 13, 9)) else "\\x%02x" % c for c in b)
print("=== banner (%d B) ===" % len(banner)); print(show(banner))
print("=== reply to %r (%d B) ===" % (cmd, len(reply))); print(show(reply))
