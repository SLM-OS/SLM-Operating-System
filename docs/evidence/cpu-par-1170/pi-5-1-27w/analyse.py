#!/usr/bin/env python3
"""Tables of the boot series with 1 to 4 threads: analyse.py [--fit <name>]... <name>...

A boot given with --fit helps to find the two times below but is in no table of results.

Two things lengthen a decode, and both are separated here:
- a slow mailbox reply (#1732), a whole number of times about 0.101 s in single requests;
- a slowdown of about 1 % that begins once in a boot and lasts to its end (cause unknown).

The model per setting k has two decode times, fast[k] and slow[k], common to all boots. Per
boot one change point is fitted: requests before it belong to "before", the others to
"after". A request's delays are the whole number of 0.101 s steps that brings it closest to
the time of its own state, so the 1 % step can't be counted as a delay. Requests next to
the change that lie more than 10 ms from the time of their state are "between" and in
neither. fast[k] and slow[k] are medians of the requests of that state, without the two
next to the change on each side, refitted until they stay the same. "Without the delays"
takes only the delays off, never the 1 % step."""
import json
import statistics as st
import sys

D = 101.0       # ms
BETWEEN = 10.0  # ms
args = sys.argv[1:]
fit = [args.pop(i + 1) for i in range(len(args) - 1, -1, -1) if args[i] == '--fit']
names = [a for a in args if a != '--fit']
boots = {n: json.load(open(f'{n}.json')) for n in fit + names}
K = range(1, 5)
req = {}
for n, b in boots.items():
    req[n] = [dict(k=int(r['step']), counted=r['counted'], ms=256000 / r['tok_s'], tok_s=r['tok_s'],
                   ttft=r['ttft_ms'], total=r['total_ms'], start=r['start'], n=r['n'],
                   temp=next(t[2] for t in b['thermal'] if t[1] == f'{r["step"]} threads, request {r["n"]}'))
              for r in b['requests']]


def delays(x, base):
    return max(0, round((x - base) / D))


def rest(x, base):
    return x - base - D * delays(x, base)


fast = {k: min(r['ms'] for rs in req.values() for r in rs if r['k'] == k) for k in K}
slow = {k: fast[k] * 1.011 for k in K}
for _ in range(20):
    old = dict(fast), dict(slow)
    change = {}
    for n, rs in req.items():
        change[n] = min(range(len(rs) + 1), key=lambda c: sum(
            min(abs(rest(r['ms'], (fast if i < c else slow)[r['k']])), 25) for i, r in enumerate(rs)))
    for state, late in ((fast, False), (slow, True)):
        for k in K:
            v = [r['ms'] - D * delays(r['ms'], state[k]) for n, rs in req.items() for i, r in enumerate(rs)
                 if r['k'] == k and (i >= change[n] + 2 if late else i < change[n] - 2 or change[n] == len(rs))]
            if v:
                state[k] = st.median(v)
    if old == (fast, slow):
        break

for n, rs in req.items():
    c = change[n]
    for i, r in enumerate(rs):
        base = (fast if i < c else slow)[r['k']]
        r['state'] = 'before' if i < c else 'after'
        r['delays'] = delays(r['ms'], base)
        r['rest'] = rest(r['ms'], base)
        r['clean'] = 256000 / (r['ms'] - D * r['delays'])
    if c < len(rs):
        for idx in (range(c - 1, -1, -1), range(c, len(rs))):
            for i in idx:
                if abs(rs[i]['rest']) <= BETWEEN:
                    break
                rs[i]['state'] = 'between'
F0 = {k: min(r['ttft'] for rs in req.values() for r in rs if r['k'] == k) for k in K}
for rs in req.values():
    for r in rs:
        r['fdelays'] = delays(r['ttft'], F0[r['k']])
        r['fclean'] = r['ttft'] - D * r['fdelays']


def ms(v, p=2):
    return f'{st.mean(v):.{p}f}' + (f' ± {st.stdev(v):.{p}f}' if len(v) > 1 else '')


def mean(n, k, x, state=None):
    v = [r[x] for r in req[n] if r['k'] == k and r['counted'] and state in (None, r['state'])]
    return st.mean(v) if v else None


print('## Every request\n')
print('decode ms = as measured; rest = distance in ms from the time of its state after the delays are taken off\n')
print('| boot | # | start UTC | threads | counted | decode ms | delays | rest | state | TTFT ms | °C after it |')
print('|---|---:|---|---:|---|---:|---:|---:|---|---:|---:|')
for n, rs in req.items():
    for i, r in enumerate(rs, 1):
        print(f'| {n} | {i} | {r["start"][11:19]} | {r["k"]} | {"yes" if r["counted"] else "no"} | {r["ms"]:.1f} | {r["delays"]} | '
              f'{r["rest"]:+.1f} | {r["state"]} | {r["ttft"]} | {r["temp"]} |')

print('\n## The step\n')
print('| threads | before, ms | after, ms | longer by |')
print('|---:|---:|---:|---:|')
for k in K:
    print(f'| {k} | {fast[k]:.1f} | {slow[k]:.1f} | {slow[k] - fast[k]:.1f} ms, {100 * (slow[k] / fast[k] - 1):.2f} % |')
print('\n| boot | last request before | first request after | between | s from the driver\'s first command |')
print('|---|---:|---:|---|---|')
for n, rs in req.items():
    s = [r['state'] for r in rs]
    if 'after' not in s:
        print(f'| {n} | {len(s)} | none | | |')
        continue
    last = max((i for i, x in enumerate(s, 1) if x == 'before'), default=0)
    first = min(i for i, x in enumerate(s, 1) if x == 'after')
    sec = lambda t: int(t[11:13]) * 3600 + int(t[14:16]) * 60 + int(t[17:19])
    t0 = sec(boots[n]['thermal'][0][0])
    print(f'| {n} | {last} | {first} | {", ".join(str(i) for i in range(last + 1, first)) or "none"} | '
          f'{sec(rs[last - 1]["start"]) - t0} to {sec(rs[first - 1]["start"]) - t0} |')

print('\n## Per boot, all states mixed: tok/s as measured / without the delays\n')
print('| boot | order | 1 | 2 | 3 | 4 | 4-3 as measured | 4-3 without | words | max °C |')
print('|---|---|' + '---:|' * 8)
for n in names:
    b = boots[n]
    print(f'| {n} | {" ".join(b["steps"])} | ' + ' | '.join(f'{mean(n, k, "tok_s"):.2f} / {mean(n, k, "clean"):.2f}' for k in K)
          + f' | {mean(n, 4, "tok_s") - mean(n, 3, "tok_s"):+.2f} | {mean(n, 4, "clean") - mean(n, 3, "clean"):+.2f}'
          + f' | {", ".join(sorted({t[4].split()[0] for t in b["thermal"]}))} | {max(t[2] for t in b["thermal"])} |')

print('\n## Per setting, all states mixed: mean ± sd over the boot means\n')
print('| threads | tok/s as measured | without the delays | TTFT ms | TTFT without | delays | per s | single requests tok/s |')
print('|---:|' + '---:|' * 7)
for k in K:
    rs = [r for n in names for r in req[n] if r['k'] == k and r['counted']]
    d = sum(r['delays'] + r['fdelays'] for r in rs)
    print(f'| {k} | ' + ' | '.join(ms([mean(n, k, x) for n in names], p) for x, p in (('tok_s', 2), ('clean', 2), ('ttft', 0), ('fclean', 0)))
          + f' | {d} | {d / sum(r["total"] / 1000 for r in rs):.3f} | {min(r["tok_s"] for r in rs):.2f}-{max(r["tok_s"] for r in rs):.2f}, '
          f'sd {st.stdev(r["tok_s"] for r in rs):.2f} |')

print('\n## Per setting and state: tok/s, mean ± sd over single timed requests\n')
print('| threads | state | requests | boots | as measured | without the delays | TTFT without the delays, ms |')
print('|---:|---|---:|---|---:|---:|---:|')
for k in K:
    for s in ('before', 'between', 'after'):
        rs = [(n, r) for n in names for r in req[n] if r['k'] == k and r['counted'] and r['state'] == s]
        if rs:
            print(f'| {k} | {s} | {len(rs)} | {" ".join(sorted({n for n, _ in rs}))} | {ms([r["tok_s"] for _, r in rs])} | '
                  f'{ms([r["clean"] for _, r in rs])} | {ms([r["fclean"] for _, r in rs], 0)} |')

print('\n## 4 minus 3 threads, same boot and same state (timed requests)\n')
print('| boot | state | n at 3, 4 | as measured | without the delays | in % |')
print('|---|---|---|---:|---:|---:|')
raw, clean, pct = [], [], []
for n in names:
    for s in ('before', 'after'):
        c = [sum(r['k'] == k and r['counted'] and r['state'] == s for r in req[n]) for k in (3, 4)]
        if all(c):
            raw.append(mean(n, 4, 'tok_s', s) - mean(n, 3, 'tok_s', s))
            clean.append(mean(n, 4, 'clean', s) - mean(n, 3, 'clean', s))
            pct.append(100 * clean[-1] / mean(n, 3, 'clean', s))
            print(f'| {n} | {s} | {c[0]}, {c[1]} | {raw[-1]:+.2f} | {clean[-1]:+.2f} | {pct[-1]:+.2f} |')
print(f'| mean ± sd | | | {ms(raw)} | {ms(clean)} | {ms(pct)} |')
print('\nall texts the reference:', all(r['same_text'] for n in names for r in boots[n]['requests']),
      sum(len(boots[n]['requests']) for n in names), 'requests')
