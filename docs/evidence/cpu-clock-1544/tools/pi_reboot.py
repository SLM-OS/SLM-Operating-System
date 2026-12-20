#!/usr/bin/env python3
"""Does a reset during a prompt bring the clock back? (#1544) usage: pi_reboot.py <ip> <out.txt> [verb]
Started before power_on: uploads, starts a prompt, checks that the clock is raised, resets from a
second session, waits for the next boot and reads `thermal` there."""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
g = {'__file__': f'{HERE}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{HERE}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p, ip, f = g['p'], sys.argv[1], open(sys.argv[2], 'w')
verb = sys.argv[3] if len(sys.argv) > 3 else 'reboot force'


def rec(tag, out):
    f.write(f'=== {tag} {time.time():.2f}\n{out}\n')
    f.flush()
    print('===', tag, out, flush=True)


g['wait_shell'](ip)
time.sleep(2)
g['upload'](ip)
a, b = p.Shell(ip), p.Shell(ip)
a.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu')
a.s.sendall(p.slmos_shell.expand(f'@prompt:{p.P1}:256')[0].encode() + b'\r\n')
time.sleep(3)
now = b.cmd('thermal')
rec('prompt running', now)
if 'raised, 1 prompt' not in now:
    sys.exit('FAILED: no prompt is running')
t = time.time()
b.s.sendall(verb.encode() + b'\r\n')
time.sleep(8)                    # the old boot is gone by now
g['wait_shell'](ip)
time.sleep(1)
c = p.Shell(ip)
rec(f'next boot, {time.time() - t:.0f} s after "{verb}"', c.cmd('thermal'))
rec('next boot: mboxclk', c.cmd('mboxclk'))
rec('next boot: kernel status', c.cmd('kernel status'))
print('DONE', flush=True)
os._exit(0)
