#!/usr/bin/env python3
"""Recompute the #1544 figures from the raw files. usage: analyze.py <raw-dir>

Same arithmetic as docs/evidence/d1-power/tools/analyze.py: trapezoid over
labctl's readings, interpolated at the window edges; coverage is the share of
the window between readings at most 2 s apart, and a window under 0.9 stops
the script. The decode window runs from the start of request 2 to the end of
the last request, prompt processing included (D1's llama.cpp windows). tok/s is
(tokens - 1) / decode time over requests 2 and up, D1's definition."""
import glob
import json
import statistics as st
import sys
from bisect import bisect_left
from datetime import datetime

raw = sys.argv[1]


def ts(s):
    return datetime.fromisoformat(s.replace('Z', '+00:00')).timestamp()


pts = {}
for f in glob.glob(f'{raw}/power/samples-pi-5-2-*.json'):
    d = json.load(open(f))
    assert len(d['samples']) == d['sample_count'], f
    pts.update({ts(s['at']): s['watts'] for s in d['samples']})
pts = sorted(pts.items())
t = [p[0] for p in pts]


def window(a, b):
    i, j = bisect_left(t, a), bisect_left(t, b)
    if i == 0 or j >= len(t):
        return None
    def at(x, k):
        (t0, w0), (t1, w1) = pts[k - 1], pts[k]
        return w0 + (w1 - w0) * (x - t0) / (t1 - t0)
    p = [(a, at(a, i))] + pts[i:j] + [(b, at(b, j))]
    edge = [pts[i - 1]] + pts[i:j] + [pts[j]]
    lost = sum(min(y[0], b) - max(x[0], a) for x, y in zip(edge, edge[1:]) if y[0] - x[0] > 2)
    cov = 1 - lost / (b - a)
    if cov < 0.9:
        sys.exit(f'coverage {cov}')
    return sum((y[0] - x[0]) * (x[1] + y[1]) / 2 for x, y in zip(p, p[1:])), cov


cyc = {}
for line in open(f'{raw}/windows.jsonl'):
    w = json.loads(line)
    cyc.setdefault(int(w['cycle']), {})[w['label'].split('/')[1]] = w
rows = []
print('boot  tok/s   idle W  decode W  J/token  net J/token  share of window decoding  window s  worst coverage')
for c, w in sorted(cyc.items()):
    r = {k: window(ts(v['since']), ts(v['until'])) for k, v in w.items() if k != 'idle-late'}
    if len(r) != 3 or None in r.values():
        print(c, 'incomplete, skipped')
        continue
    d = w['decode']
    idle = st.mean(r[k][0] / w[k]['seconds'] for k in ('idle-pre', 'idle-post'))
    q = d['requests'][1:]
    row = (st.mean((x['tokens'] - 1) / x['decode_ms'] * 1000 for x in q), idle, r['decode'][0] / d['seconds'],
           r['decode'][0] / d['tokens'], (r['decode'][0] - idle * d['seconds']) / d['tokens'],
           sum(x['decode_ms'] for x in q) / 1000 / d['seconds'])
    rows.append(row)
    print(c, *(f'{x:8.4f}' for x in row), f"{d['seconds']:.1f} {min(x[1] for x in r.values()):.3f}")
print('mean', *(f'{st.mean(x):8.4f}' for x in zip(*rows)))
if len(rows) > 1:
    print('sd  ', *(f'{st.stdev(x):8.4f}' for x in zip(*rows)), f'n={len(rows)}')
