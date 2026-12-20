#!/usr/bin/env python3
"""Clock raise, restore and kill on pi-5-2 (#1544). usage: pi_probe.py <ip> <out.txt>"""
import os
import re
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p, ip, f = g['p'], sys.argv[1], open(sys.argv[2], 'w')


def rec(tag, out):
    f.write(f'=== {tag} {time.time():.2f}\n{out}\n')
    f.flush()


g['wait_shell'](ip)
time.sleep(2)
g['upload'](ip)
print('uploaded', flush=True)
a, b = p.Shell(ip), p.Shell(ip)
for c in ('kernel status', 'mboxclk', 'thermal', 'slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'):
    rec(f'idle: {c}', a.cmd(c))


def prompt(box):
    try:
        box.append(a.cmd(f'@prompt:{p.P1}:256', 60))
    except (SystemExit, OSError) as e:
        box.append(f'session A ended: {e}')


def run(tag, during):
    box = []
    th = threading.Thread(target=prompt, args=(box,), daemon=True)
    th.start()
    time.sleep(3)
    for c in during:
        rec(f'{tag}: {c}', b.cmd(c))
    return th, box


th, box = run('during', ('thermal', 'mboxclk', 'ps'))
th.join()
rec('prompt output', box[0])
for c in ('thermal', 'mboxclk'):
    rec(f'after: {c}', b.cmd(c))
a.cmd('slm reset 0')
th, box = run('stop', ('thermal', 'slm stop 0'))
th.join()
time.sleep(0.5)
rec('stopped prompt', box[0][-300:])
rec('after stop: thermal', b.cmd('thermal'))
a.cmd('slm reset 0')
th, box = run('kill', ('thermal',))
ps = b.cmd('ps')
rec('kill: ps', ps)
run_lines = [x for x in ps.splitlines() if re.search(r'shell-tcp', x)]
print('\n'.join(run_lines), flush=True)
me = os.environ.get('KILL')
tid = me or re.match(r'\s*(\d+)', run_lines[0])[1]
rec(f'kill {tid}', b.cmd(f'kill {tid}'))
for w in (0, 1, 2):
    time.sleep(w)
    rec(f'after kill +{w}: thermal', b.cmd('thermal'))
rec('after kill: mboxclk', b.cmd('mboxclk'))
rec('after kill: ps', b.cmd('ps'))
print('DONE', flush=True)
os._exit(0)
