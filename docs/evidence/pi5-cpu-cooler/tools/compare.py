#!/usr/bin/env python3
"""SLM-OS against llama.cpp for every thread count, under METHOD.md's "Rule for a difference".

usage: compare.py <llama dir> <slmos dir>
Takes the counted per-boot values that summarize.py prints, at full precision."""
import contextlib
import io
import math
import os
import runpy
import statistics as s
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LLAMA, SLMOS = sys.argv[1:3]


def welch(x, y):
    """Two-sided p of Welch's t-test: the tails of Student's t by Simpson's rule, with x = t / u."""
    a, b = s.variance(x) / len(x), s.variance(y) / len(y)
    t = abs(s.mean(x) - s.mean(y)) / math.sqrt(a + b)
    v = (a + b) ** 2 / (a * a / (len(x) - 1) + b * b / (len(y) - 1))
    c = math.exp(math.lgamma((v + 1) / 2) - math.lgamma(v / 2)) / math.sqrt(v * math.pi)

    def f(u):
        return c * (1 + (t / u) ** 2 / v) ** (-(v + 1) / 2) * t / u ** 2 if u else 0.0
    n = 20000
    return 2 / (3 * n) * (f(0) + f(1) + sum((4 if i % 2 else 2) * f(i / n) for i in range(1, n)))


def side(d):
    sys.argv = ['summarize.py', d]
    with contextlib.redirect_stdout(io.StringIO()):
        g = runpy.run_path(f'{HERE}/summarize.py')
    return {k: {c: [v[i] for v in vs if v[i] == v[i]] for i, c in enumerate(g['COLS'])} for k, vs in g['values'].items()}


sys.path.insert(0, HERE)
llama, slmos = side(LLAMA), side(SLMOS)
print('| Threads | Figure | llama.cpp | SLM-OS | ratio | difference | overlap | Welch p | difference shown |')
print('|---|---|---|---|---|---|---|---|---|')
for k in sorted(llama.keys() | slmos.keys()):
    a, b = llama.get(k, {}), slmos.get(k, {})
    for c, ref in (('tok/s',) * 2, ('own ttft ms',) * 2, ('all-in tok/s',) * 2, ('J/tok',) * 2, ('J/tok above idle',) * 2,
                   ('W',) * 2, ('idle W',) * 2, ('pause per prompt ms',) * 2, ('tok/s without delays', 'tok/s'),
                   ('own ttft ms without delays', 'own ttft ms')):
        x, y = a.get(ref, []), b.get(c, [])
        if len(x) < 2 or len(y) < 2:
            print(f'| {k} | {c} | n = {len(x)} | n = {len(y)} | - | - | - | - | not compared |')
            continue
        r = s.mean(y) / s.mean(x)
        over = min(x) <= max(y) and min(y) <= max(x)
        p = welch(x, y)
        print(f'| {k} | {c} | {s.mean(x):.4f} ± {s.stdev(x):.4f} (n = {len(x)}) | {s.mean(y):.4f} ± {s.stdev(y):.4f} (n = {len(y)}) | '
              f'{r:.3f} | {(r - 1) * 100:+.1f} % | {"yes" if over else "no"} | {p:.1e} | '
              f'{"yes" if not over and p < .01 and abs(r - 1) >= .03 else "no"} |')
