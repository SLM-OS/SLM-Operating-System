#!/usr/bin/env python3
"""Tables of the speed series, from the b*.json and b*-console.txt beside it.

A slow mailbox reply delays a prompt by about 0.101 s. The number of delays in a
request is taken from its times: the excess over the fastest usual time of its
setting, in units of 0.101 s. The console count is independent of that."""
import glob
import json
import os
import re
import statistics as st
import sys

os.chdir(os.path.dirname(os.path.abspath(sys.argv[0])))
STALL = 0.101
rows, boots = [], {}
for f in sorted(glob.glob('b*-*.json')):
    d = json.load(open(f))
    con = open(f[:-5] + '-console.txt', errors='replace').read()
    slow = len(re.findall('slow reply to tag 0x00030046', con))
    total = 0
    for r in d['requests']:
        key = '2' if r['setting'] == 'default' else r['setting']
        # the first prompts of b01 were faster, on a colder chip
        cold = key == 'main' and r['tok_s'] > 44.7
        rate = {'main': 45.0 if cold else 44.50, '1': 44.31, '2': 68.25}[key]
        first = {'main': 1341 if cold else 1358, '1': 1364, '2': 881}[key]
        s = round((256 / r['tok_s'] - 256 / rate) / STALL)
        t = round((r['ttft_ms'] - first) / 1000 / STALL)
        total += s + t
        rows.append((f[:-5], r['setting'], r['n'], r['counted'], r['tok_s'], r['ttft_ms'], s, t, r['temp']))
        if r['counted']:
            boots.setdefault(key, {}).setdefault(f[:-5], []).append((r['tok_s'], r['ttft_ms'], s))
    temps = [t for _, t, _ in d['thermal']]
    print(f'{f[:-5]}: load {d["load"][0]} {d["load"][1]} s, {min(temps)}-{max(temps)} C, '
          f'throttle {sorted({w for *_, w in d["thermal"]})}, same text {all(r["same_text"] for r in d["requests"])}, '
          f'delays from the times {total}, slow replies on the console {slow}')
print('\nboot setting n counted tok/s ttft_ms delays_decode delays_first temp')
for r in rows:
    print(*r)
print()
for k, b in boots.items():
    m = [st.mean(x[0] for x in v) for v in b.values()]
    tt = [st.mean(x[1] for x in v) for v in b.values()]
    free = [st.mean([x[0] for x in v if x[2] == 0]) for v in b.values() if any(x[2] == 0 for x in v)]
    n0 = sum(x[2] == 0 for v in b.values() for x in v)
    print(f'{k}: boot means', *(f'{x:.3f}' for x in m), f'-> {st.mean(m):.3f} +- {st.stdev(m):.3f} (n={len(m)}); '
          f'ttft {st.mean(tt):.0f} +- {st.stdev(tt):.0f} ms')
    print(f'   without a delay in the decode: {n0} of {sum(map(len, b.values()))} requests,', *(f'{x:.3f}' for x in free),
          f'-> {st.mean(free):.3f} +- {st.stdev(free):.3f}')
