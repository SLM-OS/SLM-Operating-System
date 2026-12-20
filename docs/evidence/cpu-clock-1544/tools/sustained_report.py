#!/usr/bin/env python3
"""Summary of pi_sustained.py's output. usage: sustained_report.py <dir>"""
import json
import re
import statistics as st
import sys

d = sys.argv[1]
rows = []
for line in open(f'{d}/thermal.jsonl'):
    r = json.loads(line)
    o = r['out']
    c = float(re.search(r'temperature: ([\d.]+) C', o)[1])
    s, m = map(float, re.search(r'([\d.]+) MHz set, ([\d.]+) MHz measured', o).groups())
    w = int(re.search(r'Throttling:\s+(0x[0-9a-f]+)', o)[1], 16)
    rows.append((r['t'], r['phase'], c, s, m, w, 'raised' in o))
t0 = next(r[0] for r in rows if r[1] == 'decode')
for ph in ('idle-pre', 'decode', 'idle-post'):
    x = [r for r in rows if r[1] == ph]
    gaps = [b[0] - a[0] for a, b in zip(x, x[1:])]
    up = [r for r in x if r[6]]
    print(f'{ph}: {len(x)} readings over {x[-1][0] - x[0][0]:.0f} s (longest gap {max(gaps):.1f} s), '
          f'{min(r[2] for r in x)}-{max(r[2] for r in x)} C, throttle words {sorted({hex(r[5]) for r in x})}')
    print(f'    boost raised in {len(up)}; set MHz {sorted({r[3] for r in x})}; measured '
          f'{min(r[4] for r in x)}-{max(r[4] for r in x)}' + (f'; while raised {min(r[4] for r in up)}-{max(r[4] for r in up)}' if up else ''))
print('temperature by minute of decode:')
dec = [r for r in rows if r[1] == 'decode']
for k in range(0, 11):
    x = [r[2] for r in dec if k * 60 <= r[0] - t0 < (k + 1) * 60]
    if x:
        print(f'  {k:2d}: mean {st.mean(x):.1f} max {max(x):.1f} C')
post = [r for r in rows if r[1] == 'idle-post']
print('after:', [(round(r[0] - post[0][0]), r[2], r[3]) for r in post[::6]])
q = [json.loads(x) for x in open(f'{d}/requests.jsonl')]
v = [r['decode_tok_s'] for r in q]
busy = sum(r['total_ms'] for r in q) / 1000
print(f"requests {len(q)}, tokens {sum(r['tokens'] for r in q)}, stop {sorted({r['stop'] for r in q})}, "
      f"tok/s first 5 {st.mean(v[:5]):.2f}, last 5 {st.mean(v[-5:]):.2f}, min {min(v)}, max {max(v)}; "
      f"inference {busy:.0f} of {q[-1]['t_end'] - q[0]['t_start']:.0f} s")
