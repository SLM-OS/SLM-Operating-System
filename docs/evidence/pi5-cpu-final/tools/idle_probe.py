#!/usr/bin/env python3
"""Where does the idle temperature of SLM-OS settle? One boot, no inference.

usage: idle_probe.py <name>      (environment: BOARD=<address>; run in the output directory)
Start it before the power-on. Loads SmolLM2 from the card, launches it with 1 thread, sends no
prompt, then reads `thermal` every 30 s for 10 minutes; for up to 20 when the temperature of the last
3 minutes still rises by more than 0.5 C. One reading more comes 95 s after the launch, where a counted boot
checks its start temperature. The setup is that of the counted boots. Stops at a throttle word other than 0x0."""
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, f'{HERE}/../../d1-power/tools')
import power_run as p  # noqa: E402

ip, name = os.environ['BOARD'], sys.argv[1]
out = open(f'{name}-telnet.txt', 'w')
ev = open(f'{name}-events.jsonl', 'w')


def put(**kw):
    ev.write(json.dumps(dict(boot=name, at=p.iso(time.time()), **kw)) + '\n')
    ev.flush()
    print(p.iso(time.time()), kw, flush=True)


def stop(why):
    put(kind='stop', why=why)
    sys.exit(1)


def run(c, limit=60):
    t0 = time.time()
    try:
        text = sh.cmd(c, limit)
    except (SystemExit, OSError) as e:
        stop(f'no answer to {c}: {e}')
    out.write(f'##### {p.iso(t0)} {c}\n{text}\n'.replace(ip, '<board>'))
    out.flush()
    return text


def reading(tag):
    text = run('thermal')
    t, w = re.search(r'SoC temperature: ([\d.]+)', text), re.search(r'Throttling:\s+(\S+)', text)
    clock = re.search(r'ARM clock:\s+(.*)', text)
    if not t or not w:
        stop('thermal: ' + text[:200])
    put(kind='reading', tag=tag, since_launch_s=round(time.time() - t_launch, 1) if t_launch else None, temp=float(t[1]), word=w[1],
        clock=clock and clock[1].strip())
    if w[1] != '0x0':
        stop(f'throttle word {w[1]}')
    return float(t[1])


t_launch = None
put(kind='cooling', text='pi-5-2, bare chip: no heatsink, no fan; 27 W supply')
for _ in range(180):
    try:
        sh = p.Shell(ip)
        h, m, s = map(int, re.search(r'Uptime: (\d+):(\d+):(\d+)', sh.cmd('uptime', 10)).groups())
        if h * 3600 + m * 60 + s < 90:
            break
        print('still the boot before', flush=True)
        sh.close()
        time.sleep(5)
    except (OSError, SystemExit):
        time.sleep(1)
else:
    stop('no telnet')
put(kind='up', uptime=f'{h}:{m:02}:{s:02}', sha=re.search(r'sha (\w+)', run('kernel status'))[1])
reading('after the boot')
if 'loaded handle=0' not in run('slm load /mnt/files/smol.gguf', 120):
    stop('model did not load')
reading('after the load')
text = run('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu --threads 1')
if ' threads=1 ' not in text:
    stop('launch: ' + text)
t_launch = time.time()
temps, n, at95 = [], 0, False
while True:
    n += 1
    due = t_launch + 30 * n
    if not at95 and due > t_launch + 95:
        time.sleep(max(0, t_launch + 95 - time.time()))
        reading('95 s after the launch')
        at95 = True
    time.sleep(max(0, due - time.time()))
    temps.append(reading('idle'))
    if n >= 40 or (n >= 20 and temps[-1] - temps[-7] <= 0.5):
        break
last = temps[-7:]
put(kind='settled', minutes=n / 2, last_3_min=last, mean=round(sum(last) / len(last), 2), rise=round(last[-1] - last[0], 2))
print('DONE', flush=True)
