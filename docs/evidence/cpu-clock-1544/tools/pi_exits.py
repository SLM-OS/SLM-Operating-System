#!/usr/bin/env python3
"""`slm stop` and a dropped connection in mid-prompt: is the clock back? (#1544)
Model and session 0 exist. usage: pi_exits.py <ip> <out.txt>"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p, ip, f = g['p'], sys.argv[1], open(sys.argv[2], 'w')
b = p.Shell(ip)


def rec(tag, out):
    f.write(f'=== {tag} {time.time():.2f}\n{out}\n')
    f.flush()
    print('===', tag, out[-420:], flush=True)


def start():
    a = p.Shell(ip)
    a.cmd('slm reset 0')
    a.s.sendall(p.slmos_shell.expand(f'@prompt:{p.P1}:256')[0].encode() + b'\r\n')
    time.sleep(3)
    t = b.cmd('thermal')
    rec('prompt running: thermal', t)
    if 'raised, 1 prompt' not in t or '2400.0 MHz set' not in t:
        sys.exit('no prompt is running at 2400 MHz')
    return a


a = start()
rec('slm stop', b.cmd('slm stop 0'))
time.sleep(1)
rec('1 s after slm stop: thermal', b.cmd('thermal'))
a.s.close()
a = start()
a.s.close()
rec('connection closed', '')
for w in (1, 2):
    time.sleep(w)
    rec(f'+{w} s: thermal', b.cmd('thermal'))
b.close()
