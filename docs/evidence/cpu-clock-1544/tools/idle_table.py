#!/usr/bin/env python3
"""Idle power, window by window, with the SoC temperature at each end (pi_idle.py's boot). usage: idle_table.py <raw-dir>"""
import json, os, re, sys
raw = sys.argv[1]
here = os.path.dirname(os.path.abspath(__file__))
g = {'__name__': 'a'}
exec(compile(open(f'{here}/analyze.py').read().split('\ncyc = {}')[0], 'analyze.py', 'exec'), g)
T = {}
tag = None
for f in os.listdir(raw):
    if f.startswith('state-'):
        for l in open(f'{raw}/{f}'):
            m = re.match(r'##### (\S+) (.*)', l)
            if m:
                at = g['ts'](m[1])
            m = re.match(r'SoC temperature: ([\d.]+)', l)
            if m:
                T[at] = float(m[1])
near = lambda t: T[min(T, key=lambda x: abs(x - t))] if T else float('nan')     # the 1.5 GHz build has no `thermal`
print('window          start, min after the first   mean W   SoC C before, after   coverage')
t0 = None
for l in open(f'{raw}/windows.jsonl'):
    w = json.loads(l)
    a, b = g['ts'](w['since']), g['ts'](w['until'])
    t0 = t0 or a
    e, cov = g['window'](a, b)
    print(f"{w['label'].split('/')[1]:15} {(a - t0) / 60:6.1f}  {e / (b - a):.4f}  {near(a):5.1f} {near(b):5.1f}  {cov:.3f}")
