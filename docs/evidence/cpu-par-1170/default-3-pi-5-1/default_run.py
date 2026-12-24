#!/usr/bin/env python3
"""Functional check of the Pi 5 default thread count (#1170), one boot.

usage: default_run.py <ip> <name> <texts.json> [threads]...

Launches SmolLM2 without --threads (the banner must say threads=3), then with
--threads K for each number given; per launch one prompt p1 of 256 tokens, whose text must
be the reference, and `thermal`, whose throttle word must be 0x0. Start it before the
power-on. It stops at the first failure and exits 1. Writes <name>-telnet.txt.
Run with REPO set to the repository."""
import json
import os
import re
import sys
import time

REPO = os.environ['REPO']
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, name, ref_path = sys.argv[1:4]
ref = json.load(open(ref_path))['p1']
out = open(f'{name}-telnet.txt', 'w')


def stop(why):
    print('STOP:', why, flush=True)
    sys.exit(1)


def run(c, limit=60):
    t0 = time.time()
    try:
        text = sh.cmd(c, limit)
    except (SystemExit, OSError) as e:
        stop(f'no answer to {c[:60]}: {e}')
    out.write(f'##### {p.iso(t0)} {c.replace(REPO + "/", "")}\n{text}\n'.replace(ip, '<board>'))
    out.flush()
    return text


def word(when):
    text = run('thermal')
    t, w = re.search(r'SoC temperature: ([\d.]+)', text), re.search(r'Throttling:\s+(\S+)', text)
    if not w or w[1] != '0x0':
        stop(f'throttle word {w and w[1]} {when}')
    return f'{t and t[1]} C, word {w[1]}'


for _ in range(180):
    try:
        sh = p.Shell(ip)
        h, m, s = map(int, re.search(r'Uptime: (\d+):(\d+):(\d+)', sh.cmd('uptime', 10)).groups())
        if h * 3600 + m * 60 + s < 60:
            break
        print('still the boot before (power-off lost)', flush=True)
        sh.close()
        time.sleep(5)
    except (OSError, SystemExit):
        time.sleep(1)
else:
    stop('no telnet')
print(name, 'sha', re.search(r'sha (\w+)', run('kernel status'))[1], 'uptime', f'{h}:{m:02}:{s:02}', word('after the boot'), flush=True)
if 'loaded handle=0' not in run('slm load /mnt/files/smol.gguf', 120):
    stop('model did not load')
for opt, want in [('', 3)] + [(f' --threads {k}', int(k)) for k in sys.argv[4:]]:
    text = run(f'slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu{opt}')
    m = re.search(r'\[slm\] session=(\d+).*', text)
    if not m or m[1] != '0' or f' threads={want} ' not in m[0]:
        stop(f'launch{opt or " (no --threads)"}: ' + text)
    print(m[0].strip(), flush=True)
    text = run(f'@prompt:{p.P1}:256')
    st = p.STATS.search(text)
    if not st:
        stop('no stats line: ' + text[-200:])
    body = re.sub(r'\[slm\] ttft.*', '', text.split('\n', 1)[1], flags=re.S)
    if int(st[4]) != 256 or body != ref:
        stop(f'THE TEXT DIFFERS ({st[4]} tokens): {body[:300]!r}')
    print(f'  {opt.strip() or "default"}: {st[2]} tok/s, ttft {st[1]} ms, reference text; {word(opt)}', flush=True)
    run('slm close 0')
print('DONE', flush=True)
sh.close()
