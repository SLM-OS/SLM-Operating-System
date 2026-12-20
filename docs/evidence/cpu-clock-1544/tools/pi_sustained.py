#!/usr/bin/env python3
"""Ten minutes of single-thread decode on pi-5-2 with the 2.4 GHz boost (#1544).

usage: pi_sustained.py <ip> <outdir> [decode seconds, default 620]

Started before power_on. Session A decodes prompts back to back; session B
reads `thermal` every 3 s: 60 s before, during the decode, and 180 s after it.
Writes thermal.jsonl (one raw reply per line, host time) and requests.jsonl."""
import importlib.util
import json
import os
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ip, d = sys.argv[1:3]
length = float(sys.argv[3]) if len(sys.argv) > 3 else 620
src = open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0]
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(src, 'pi_decode.py', 'exec'), g)
p = g['p']
os.makedirs(d, exist_ok=True)

g['wait_shell'](ip)
time.sleep(2)
g['upload'](ip)
print('uploaded', flush=True)
a, b = p.Shell(ip), p.Shell(ip)
open(f'{d}/state.txt', 'w').write('\n'.join(a.cmd(c) for c in ('kernel status', 'thermal', 'slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu')))
phase, stop = ['idle-pre'], threading.Event()


def poll():
    with open(f'{d}/thermal.jsonl', 'w') as f:
        while not stop.is_set():
            t = time.time()
            out = b.cmd('thermal', 30)
            f.write(json.dumps(dict(t=t, t_reply=time.time(), phase=phase[0], out=out)) + '\n')
            f.flush()
            stop.wait(max(0, 3 - (time.time() - t)))


th = threading.Thread(target=poll)
th.start()
time.sleep(60)
phase[0] = 'decode'
t0, n = time.time(), 0
with open(f'{d}/requests.jsonl', 'w') as f:
    while time.time() - t0 < length:
        a.cmd('slm reset 0')
        s = time.time()
        out = a.cmd(f'@prompt:{p.P1}:256', 300)
        m = p.STATS.search(out)
        if not m:
            print('NO STATS', out[-400:], flush=True)
            break
        n += 1
        f.write(json.dumps(dict(req=n, t_start=s, t_end=time.time(), prompt_ms=int(m[1]), decode_tok_s=float(m[2]),
                                total_ms=int(m[3]), tokens=int(m[4]), stop=m[5], at=round(s - t0, 1))) + '\n')
        f.flush()
phase[0] = 'idle-post'
print(f'decode phase {time.time() - t0:.0f} s, {n} requests', flush=True)
time.sleep(180)
stop.set()
th.join()
print('DONE', flush=True)
