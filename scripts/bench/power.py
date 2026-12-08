#!/usr/bin/env python3
"""Board input power during LLM runs on Jetson Linux, from tegrastats (D1 L5).

usage: power.py <tegrastats.log> <run.jsonl> [<run.jsonl> ...]

tegrastats (--interval 1000) logs VDD_IN, the module's input rail measured
by its INA3221, once a second with a local timestamp (the board runs UTC).
Each llm_http_bench.py record carries date_utc, taken when the run ended,
and wall_total_ms, so a run occupies [end - wall_total, end] at 1 s
resolution. For every warm run the samples strictly inside that window,
less one second at each edge, are averaged; runs with no sample left are
skipped. Reported per jsonl and prompt: median of the per-run means of
VDD_IN, VDD_CPU_GPU_CV and VDD_SOC (mW), plus idle = median VDD_IN over the
samples where the GPU (GR3D_FREQ 0%) and every CPU (<= 2 %) are idle.
"""
import json
import re
import statistics
import sys
from datetime import datetime, timedelta, timezone

LINE = re.compile(r'^(\d\d-\d\d-\d{4} \d\d:\d\d:\d\d) .*VDD_IN (\d+)mW/\d+mW '
                  r'VDD_CPU_GPU_CV (\d+)mW/\d+mW VDD_SOC (\d+)mW')
IDLE = re.compile(r'CPU \[([^\]]*)\].*GR3D_FREQ 0%')
samples, idle = [], []
for line in open(sys.argv[1]):
    m = LINE.match(line)
    i = IDLE.search(line)
    if m and i and all(int(c.split('%')[0]) <= 2 for c in i.group(1).split(',')):
        idle.append(int(m.group(2)))
    if m:
        t = datetime.strptime(m.group(1), '%m-%d-%Y %H:%M:%S').replace(tzinfo=timezone.utc)
        samples.append((t, int(m.group(2)), int(m.group(3)), int(m.group(4))))
if not samples:
    sys.exit('power.py: no VDD_IN samples')
print(f'{sys.argv[1]}: {len(samples)} samples; idle VDD_IN '
      f'{statistics.median(idle) if idle else float("nan"):.0f} mW over {len(idle)} idle samples')
for path in sys.argv[2:]:
    per = {}
    for line in open(path):
        d = json.loads(line)
        if not d.get('warm'):
            continue
        end = datetime.strptime(d['date_utc'], '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=timezone.utc)
        start = end - timedelta(milliseconds=d['wall_total_ms'])
        inside = [s for s in samples if start + timedelta(seconds=1) < s[0] < end - timedelta(seconds=1)]
        if inside:
            per.setdefault(d['prompt'], []).append(
                tuple(statistics.mean(s[i] for s in inside) for i in (1, 2, 3)) + (len(inside),))
    for p, runs in sorted(per.items()):
        col = list(zip(*runs))
        med = [statistics.median(c) for c in col[:3]]
        print(f'{path.split("/")[-1]} {p}: VDD_IN {med[0]:.0f} mW [{min(col[0]):.0f}-{max(col[0]):.0f}] '
              f'CPU_GPU_CV {med[1]:.0f} SOC {med[2]:.0f} (n={len(runs)} runs, '
              f'{sum(col[3])} samples)')
