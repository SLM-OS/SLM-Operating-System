#!/usr/bin/env python3
"""usage: drift_eval.py <name> <run log> <console log>...  (triples: name log console). Rule: DRIFT.md"""
import re, statistics as st, sys
def one(name, log, con):
    req = [(m[2], int(m[3]), int(m[4])) for m in re.finditer(r'^REQ (\d+) (\w+) ttft=(\d+) decode=(\d+)', open(log).read(), re.M)]
    part = re.split(r'usage: poke[^\n]*', open(con, errors='replace').read())
    if len(part) < len(req) + 2:
        return print(f'{name}: NO RESULT, {len(part) - 1} markers for {len(req)} requests')
    ms = [[int(x) for x in re.findall(r'slow reply to tag \S+ (\d+) ms', s)] for s in part[1:len(req) + 1]]
    base_t = min(t for _, t, _ in req)
    rest, over = [], []
    for (ph, t, d), v in zip(req, ms):
        k = min(round((t - base_t) / 101), len(v))      # lines of this request that fell into the first token
        rest.append(d - sum(v[k:])); over.append(round((t - base_t) / 101) > len(v))
    b = st.median(rest[:5]); x = [r - b for r in rest]
    print(f'{name}: base {b:.0f} ms; lines {sum(map(len, ms))}' + ('; ttft delay WITHOUT a line' if any(over) else ''))
    print('  requests 1-25: ' + ' '.join(f'{v:+.0f}' for v in x[:25]))
    print('  then: ' + ' '.join(f'{r[0]}{v:+.0f}' for r, v in zip(req[25:], x[25:])))
    late = x[6:25]; hit = sum(v > 10 for v in late)
    print(f'  over 10 ms in 7-25: {hit} of {len(late)}; mean 7-12 {st.mean(x[6:12]):+.1f}, mean 20-25 {st.mean(x[19:25]):+.1f}'
          f' -> {"DRIFT" if hit >= 10 else "no drift" if hit <= 3 else "UNCLEAR"}'
          + (', GROWS' if st.mean(x[19:25]) - st.mean(x[6:12]) > 10 else ''))
a = sys.argv[1:]
for i in range(0, len(a), 3): one(*a[i:i + 3])
