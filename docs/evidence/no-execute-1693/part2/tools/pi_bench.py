#!/usr/bin/env python3
"""Pi 5, one boot of LAST-BOOTS.md, model uploaded before. bench only, first part of pi_last.py; usage: pi_bench.py <ip> <log>
Bench prelude as in the series, then 16 requests with `thermal` before each. `poke` closes a request on the console."""
import re, sys, time
sys.path.insert(0, '<tree>/docs/evidence/d1-power/tools')
import power_run as p
ip, path = sys.argv[1:3]; L = open(path, 'a'); sh = p.Shell(ip)
def say(t): print(t, flush=True); L.write(t.replace(ip, '<board>') + '\n'); L.flush()
def cmd(c, limit=300):
    o = sh.cmd(c, limit); L.write(f'>>> {p.iso(time.time())} {c}\n{o}\n'.replace(ip, '<board>')); L.flush(); return o
def therm():
    t = cmd('thermal'); return re.search(r'temperature: ([\d.]+)', t)[1], re.search(r'Throttling:\s+(\S+)', t)[1]
time.sleep(5)
for c in ('kernel status', 'cpu', 'clocks', 'thermal'): cmd(c)
for c in ('bench context 1 1000', 'bench ipc same 1000', 'bench ipc cross 1000'):
    v = []
    for i in range(10):
        o = cmd(c)
        if 'result: ok' not in o.lower(): say(f'NOT OK {c}: {o[-200:]}')
        m = re.search(r'(?i)mean[^\d]*([\d.]+)', o); v.append(float(m[1])) if m else say(f'no mean: {o}')
    say(f'RESULT {c}: {v} mean {sum(v) / len(v):.1f}')
cmd('poke')
print('bench part done')
