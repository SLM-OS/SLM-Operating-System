#!/usr/bin/env python3
"""One cold boot of the 1- and 2-thread speed series on a Pi 5 (#1170).

usage: speed_run.py <ip> <name> <texts.json> <setting>...

A setting is `main` (an image without the pool), `1`, `2` or `default` (no
--threads, one request). Start it before the power-on: it waits for the board's
telnet port. It then loads SmolLM2 from the card and, per setting, sends prompt
p1 for 256 tokens: one request that is not counted, then timed ones. Temperature
and throttle word are read after the load and after every request, the pool's
counters (not on main) per request. It stops at once on a throttle word other
than 0x0, a failed load or a text that is not the reference.

Everything runs in one telnet session; its close is the last line the serial
capture waits for. Writes <name>-telnet.txt and <name>.json beside this file's
working directory, a summary to stdout. Run with REPO set to the repository."""
import json
import os
import re
import statistics
import sys
import time

REPO = os.environ['REPO']
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, name, ref_path = sys.argv[1:4]
settings = sys.argv[4:]
TIMED = {'main': 5, '1': 5, '2': 8, 'default': 0}
OPTS = '--ctx 4096 --sampler greedy --seed 1 --gpu cpu'
out = open(f'{name}-telnet.txt', 'w')
rec = {'boot': name, 'settings': settings, 'requests': [], 'thermal': []}


def stop(why):
    print('STOP:', why, flush=True)
    rec['stopped'] = why
    json.dump(rec, open(f'{name}.json', 'w'), indent=1)
    sys.exit(1)


def run(c, limit=60):
    t0 = time.time()
    try:
        text = sh.cmd(c, limit)
    except (SystemExit, OSError) as e:
        out.write(f'##### {p.iso(t0)} {c.replace(REPO + "/", "")}\nNO ANSWER: {e}\n')
        out.flush()
        stop(f'no answer to {c[:60]}: {e}')
    out.write(f'##### {p.iso(t0)} {c.replace(REPO + "/", "")}\n{text}\n'.replace(ip, '<board>'))
    out.flush()
    return text


def thermal(when):
    text = run('thermal')
    t = re.search(r'SoC temperature: ([\d.]+)', text)
    w = re.search(r'Throttling:\s+(.*)', text)
    word = w[1].strip() if w else 'no word'
    rec['thermal'].append([when, t and float(t[1]), word])
    if '0x0' not in word.split() and not re.search(r'\b0x0\b', word):
        stop(f'throttle word {word} {when}')
    return t and float(t[1])


for _ in range(180):
    try:
        sh = p.Shell(ip)
        break
    except (OSError, SystemExit):
        time.sleep(1)
else:
    stop('no telnet')
status = run('kernel status')
rec['sha'] = re.search(r'sha (\w+)', status)[1]
print(name, 'sha', rec['sha'], settings, flush=True)
thermal('before the load')
t0 = time.time()
ok = 'loaded handle=0' in run('slm load /mnt/files/smol.gguf', 120)
rec['load'] = ['ok' if ok else 'FAILED', round(time.time() - t0, 1)]
rec['load_at'] = p.iso(t0)
print('load', *rec['load'], 'sent', rec['load_at'], flush=True)
if not ok:
    if rec['sha'] == '4f933bc2':
        run('slm threads')
    stop('model did not load')
thermal('after the load')
ref = json.load(open(ref_path)) if os.path.exists(ref_path) else {}
for setting in settings:
    threads = '' if setting in ('main', 'default') else f' --threads {setting}'
    banner = re.search(r'\[slm\] session=(\d+).*', run(f'slm launch 0 {OPTS}{threads}'))
    if not banner or banner[1] != '0':
        stop('launch failed')
    print(banner[0], flush=True)
    want = {'1': 'threads=1 ', '2': 'threads=2 ', 'default': 'threads=2 '}.get(setting)
    if want and want not in banner[0]:
        stop('not the wanted threads')
    rates, ttft = [], []
    for i in range(TIMED[setting] + 1):
        run('slm reset 0')
        if setting != 'main':
            run('slm threads reset')
        start = time.time()
        text = run(f'@prompt:{p.P1}:256')
        m = p.STATS.search(text)
        if not m:
            stop('no stats line: ' + text[-200:])
        body = re.sub(r'\[slm\] ttft.*', '', text.split('\n', 1)[1], flags=re.S)
        r = {'setting': setting, 'n': i, 'counted': i > 0, 'start': p.iso(start), 'tok_s': float(m[2]),
             'ttft_ms': int(m[1]), 'tokens': int(m[4]), 'same_text': ref.setdefault('p1', body) == body}
        if setting != 'main':
            pool = run('slm threads')
            for key, rx in (('waiting_us', r'redone, (\d+) us waiting'), ('wakes', r'(\d+) wakes'),
                            ('naps', r'(\d+) naps'), ('redone', r'(\d+) redone'),
                            ('caller_chunks', r'caller\s+: (\d+)'), ('cpu1', r'CPU 1\s+: (.*)')):
                f = re.search(rx, pool)
                r[key] = f and f[1].strip()
        r['temp'] = thermal(f'{setting} request {i}')
        rec['requests'].append(r)
        if r['tokens'] != 256:
            stop(f'{r["tokens"]} tokens')
        if not r['same_text']:
            stop('THE TEXT DIFFERS')
        if i:
            rates.append(r['tok_s'])
            ttft.append(r['ttft_ms'])
        else:
            print(f'  {setting}: not counted: {r["tok_s"]} tok/s, ttft {r["ttft_ms"]} ms', flush=True)
    if rates:
        print(f'  {setting}: {rates} mean {statistics.mean(rates):.3f}; ttft {ttft}', flush=True)
    run('slm close 0')
json.dump(ref, open(ref_path, 'w'), indent=1)
run('tasks')
json.dump(rec, open(f'{name}.json', 'w'), indent=1)
print('temperatures', min(t for _, t, _ in rec['thermal']), '-', max(t for _, t, _ in rec['thermal']),
      'words', {w for *_, w in rec['thermal']}, flush=True)
print('DONE', flush=True)
sh.close()
