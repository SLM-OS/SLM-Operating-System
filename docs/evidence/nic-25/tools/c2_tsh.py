#!/usr/bin/env python3
"""c2_tsh.py - #25 C2: run SLM-OS shell commands over one TCP shell session (port 2323).

usage: c2_tsh.py <host> <cmd> [<cmd> ...]   (a cmd 'sleep:<s>' waits on the host)
Each command's output is printed after a '### <cmd> @<unix time>' line.
"""
import socket
import sys
import time

host = sys.argv[1]
s = socket.create_connection((host, 2323), timeout=10)
s.settimeout(0.2)


def read_until_prompt(limit):
    buf = b''
    end = time.time() + limit
    while time.time() < end:
        try:
            d = s.recv(65536)
            if not d:
                break
            buf += d
            if buf.rstrip().endswith(b'slmos>'):
                break
        except socket.timeout:
            pass
    return buf.decode('utf-8', 'replace')


read_until_prompt(3)
for cmd in sys.argv[2:]:
    if cmd.startswith('sleep:'):
        time.sleep(float(cmd[6:]))
        continue
    print('### %s @%.3f' % (cmd, time.time()), flush=True)
    s.sendall(cmd.encode() + b'\r\n')
    out = read_until_prompt(120)
    print(out.replace('\r', ''), flush=True)
s.close()
