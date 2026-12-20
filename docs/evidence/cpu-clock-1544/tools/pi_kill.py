#!/usr/bin/env python3
"""Kill the task running a prompt and watch the clock (#1544). Model 0 and session 0 exist.
usage: pi_kill.py <ip> <out.txt>"""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p, ip, f = g['p'], sys.argv[1], open(sys.argv[2], 'w')


def rec(tag, out):
    f.write(f'=== {tag} {time.time():.2f}\n{out}\n')
    f.flush()
    print('===', tag, out[-700:], flush=True)


b = p.Shell(ip)
rec('after the dropped connection: thermal', b.cmd('thermal'))
before = b.cmd('tasks')
a = p.Shell(ip)
a.cmd('slm reset 0')
a.s.sendall(p.slmos_shell.expand(f'@prompt:{p.P1}:256')[0].encode() + b'\r\n')
time.sleep(3)
now = b.cmd('thermal')
rec('prompt running: thermal', now)
if 'raised, 1 prompt' not in now:
    sys.exit('no prompt is running')
t = b.cmd('tasks')
rec('tasks', t)
if len(sys.argv) > 3:
    rec(f'kill {sys.argv[3]}', b.cmd(f'kill {sys.argv[3]}'))
else:
    old = set(re.findall(r'^\s*(\d+)\s', before, re.M))
    new = [x for x in re.findall(r'^\s*(\d+)\s', t, re.M) if x not in old]
    if len(new) != 1:
        sys.exit(f'cannot tell which task runs the prompt: {new}')
    rec(f'kill {new[0]}', b.cmd(f'kill {new[0]}'))
for w in (0, 1, 2):
    time.sleep(w)
    rec(f'after kill, +{w} s more: thermal', b.cmd('thermal'))
rec('next prompt', b.cmd('slm prompt 0 --max 4 "Hi"', 30))
os._exit(0)
