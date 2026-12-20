#!/usr/bin/env python3
"""Idle power before and after inference, per boot, with the sd of the difference. usage: idle_split.py <raw-dir>
Same arithmetic as analyze.py (its window function is used)."""
import json
import os
import statistics as st
import sys

raw = sys.argv[1]
here = os.path.dirname(os.path.abspath(__file__))
g = {'__name__': 'a'}
src = open(f'{here}/analyze.py').read().split('\ncyc = {}')[0]
exec(compile(src, 'analyze.py', 'exec'), g)
W = {}
for line in open(f'{raw}/windows.jsonl'):
    w = json.loads(line)
    W.setdefault(int(w['cycle']), {})[w['label'].split('/')[1]] = w
D = {}
for c, w in sorted(W.items()):
    v = {}
    for k in w:
        if k.startswith('idle'):
            r = g['window'](g['ts'](w[k]['since']), g['ts'](w[k]['until']))
            if r:
                v[k] = r[0] / w[k]['seconds']
    print(c, {k: round(x, 4) for k, x in v.items()})
    for k in v:
        if k != 'idle-pre' and 'idle-pre' in v:
            D.setdefault(k, []).append(1000 * (v[k] - v['idle-pre']))
for k, x in D.items():
    print(f'{k} - idle-pre: mean {st.mean(x):+.1f} mW' + (f', sd {st.stdev(x):.1f}, n={len(x)}' if len(x) > 1 else ''))
