#!/usr/bin/env python3
"""Worst loss of each rule for cutting a prompt of up to 256 tokens (#1744).
usage: cut_rule.py SWEEP.jsonl...   GPU ms of whole steps come from the lengths
that the image ran in one step: 65 and 129 to 136 from the first file, all else
from the last. A step that isn't the prompt's last leaves out the LM head."""
import json, statistics as st, sys
def load(p):
    f = {}
    for r in map(json.loads, open(p)):
        if r['kind'] == 'time' and r['n'] <= 256:
            f.setdefault((r['model'], r['n']), []).append(r['gpu_ms'])
    return {k: st.median(v) for k, v in f.items()}
first, last = load(sys.argv[1]), load(sys.argv[-1])
HEAD = {'qwen': 1.91, 'llama': 2.15}   # opcheck, slmos-1
RULES = {'never': [], '65, 129': [(129, 129)], '65, 129-136': [(129, 136)], '65, 129-144': [(129, 144)],
         '65, 129-160': [(129, 160)], '65, 129-192': [(129, 192)], '65, 129-193': [(129, 193)]}
for name, r in RULES.items():
    def cut(n): return 64 if n == 65 and r else 128 if any(a <= n <= b for a, b in r) else n
    out = []
    for m in ('qwen', 'llama'):
        F = {n: (first if n == 65 or 129 <= n <= 136 else last)[m, n] for (x, n) in last if x == m}
        def g(n):
            if n in F: return F[n]
            lo, hi = max(k for k in F if k < n), min(k for k in F if k > n)
            return F[lo] + (F[hi] - F[lo]) * (n - lo) / (hi - lo)
        best = {}
        for n in range(1, 257): best[n] = min([g(n)] + [g(a) - HEAD[m] + best[n - a] for a in range(1, n)])
        def cost(n):
            a = cut(n)
            return g(n) if a == n else g(a) - HEAD[m] + cost(n - a)
        out.append(m + ' ' + ', '.join('%.1f at %d' % x for x in sorted(((cost(n) - best[n], n) for n in F), reverse=True)[:3]))
    print('%-12s' % name, ' | '.join(out))
