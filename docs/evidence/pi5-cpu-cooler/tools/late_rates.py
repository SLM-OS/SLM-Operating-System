#!/usr/bin/env python3
"""How many prompts had at least one late firmware reply, per boot and thread count.

usage: late_rates.py <slmos dir>...    each dir holds boots with one image
Counted from the times with the limits of rules.boot_late(). Preheating apart from heating and window."""
import glob
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rules  # noqa: E402

for d in sys.argv[1:]:
    print(f'{d}\n| Boot | Prompts of | prompts | first token late | decode late | either | late replies |\n|---|---|---:|---:|---:|---:|---:|')
    boots = {}
    for f in glob.glob(f'{d}/k*-t*.jsonl'):
        m = re.search(r'/(k\d+)-t(\d)(r?)(-pre)?\.jsonl$', f)
        if m:
            q = [r for r in map(json.loads, open(f)) if r['kind'] == 'request']
            boots.setdefault(m[1], {}).setdefault('4, preheating' if m[4] else m[2], []).extend((r['threads'] if 'threads' in r else (4 if m[4] else int(m[2])), r['prompt_ms'], r['decode_ms']) for r in q)
    base = {}
    for by in boots.values():
        for q in by.values():
            for k, a, b in q:
                x = base.get(k, (a, b))
                base[k] = min(a, x[0]), min(b, x[1])
    total = {}
    for boot, by in sorted(boots.items()):
        for g, q in sorted(by.items()):
            c = [0, 0, 0, 0, 0]
            for k, a, b in q:
                first, warm = base[k][0], rules.TOL + rules.WARM * base[k][0]
                x = rules.late(a, first, warm, warm)
                y = rules.late(b, base[k][1], rules.TOL, min(rules.TOL + rules.WARM_DECODE * base[k][1], rules.MOST))
                assert x is not None and y is not None, (boot, g, a, b)
                c = [p + r for p, r in zip(c, (1, x > 0, y > 0, x + y > 0, x + y))]
            print(f'| {boot} | {g} | ' + ' | '.join(map(str, c)) + ' |')
            total[g] = [p + r for p, r in zip(total.get(g, [0] * 5), c)]
    for g, c in sorted(total.items()):
        print(f'| all | {g} | ' + ' | '.join(map(str, c)) + f' |   {c[3] / c[0] * 100:.0f} % of the prompts, {c[4] / c[0]:.2f} per prompt')
    print()
