#!/usr/bin/env python3
"""One boot's SmolLM2 decode run on a Pi 5 whose card holds the model (#1633).

usage: pi_run.py <ip> <outfile> [requests] [profile|plain]

Loads /mnt/files/smol.gguf (skipped if a model is loaded), launches it as D1 did
(--ctx 4096 --sampler greedy --seed 1 --gpu cpu) and sends D1's prompt p1 with
256 output tokens: one request that is discarded, then `requests` timed ones
back to back with nothing else running on the board. `profile` arms
`slm stats 0 --profile` for one more request and prints the classes; an image
with the throwaway timers also prints its own slots. A last request, not
timed, has a second session read `thermal` while it decodes. The console text
goes to <outfile>; a summary goes to stdout."""
import os
import re
import statistics
import sys
import threading
import time

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../..'))
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, path = sys.argv[1:3]
count = int(sys.argv[3]) if len(sys.argv) > 3 else 5
profile = len(sys.argv) > 4 and sys.argv[4] == 'profile'
out = open(path, 'a')


def run(sh, c, limit=600):
    text = sh.cmd(c, limit)
    out.write(f'##### {p.iso(time.time())} {c.replace(REPO + '/', '')}\n{text}\n'.replace(ip, '<board>'))
    out.flush()
    return text


sh = p.Shell(ip)
for c in ('kernel status', 'net status', 'thermal'):
    run(sh, c)
if 'smol' not in run(sh, 'slm list'):
    t0 = time.time()
    if 'loaded handle=0' not in run(sh, 'slm load /mnt/files/smol.gguf'):
        sys.exit('LOAD FAILED')
    print(f'model loaded from the card in {time.time() - t0:.1f} s')
    run(sh, 'slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu')
PROMPT = f'@prompt:{p.P1}:256'
rates, ttft, texts = [], [], []
for i in range(count + 1):
    run(sh, 'slm reset 0')
    text = run(sh, PROMPT)
    m = p.STATS.search(text)
    if i:
        rates.append(float(m[2]))
        ttft.append(int(m[1]))
    texts.append(re.sub(r'\[slm\] ttft.*', '', text))
print('decode tok/s', rates, f'mean {statistics.mean(rates):.3f}', 'ttft ms', ttft,
      'texts identical' if len(set(texts)) == 1 else 'TEXTS DIFFER')
if profile:
    run(sh, 'slm stats 0 --profile off')    # clears the timing image's slots
    run(sh, 'slm reset 0')
    run(sh, 'slm stats 0 --profile on')
    print(p.STATS.search(run(sh, PROMPT))[0])
    print(run(sh, 'slm stats 0 --profile off'))
sh2, box = p.Shell(ip), []
run(sh, 'slm reset 0')
th = threading.Thread(target=lambda: box.append(sh.cmd(PROMPT, 600)))
th.start()
time.sleep(4)
print(run(sh2, 'thermal'))
th.join()
