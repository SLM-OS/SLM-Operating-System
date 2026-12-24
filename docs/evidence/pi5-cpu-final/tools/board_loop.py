#!/usr/bin/env python3
"""One thread count on Pi OS: heat phase and counted window without a pause; runs on the board.

usage: board_loop.py <threads> <prompt-file> <out.jsonl>
The server (port 8080, -t <threads>) is already running. METHOD.md has the limits below.
One JSON line per event, times from the board's clock. The request body is load_loop.py's
(D1). Exit codes: 3 throttle word not 0x0, 4 heat limit not reached."""
import json
import subprocess
import sys
import time
import urllib.request

K, PF, OUT = sys.argv[1:4]
HOT, HEAT_MIN, HEAT_MAX, WINDOW, EVERY = 55.0, 60.0, 300.0, 70.0, 20.0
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
             word=vc('get_throttled'), arm_hz=int(vc('measure_clock', 'arm')))
    r['took_ms'] = round((time.time() - t0) * 1000, 1)
    put(**r)
    if r['word'] != '0x0':
        put(kind='stop', why=f"throttle word {r['word']} {when}")
        raise SystemExit(3)
    return r['temp']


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


t0, n, hot = time.time(), 0, False
while True:
    hot = reading(f'heat {n + 1}') >= HOT or hot
    spent = time.time() - t0
    if hot and spent >= HEAT_MIN:
        break
    if not hot and spent > HEAT_MAX:
        put(kind='stop', why=f'{HOT} C not reached in {HEAT_MAX:.0f} s')
        raise SystemExit(4)
    n += 1
    request('heat', n)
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
