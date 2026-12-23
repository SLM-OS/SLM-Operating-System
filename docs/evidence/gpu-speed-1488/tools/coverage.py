#!/usr/bin/env python3
"""Coverage of every energy window, computed by docs/evidence/power-1543/tools/analyze.py.

usage: coverage.py <raw-dir>
Runs analyze.py's own loading and window() code on <raw-dir> (the rest of that
script is specific to its own runs) and prints, per window, the coverage and
every gap over 2 s. Under 0.9 the window is void (METHOD.md)."""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
src = open(os.path.join(HERE, '../../power-1543/tools/analyze.py')).read()
g = {'__name__': 'analyze'}
exec(src[:src.index('\nrows = []\n')], g)  # noqa: S102

raw, void = sys.argv[1], 0
for line in open(f'{raw}/windows.jsonl'):
    w = json.loads(line)
    a, b = g['ts'](w['since']), g['ts'](w['until'])
    r = g['window']('jetson-nano-2', a, b)
    if r is None:
        print(f"{w['cycle']} {w['label']:32} no samples")
        continue
    t = [x[0] for x in g['S']['jetson-nano-2'] if a - 60 < x[0] < b + 60]
    gaps = [f'{g["datetime"].fromtimestamp(x, g["timezone"].utc):%H:%M:%S} {y - x:.1f} s'
            for x, y in zip(t, t[1:]) if y - x > g['MAXGAP'] and y > a and x < b]
    bad = r['coverage'] < 0.9
    void += bad
    print(f"{w['cycle']} {w['label']:32} {r['coverage']:.3f} {'VOID' if bad else 'ok':4} {'; '.join(gaps)}")
print('void windows:', void)
