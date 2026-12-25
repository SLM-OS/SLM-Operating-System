#!/usr/bin/env python3
"""What the fan costs, and what the stock governor does. Pi OS, after the driver of the probe boot has ended; not counted.

usage: fan_probe.py levels | stock  <file.jsonl>      (environment as fan.py)
levels  idle with the fan at each level: 20 s to settle, then a 60 s window for power_samples. Stops at 60 C.
stock   the stock trips again: 4 min idle, 2 min with 4 threads (board_loop.py, which stops at any throttle bit), 1 min idle
Reads no power; the windows are in the host's clock."""
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
IP, KNOWN = os.environ['BOARD'], os.environ['KNOWN']
OPT = ['-o', 'BatchMode=yes', '-o', 'ConnectTimeout=10', '-o', f'UserKnownHostsFile={KNOWN}']
what, out = sys.argv[1:3]
T = '/tmp/pi5final'
SERVER, MODEL = '~/d1/llama.cpp/build/bin/llama-server', '~/d1/SmolLM2-135M-Instruct.Q4_K_M.gguf'


def put(**kw):
    kw = dict(at=time.strftime('%FT%TZ', time.gmtime()), **kw)
    open(out, 'a').write(json.dumps(kw) + '\n')
    print(kw, flush=True)


def ssh(c):
    return subprocess.run(['ssh', *OPT, f'pi@{IP}', c], stdin=subprocess.DEVNULL, capture_output=True, text=True)


def fan(*a):
    r = subprocess.run([sys.executable, '-B', f'{HERE}/fan.py', *a, out.replace('.jsonl', '.txt')], capture_output=True, text=True)
    if r.returncode:
        put(kind='stop', why=r.stdout[-300:])
        sys.exit(1)
    t = r.stdout.splitlines()[-1]
    v = {k: re.search(rf'{k}[ =]([\w.]+)', t)[1] for k in ('pwm', 'rpm', 'state', 'temp', 'throttled')}
    if v['throttled'] != '0x0':
        put(kind='stop', why=t)
        sys.exit(1)
    return v


if what == 'levels':
    for level in (255, 250, 175, 125, 75, 0, 255):
        fan('pwm', str(level))
        time.sleep(12)
        a = time.time()
        for _ in range(4):
            time.sleep(15)
            v = fan('read')
            if float(v['temp']) >= 60:
                put(kind='stop', why=f'{v} at level {level}')
                fan('pwm', '255')
                sys.exit(1)
        put(kind='window', level=level, since=time.strftime('%FT%TZ', time.gmtime(a)), until=time.strftime('%FT%TZ', time.gmtime()), **v)
elif what == 'stock':
    fan('stock')
    for _ in range(8):
        time.sleep(30)
        put(kind='idle', **fan('read'))
    pid = ssh(f'nohup {SERVER} -m {MODEL} -c 4096 -t 4 --host 127.0.0.1 --port 8080 > {T}/server-stock.log 2>&1 < /dev/null & '
              'echo $!; for i in $(seq 60); do curl -sf 127.0.0.1:8080/health > /dev/null && exit 0; sleep 1; done; exit 1').stdout.strip()
    r = ssh(f'python3 -I {T}/board_loop.py 4 {T}/p1.txt {T}/stock.jsonl 120 0')
    rows = ssh(f'cat {T}/stock.jsonl').stdout
    open(out.replace('.jsonl', '-t4.jsonl'), 'w').write(rows)
    put(kind='load', rc=r.returncode, readings=[[x['temp'], x['word'], *x['fan_rpm_pwm']] for x in map(json.loads, rows.splitlines()) if x['kind'] == 'reading'])
    ssh(f'kill {pid}')
    for _ in range(2):
        time.sleep(30)
        put(kind='idle', **fan('read'))
else:
    sys.exit(__doc__)
put(kind='done')
