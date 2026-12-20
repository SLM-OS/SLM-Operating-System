#!/usr/bin/env python3
"""`bench context 1 1000` three times on one boot. usage: bench_ctx.py <ip> <out.txt>"""
import os, sys, re, time
HERE = os.path.dirname(os.path.abspath(__file__))
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p, ip = g['p'], sys.argv[1]
g['wait_shell'](ip)
time.sleep(5)
sh = p.Shell(ip)
os.makedirs(os.path.dirname(sys.argv[2]), exist_ok=True)
f = open(sys.argv[2], 'w')
for c in ('kernel status', 'bench context 1 1000', 'bench context 1 1000', 'bench context 1 1000', *sys.argv[3:]):
    out = sh.cmd(c, 60)
    f.write(f'=== {c} {time.time():.2f}\n{out}\n')
    print(out if 'bench' in c else '\n'.join(x for x in out.splitlines() if 'running' in x), flush=True)
sh.close()
