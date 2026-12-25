#!/usr/bin/env python3
"""One thread count on Pi OS: heat phase and counted window without a pause; runs on the board.

usage: board_loop.py <threads> <prompt-file> <out.jsonl> <heat seconds> <window seconds>
The server (port 8080, -t <threads>) is already running. Window 0: heat phase only (preheating, probe).
One JSON line per event, times from the board's clock. The request body is load_loop.py's
(D1). Exit code 3: throttle word not 0x0."""
import json
import subprocess
import sys
import time
import urllib.request

K, PF, OUT = sys.argv[1:4]
HEAT, WINDOW = map(float, sys.argv[4:6])
EVERY, TAIL = 20.0, 5  # seconds between readings in the window; fewest requests of the heat phase (rules.TAIL)
FAN = 'cat /sys/devices/platform/cooling_fan/hwmon/*/fan1_input /sys/devices/platform/cooling_fan/hwmon/*/pwm1 2>/dev/null'
data = json.dumps({
    'prompt': open(PF, encoding='utf-8').read(), 'n_predict': 256, 'temperature': 0.0, 'seed': 1, 'ignore_eos': True,
    'cache_prompt': False, 'stream': True, 'n_probs': 0, 'samplers': ['top_k'], 'top_k': 1}).encode()
f = open(OUT, 'w')


def put(**kw):
    f.write(json.dumps(kw) + '\n')
    f.flush()


def vc(*a):
    return subprocess.run(['vcgencmd', *a], capture_output=True, text=True).stdout.strip().split('=')[-1]


def reading(when):
    t0 = time.time()
    r = dict(kind='reading', when=when, t=t0, temp=float(vc('measure_temp').rstrip("'C")),
             word=vc('get_throttled'), arm_hz=int(vc('measure_clock', 'arm')),
             fan_rpm_pwm=subprocess.run(['sh', '-c', FAN], capture_output=True, text=True).stdout.split())
    r['took_ms'] = round((time.time() - t0) * 1000, 1)
    put(**r)
    if r['word'] != '0x0':
        put(kind='stop', why=f"throttle word {r['word']} {when}")
        raise SystemExit(3)


def request(phase, n):
    t0 = time.time()
    first, text = None, []
    q = urllib.request.Request('http://127.0.0.1:8080/completion', data=data, headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(q, timeout=300) as h:
        for raw in h:
            line = raw.decode('utf-8', 'replace').strip()
            if not line.startswith('data: '):
                continue
            last = json.loads(line[6:])
            if last.get('content'):
                first = first or time.time()
                text.append(last['content'])
            if last.get('stop'):
                break
    m = last['timings']
    put(kind='request', phase=phase, n=n, t_start=t0, t_first=first, t_end=time.time(), prompt_n=m['prompt_n'],
        prompt_ms=m['prompt_ms'], tokens=m['predicted_n'], decode_ms=m['predicted_ms'], text=''.join(text))


t0, n = time.time(), 0
while time.time() - t0 < HEAT or n < TAIL:
    n += 1
    reading(f'heat {n}')
    request('heat', n)
if not WINDOW:
    reading('after heat')
    raise SystemExit(0)
reading('before window')
t0 = read = time.time()
n = 0
while time.time() - t0 < WINDOW:
    if time.time() - read >= EVERY:
        read = time.time()
        reading(f'window, after {n}')
    n += 1
    request('window', n)
t1 = time.time()
reading('after window')
put(kind='window', threads=int(K), t_start=t0, t_end=t1, requests=n)
