#!/usr/bin/env python3
"""#1543 windows, driven by D1's power_run.py (docs/evidence/d1-power/tools).

usage: run_1543.py before|after <ip> <cycle> [prompt-epoch]
       run_1543.py linux <ip> <cycle> llama ollama     (or: ollama llama)
       run_1543.py linux25 <ip> <cycle>                (idle in the 25W mode only)
Writes ../raw/windows.jsonl and ../raw/state-*.txt. Only the window lengths
(60 s) and the SLM-OS labels (slmos-before/..., slmos-after/...) differ from D1."""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RAW = os.environ.get('RAW_1543') or os.path.join(HERE, '../raw')    # override: pilots
sys.path.insert(0, os.path.join(HERE, '../../d1-power/tools'))
import power_run as pr  # noqa: E402

pr.IDLE, pr.LOAD = 60, 60


def idle(log, label):
    a = time.time()
    time.sleep(pr.IDLE)
    log.win(label, a, time.time())


pr.idle = idle    # D1's default argument is bound to 75 s
what, ip, cyc = sys.argv[1], sys.argv[2], int(sys.argv[3])
os.makedirs(RAW, exist_ok=True)
if what == 'linux':
    a, b = sys.argv[4:6]
    order = pr.ssh(ip, 'efibootmgr | grep -E "^Boot(Next|Order)"')
    if 'BootNext' in order or 'BootOrder: 0002,0001,0008,0007,000A,0009,0000,000B,000C' not in order:
        raise SystemExit(f'STOP: boot state differs: {order}')
    pr.jlinux(ip, RAW, cyc, ['25w:idle', 'maxn:idle', f'maxn:{a}', f'maxn:{b}'])
elif what == 'linux25':
    # D1's 'set 25w' only prints the mode, so check it: the mode set last survives a power cycle (LOG.md)
    q = pr.ssh(ip, 'nvpmodel -q')
    up = float(pr.ssh(ip, 'cut -d" " -f1 /proc/uptime'))
    if '25W' not in q or up > 240:
        raise SystemExit(f'STOP: not a fresh boot in the 25W mode: {q} up {up} s')
    time.sleep(max(0, 90 - pr.SETTLE))
    pr.jlinux(ip, RAW, cyc, ['25w:idle'])
elif what in ('before', 'after'):
    class Log(pr.Log):
        def __init__(self, d, os_, c):
            super().__init__(d, f'{os_}-{what}', c)

        def win(self, label, *p, **kw):
            super().win(label.replace('slmos/', f'slmos-{what}/'), *p, **kw)
    pr.Log = Log
    pr.slmos(ip, RAW, cyc, float(sys.argv[4]) if len(sys.argv) > 4 else time.time())
else:
    raise SystemExit(__doc__)
