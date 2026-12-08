#!/usr/bin/env python3
"""Time a board's network bring-up after power-on (D1 item B1).

usage: boot_net_time.py <ip> <port> <out.json> [timeout_s=180]

Start it (in the background) immediately before labctl power_on, with the
board powered off. It polls every 0.1 s and records UTC times:
  t_start      when polling began
  t_ping       first ICMP echo reply (ping -c1 -W1)
  t_tcp        first accepted TCP connection to <port> (22 = sshd on Linux,
               2323 = SLM-OS telnetd shell)
  t_banner     first bytes received on that connection (the ssh version
               string, or SLM-OS's shell banner/prompt)
The power-on time is taken from the labctl power_on result (its claim
expires_at minus the 1800 s claim length) and recorded by the caller;
the analysis subtracts it, so each figure is power-on -> event, +/- about
1 s (labctl timestamp resolution and the relay's switching time).
"""
import json
import socket
import subprocess
import sys
import time
from datetime import datetime, timezone

ip, port, out = sys.argv[1], int(sys.argv[2]), sys.argv[3]
timeout = float(sys.argv[4]) if len(sys.argv) > 4 else 180


def now():
    return datetime.now(timezone.utc).isoformat(timespec='milliseconds')


rec = {'ip': ip, 'port': port, 't_start': now(), 't_ping': None, 't_tcp': None,
       't_banner': None, 'banner': None}
t0 = time.monotonic()
while time.monotonic() - t0 < timeout and not rec['t_banner']:
    if not rec['t_ping']:
        if subprocess.run(['ping', '-c1', '-W1', ip], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode == 0:
            rec['t_ping'] = now()
    try:
        s = socket.create_connection((ip, port), timeout=0.5)
        if not rec['t_tcp']:
            rec['t_tcp'] = now()
        s.settimeout(10)
        b = s.recv(256)
        if b:
            rec['t_banner'] = now()
            rec['banner'] = b[:80].decode('latin-1')
        s.close()
    except OSError:
        pass
    time.sleep(0.1)
json.dump(rec, open(out, 'w'), indent=1)
print(json.dumps(rec))
