#!/usr/bin/env python3
"""One boot's check on a Jetson with a model on the NVMe ESP (#1633).

usage: jetson_run.py <ip> <outfile> [output tokens]

Loads Qwen2.5-1.5B from /boot/models and sends D1's prompt p1 to a CPU session
and then to a GPU session (--ctx 4096 --sampler greedy --seed 1): one request
that is discarded, then three timed ones each. Compares the two texts and runs
`slm outcheck`. The console text goes to <outfile>, a summary to stdout."""
import os
import re
import statistics
import sys
import time

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../..'))
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, path = sys.argv[1:3]
tokens = int(sys.argv[3]) if len(sys.argv) > 3 else 64
out = open(path, 'a')


def run(sh, c, limit=300):
    text = sh.cmd(c, limit)
    out.write(f'##### {p.iso(time.time())} {c}\n{text}\n'.replace(REPO + '/', '').replace(ip, '<board>'))
    out.flush()
    return text


sh = p.Shell(ip)
for c in ('kernel status', 'cpu', 'clocks', 'thermal', 'ls /boot/models'):
    run(sh, c)
m = re.search(r'loaded handle=(\d+)', run(sh, 'slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf'))
if not m:
    sys.exit('LOAD FAILED')
handle = m[1]
first = {}
for mode in ('cpu', 'on'):
    print(run(sh, f'slm launch {handle} --ctx 4096 --sampler greedy --seed 1 --gpu {mode}').splitlines()[1])
    rates, ttft, texts = [], [], []
    for i in range(4):
        run(sh, 'slm reset 0')
        text = run(sh, f'@prompt:{p.P1}:{tokens}')
        m = p.STATS.search(text)
        if i:
            rates.append(float(m[2]))
            ttft.append(int(m[1]))
        # the first line is the echoed command
        texts.append(re.sub(r'\[slm\] ttft.*', '', text.split('\n', 1)[1] if text.startswith('slm ') else text))
    first[mode] = texts[0]
    print(f'--gpu {mode}: tok/s {rates} mean {statistics.mean(rates):.3f} ttft ms {ttft} tokens {m[4]}',
          'texts identical' if len(set(texts)) == 1 else 'TEXTS DIFFER')
    run(sh, 'slm close 0')
print('CPU and GPU text', 'identical' if first['cpu'] == first['on'] else 'DIFFER')
print(run(sh, f'slm outcheck {handle}'))
run(sh, 'thermal')
sh.close()
