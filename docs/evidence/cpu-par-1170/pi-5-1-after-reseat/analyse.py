#!/usr/bin/env python3
"""Tables of the check series on pi-5-1, from the c*.json and c*-console.txt beside it.

As in ../speed-pi-5-2/analyse.py: a slow mailbox reply delays a prompt by about
0.101 s, and the delays in a request are counted from its times, as the excess
over the fastest usual time of its setting. The base of the 1000-token requests
is not known, so they are not part of that count and are listed apart."""
import glob
import json
import os
import re
import statistics as st
import sys

os.chdir(os.path.dirname(os.path.abspath(sys.argv[0])))
STALL = 0.101
RATE = {'main': 44.94, '1': 44.22, '2': 68.77}
FIRST = {'main': 1340, '1': 1356, '2': 874}
rows, longs, boots = [], [], {}
for f in sorted(glob.glob('c*-*.json')):
    d = json.load(open(f))
    con = open(f[:-5] + '-console.txt', errors='replace').read()
    total = 0
    for r in d['requests']:
        k = r['setting']
        if k.startswith('long'):
            longs.append((f[:-5], k, r['prompt'], r['tokens'], r['stop'], r['tok_s'], r['ttft_ms'], r['total_ms'],
                          r.get('same_text', 'reference'), r['temp']))
            continue
        s = round((256 / r['tok_s'] - 256 / RATE[k]) / STALL)
        t = round((r['ttft_ms'] - FIRST[k]) / 1000 / STALL)
        total += s + t
        rows.append((f[:-5], k, r['n'], r['counted'], r['tok_s'], r['ttft_ms'], s, t, r['temp']))
        if r['counted']:
            boots.setdefault(k, {}).setdefault(f[:-5], []).append((r['tok_s'], r['ttft_ms'], s))
    temps = [t for _, t, _ in d['thermal']]
    print(f'{f[:-5]}: load {d["load"][0]} {d["load"][1]} s, {min(temps)}-{max(temps)} C, '
          f'throttle {sorted({w for *_, w in d["thermal"]})}, '
          f'same text {all(r.get("same_text", True) for r in d["requests"])}, '
          f'delays from the times {total} (without the long request), slow replies on the console '
          f'{len(re.findall("slow reply to tag", con))}, '
          f'ERROR lines {len(re.findall(re.escape("[ERROR]"), con))}, supervisor messages '
          f'{len(re.findall("idle counter frozen|queue drained|software wedge", con))}')
print('\nboot setting n counted tok/s ttft_ms delays_decode delays_first temp')
for r in rows:
    print(*r)
print('\nboot setting prompt tokens stop tok/s ttft_ms total_ms same_text temp')
for r in longs:
    print(*r)
print()
for k, b in boots.items():
    m = [st.mean(x[0] for x in v) for v in b.values()]
    tt = [st.mean(x[1] for x in v) for v in b.values()]
    free = [x[0] for v in b.values() for x in v if x[2] == 0]
    dec = sum(256 / x[0] for v in b.values() for x in v)
    n = sum(x[2] for v in b.values() for x in v)
    print(f'{k}: boot means', *(f'{x:.3f}' for x in m), f'-> {st.mean(m):.3f} +- {st.stdev(m):.3f} (n={len(m)}); '
          f'ttft {st.mean(tt):.0f} +- {st.stdev(tt):.0f} ms')
    print(f'   without a delay in the decode: {len(free)} of {sum(map(len, b.values()))} requests, '
          f'{min(free)}-{max(free)}, mean {st.mean(free):.3f}; delays {n} in {dec:.1f} s of decode, {n / dec:.3f}/s')
