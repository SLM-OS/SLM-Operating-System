#!/usr/bin/env python3
"""A prompt that ends with an error after its boost began: the model is unloaded under an open session (#1544).
Run last on a boot: the model is gone afterwards. usage: pi_error.py <ip> <out.txt>"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p, ip, f = g['p'], sys.argv[1], open(sys.argv[2], 'w')
a = p.Shell(ip)


def rec(c, t=30):
    out = a.cmd(c, t)
    f.write(f'=== {c} {time.time():.2f}\n{out}\n')
    f.flush()
    print('===', out[-420:], flush=True)


for c in ('thermal', 'slm unload 0', 'slm prompt 0 --max 16 "Hello"', 'thermal'):
    rec(c)
time.sleep(1)
for c in ('thermal', 'slm prompt 0 --max 16 "Hello"', 'thermal', 'mboxclk 3'):
    rec(c)
a.close()
