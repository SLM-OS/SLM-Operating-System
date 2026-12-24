#!/usr/bin/env python3
"""Pi 5, one boot of LAST-BOOTS.md, model uploaded before. usage: pi_last.py <ip> <log>
Bench prelude as in the series, then 16 requests with `thermal` before each. `poke` closes a request on the console."""
import os; ROOT = os.path.abspath(__file__).split('/docs/evidence/')[0]
import re, sys, time
sys.path.insert(0, ROOT + '/docs/evidence/d1-power/tools')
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
if 'session=0' not in cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'): sys.exit('launch failed')
for k in range(31):                      # start condition of LAST-BOOTS.md: below 42 C, at most 5 minutes of idle
    c, thr = therm()
    if float(c) < 42: break
    time.sleep(10)
say(f'START temp={c} throttle={thr} after {k * 10} s of idle' + ('' if float(c) < 42 else ' NOT BELOW 42 C'))
for n in range(1, 17):
    cmd('slm reset 0'); c, thr = therm(); o = cmd(f'@prompt:{p.P1}:256', 600); m = p.STATS.search(o)
    if not m or m[4] != '256': sys.exit(f'request {n}: {o[-300:]}')
    cmd('poke'); open(f'{path}.text{n}', 'w').write(o.split('[slm] ttft')[0])
    say(f'REQ {n} temp={c} throttle={thr} ttft={m[1]} decode={int(m[3]) - int(m[1])}')
say('END temp=%s throttle=%s' % therm())
o = cmd('run hello'); say('hello: ' + ' '.join(o.split())[-160:])
sh.s.sendall(b'shutdown\r\n'); time.sleep(5); say('done')
