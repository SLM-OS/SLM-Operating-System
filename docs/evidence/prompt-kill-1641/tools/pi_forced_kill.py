#!/usr/bin/env python3
"""A prompt that cannot reach its stop check is killed by force (#1641), on a Pi 5.

usage: pi_forced_kill.py <ip> <out.txt>      (after pi_kill_cycles.py: model and session 0 are there)

A Lua task at priority 7 spins on one CPU (it ends by itself after 9 s). The
task running a 256-token prompt is pinned to that CPU too, so it stays READY
and never polls for the kill. The kill follows at once: cpu_supervisor drains
the queue of a CPU whose idle loop stood still for 6 s. `kill` must take the
prompt's 5 s bound, report a kill by force, and leave a session that asks for a
reload; after `slm close` and `slm launch` a prompt must run again. Exits 1 if a
check failed. CTX sets the relaunched session's context (default 4096): a forced
kill loses the old session's memory until a reboot, so repeat with a smaller one."""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.environ.get('REPO') or os.path.abspath(os.path.join(HERE, '../../../..'))
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, out = sys.argv[1:3]
CTX = os.environ.get('CTX', '4096')
f = open(out, 'w')
failed = []


def rec(tag, text):
    f.write(f'=== {tag} {time.time():.2f}\n{text}\n')
    f.flush()


def check(name, ok, seen=''):
    print(f'{"PASS" if ok else "FAIL"} {name} {seen}', flush=True)
    if not ok:
        failed.append(name)


def ids(text):
    return set(re.findall(r'^\s*(\d+)\s', text, re.M))


b = p.Shell(ip)
rec('kernel status', b.cmd('kernel status'))
rec('slm status before', b.cmd('slm status'))
before = ids(b.cmd('tasks'))
a = p.Shell(ip)
a.cmd('slm reset 0')
new = ids(b.cmd('tasks')) - before
if len(new) != 1:
    sys.exit(f'cannot tell which task runs the prompt: {new}')
pid = new.pop()
a.s.sendall(p.slmos_shell.expand(f'@prompt:{p.P1}:256')[0].encode() + b'\r\n')
time.sleep(1.5)
rec('thermal, prompt running', b.cmd('thermal'))
HOLD = ("lua-admin -e \"local h=slm.task_create('hog', function() local e=slm.uptime()+9000 "
        "while slm.uptime()<e do end end) slm.task_set_priority(h,7) slm.sleep(30) local c "
        "for _,t in ipairs(slm.tasks()) do if t.id==h then c=t.cpu end end "
        f"print('hog', h, 'cpu', c, slm.task_pin(h,c), slm.task_pin({pid},c))\"")
rec(f'hold the prompt (task {pid})', b.cmd(HOLD))
stuck = b.cmd('tasks')
rec('tasks, prompt held', stuck)
row = [x for x in stuck.splitlines() if re.match(rf'\s*{pid}\s', x)]
hog = [x for x in stuck.splitlines() if ' hog ' in x]
check('the prompt is held READY on the hog\'s CPU', bool(row) and bool(hog) and 'READY' in row[0]
      and row[0].split()[4] == hog[0].split()[4] != '0', row + hog)
t0 = time.time()
killed = b.cmd(f'kill {pid}', 40)
dt = time.time() - t0
rec(f'kill {pid} ({dt:.2f} s)', killed)
check('killed by force', 'killed by force' in killed, f'in {dt:.2f} s')
check('after the 5 s bound', 4.9 < dt < 8.0)
check('the task is gone', pid not in ids(b.cmd('tasks')))
nxt = b.cmd('slm prompt 0 --max 4 "Hi"')
rec('next prompt on the lost session', nxt)
check('the session asks for a reload', 'reload' in nxt or 'close' in nxt, repr(nxt.strip()[-200:]))
st = b.cmd('slm status')
rec('slm status after', st)
rec('thermal after', b.cmd('thermal'))
rec('slm close', b.cmd('slm close 0'))
rec('slm launch', b.cmd(f'slm launch 0 --ctx {CTX} --sampler greedy --seed 1 --gpu cpu'))
again = b.cmd('slm prompt 0 --max 4 "Hi"')
rec('prompt after the reload', again)
check('a prompt runs after close and launch', bool(p.STATS.search(again)), repr(again.strip()[-160:]))
th = b.cmd('thermal')
rec('thermal at the end', th)
check('the ARM clock is back at 1500 MHz', 'ARM clock:       1500.0 MHz set' in th)
rec('mem at the end', b.cmd('mem'))
print('ALL PASS' if not failed else f'{len(failed)} FAILED', flush=True)
os._exit(1 if failed else 0)
