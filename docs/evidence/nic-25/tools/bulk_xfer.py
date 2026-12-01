#!/usr/bin/env python3
"""1 GiB bulk-transfer axis for the #25 bundles (OS-neutral wire protocol).

Protocol (both OSes implement the DUT side identically):
  to-DUT   : server connects to DUT:5002, sends the file, shuts down its write
             side. DUT stores the bytes in RAM, replies one ASCII line
             "<sha256-hex> <byte-count>\\n" and closes. Time = connect..close.
  from-DUT : server listens on :5003. DUT connects (when told to, e.g. by a
             shell command) and sends the stored bytes, then closes.
             Time = accept..EOF on the server; server hashes what it got.

Server side:  bulk_xfer.py send <dut_ip> <file>      -> JSON line
              bulk_xfer.py recv [timeout_s]           -> JSON line
DUT side (Linux reference only; SLM-OS has its own implementation):
              bulk_xfer.py dut-serve                  (stores, then on SIGUSR1
                                                       or `dut-send <server>` sends)
              bulk_xfer.py dut-send <server_ip>       (sends /dev/shm copy)
"""
import hashlib
import json
import os
import socket
import sys
import time

CHUNK = 1 << 20
STORE = "/dev/shm/nic25_bulk.bin"


def send(dut, path):
    h = hashlib.sha256()
    s = socket.create_connection((dut, 5002), timeout=30)
    # No explicit SO_SNDBUF: Linux clamps the request to net.core.wmem_max
    # (212992 on a stock test-pc, so a ~416 KB buffer) and an explicit
    # value turns off send-buffer autotuning (tcp_wmem max 4 MiB). With
    # the clamped buffer the per-chunk read + sha256 left the socket empty
    # in about half the runs: 9.4-9.6 s instead of 9.13 s per GiB against
    # the same receiver (slmos/c3/tuning-log.md, iteration 5).
    t0 = time.monotonic()
    n = 0
    with open(path, "rb") as f:
        while True:
            b = f.read(CHUNK)
            if not b:
                break
            h.update(b)
            s.sendall(b)
            n += len(b)
    s.shutdown(socket.SHUT_WR)
    reply = b""
    s.settimeout(120)
    while True:
        b = s.recv(4096)
        if not b:
            break
        reply += b
    t1 = time.monotonic()
    parts = reply.decode(errors="replace").split()
    ok = len(parts) >= 2 and parts[0] == h.hexdigest() and parts[1] == str(n)
    print(json.dumps({"dir": "to_dut", "bytes": n, "seconds": round(t1 - t0, 3),
                      "mbit_s": round(n * 8 / (t1 - t0) / 1e6, 1),
                      "sha_match": ok, "dut_reply": reply.decode(errors="replace").strip()}))


def recv(timeout):
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("0.0.0.0", 5003))
    ls.listen(1)
    ls.settimeout(timeout)
    c, _ = ls.accept()
    c.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    t0 = time.monotonic()
    h = hashlib.sha256()
    n = 0
    while True:
        b = c.recv(CHUNK)
        if not b:
            break
        h.update(b)
        n += len(b)
    t1 = time.monotonic()
    print(json.dumps({"dir": "from_dut", "bytes": n, "seconds": round(t1 - t0, 3),
                      "mbit_s": round(n * 8 / (t1 - t0) / 1e6, 1), "sha256": h.hexdigest()}))


def dut_serve():
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("0.0.0.0", 5002))
    ls.listen(1)
    c, _ = ls.accept()
    h = hashlib.sha256()
    n = 0
    with open(STORE, "wb") as f:
        while True:
            b = c.recv(CHUNK)
            if not b:
                break
            h.update(b)
            f.write(b)
            n += len(b)
    c.sendall(("%s %d\n" % (h.hexdigest(), n)).encode())
    c.close()


def dut_send(server):
    s = socket.create_connection((server, 5003), timeout=30)
    with open(STORE, "rb") as f:
        while True:
            b = f.read(CHUNK)
            if not b:
                break
            s.sendall(b)
    s.close()


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "send":
        send(sys.argv[2], sys.argv[3])
    elif cmd == "recv":
        recv(float(sys.argv[2]) if len(sys.argv) > 2 else 300)
    elif cmd == "dut-serve":
        dut_serve()
    elif cmd == "dut-send":
        dut_send(sys.argv[2])
    else:
        sys.exit(__doc__)
