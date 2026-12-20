#!/usr/bin/env python3
"""Does idle power change because of inference, or with time and temperature? One cold boot of pi-5-2 (#1544).

usage: pi_idle.py <ip> <outdir> <cycle>

Started before power_on. Uploads and launches as pi_decode.py does, then
  control: 6 idle windows of 75 s with no inference since power-on,
  decode:  D1's prompt back to back for at least 70 s,
  after:   10 idle windows of 75 s.
`thermal` is read between the windows, never inside one."""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p = g['p']
ip, d, cyc = sys.argv[1:4]
os.makedirs(d, exist_ok=True)
g['wait_shell'](ip)
time.sleep(2)
g['upload'](ip)
log, sh = p.Log(d, 'idle', cyc), p.Shell(ip)
log.state('before', '\n'.join(sh.cmd(c) for c in ('kernel status', 'thermal')))
log.state('launch', sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'))
time.sleep(p.SETTLE)


def idles(tag, n):
    for i in range(1, n + 1):
        log.state(f'before {tag}-{i}', sh.cmd('thermal'))
        time.sleep(3)
        p.idle(log, f'idle/{tag}-{i}')
    log.state(f'after {tag}-{n}', sh.cmd('thermal'))


idles('idle-control', 6)
a, n = time.time(), 0
while time.time() - a < p.LOAD:
    sh.cmd('slm reset 0')
    m = p.STATS.search(sh.cmd(f'@prompt:{p.P1}:256', 600))
    if not m:
        sys.exit('no stats line')
    n += int(m[4])
log.win('idle/decode', a, time.time(), tokens=n)
log.state('just after decode', sh.cmd('thermal'))
time.sleep(p.SETTLE)
idles('idle-after', 10)
sh.close()
print('DONE', cyc, flush=True)
