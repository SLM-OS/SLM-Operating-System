#!/usr/bin/env python3
"""Kill the task running a prompt, then run another prompt, N times (#1636).

usage: pi_kill_cycles.py <ip> <out.txt> <cycles>      (env NO_UPLOAD=1: model already loaded)

Uses the #1544 tools (docs/evidence/cpu-clock-1544/tools/pi_decode.py) for the
paced model upload and the telnet shell. Each cycle: a fresh telnet session
starts a 256-token prompt, a second session reads `thermal` (the clock must be
raised), finds the new task with `tasks` and `kill`s it, reads `thermal` again
(the clock must be back) and runs `slm prompt 0 --max 4 "Hi"`, which must end
with its stats line, not with "a prompt is already running". Prints one
summary line per cycle and exits 1 if any cycle failed."""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
DEC = os.path.join(HERE, '../../cpu-clock-1544/tools/pi_decode.py')
g = {'__file__': DEC, '__name__': 'pi_decode'}
exec(compile(open(DEC).read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p = g['p']
ip, out, cycles = sys.argv[1], sys.argv[2], int(sys.argv[3])
f = open(out, 'w')
CLOCK = re.compile(r'ARM clock:\s+([\d.]+) MHz set, ([\d.]+) MHz measured')


def rec(tag, text):
    f.write(f'=== {tag} {time.time():.2f}\n{text}\n')
    f.flush()


def at_1500(text):
    m = CLOCK.search(text)
    return bool(m) and float(m[1]) == 1500.0 and abs(float(m[2]) - 1500.0) < 75.0


def clock(text):
    m = CLOCK.search(text)
    return f'{m[1]}/{m[2]}' if m else '?'


g['wait_shell'](ip)
time.sleep(2)
if not os.environ.get('NO_UPLOAD'):
    t0 = time.time()
    g['upload'](ip)
    print(f'uploaded in {time.time() - t0:.0f} s', flush=True)
b = p.Shell(ip)
rec('kernel status', b.cmd('kernel status'))
rec('launch', b.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'))
rec('thermal before', b.cmd('thermal'))
failed = 0
for c in range(1, cycles + 1):
    before = b.cmd('tasks')
    a = p.Shell(ip)
    a.cmd('slm reset 0')
    a.s.sendall(p.slmos_shell.expand(f'@prompt:{p.P1}:256')[0].encode() + b'\r\n')
    time.sleep(3)
    running = b.cmd('thermal')
    rec(f'cycle {c}: prompt running: thermal', running)
    t = b.cmd('tasks')
    rec(f'cycle {c}: tasks', t)
    old = set(re.findall(r'^\s*(\d+)\s', before, re.M))
    new = [x for x in re.findall(r'^\s*(\d+)\s', t, re.M) if x not in old]
    if len(new) != 1:
        sys.exit(f'cycle {c}: cannot tell which task runs the prompt: {new}')
    k0 = time.time()
    killed = b.cmd(f'kill {new[0]}', 30)
    k1 = time.time()
    rec(f'cycle {c}: kill {new[0]} ({k1 - k0:.2f} s)', killed)
    after = b.cmd('thermal')
    rec(f'cycle {c}: after kill: thermal', after)
    time.sleep(1)
    after1 = b.cmd('thermal')
    rec(f'cycle {c}: after kill +1 s: thermal', after1)
    nxt = b.cmd('slm prompt 0 --max 4 "Hi"', 60)
    rec(f'cycle {c}: next prompt', nxt)
    end = b.cmd('thermal')
    rec(f'cycle {c}: after next prompt: thermal', end)
    a.close()
    ok = ('Task terminated' in killed and 'already running' not in nxt and p.STATS.search(nxt)
          and at_1500(after1) and at_1500(end))
    failed += not ok
    print(f'cycle {c}: {"PASS" if ok else "FAIL"} running {clock(running)}, kill "{killed.strip().splitlines()[-2] if len(killed.strip().splitlines()) > 1 else killed.strip()}" in {k1 - k0:.2f} s, '
          f'after kill {clock(after)} then {clock(after1)}, next prompt '
          f'{"stats " + p.STATS.search(nxt)[0] if p.STATS.search(nxt) else repr(nxt.strip()[-120:])}, '
          f'after it {clock(end)}', flush=True)
rec('tasks at the end', b.cmd('tasks'))
rec('mem at the end', b.cmd('mem'))
b.close()
print('ALL PASS' if not failed else f'{failed} FAILED', flush=True)
os._exit(1 if failed else 0)
