#!/usr/bin/env python3
"""The rules of rules.py on recorded data: boots of 2026-12-24 in ../../pi5-cpu-final and the heat run in ../../cpu-par-1170.

usage: check_rules.py
1. every recorded window, old rules and new; 2. slowdowns added by calculation to the windows that count;
3. late replies by the times and on the console, all tags and TAGS only. Nothing is written."""
import copy
import glob
import importlib.util
import json
import os
import statistics as s

import rules

EV = os.path.abspath(f'{os.path.dirname(os.path.abspath(__file__))}/../..')
spec = importlib.util.spec_from_file_location('old_rules', f'{EV}/pi5-cpu-final/tools/rules.py')
old = importlib.util.module_from_spec(spec)
spec.loader.exec_module(old)


def load(f):
    return [json.loads(x) for x in open(f)]


def spread(rows):
    d = [rules.decode(r) for r in rules.window(rows)]
    return f'{(s.mean(d) / rules.base(rows) - 1) * 100:+.2f} %, slowest {(max(d) / rules.base(rows) - 1) * 100:+.2f} %'


wins = {}
for f in sorted(glob.glob(f'{EV}/pi5-cpu-final/llama/c*-t*.jsonl') + glob.glob(f'{EV}/pi5-cpu-final/slmos/k*-t*.jsonl')):
    if load(f)[-1]['kind'] == 'window':
        wins[os.path.basename(f)[:-6]] = load(f)

# 4 threads on pi-5-1 (SLM-OS): the heat run cut into windows of 70 s, each with 5 requests before it
heat = [r for r in json.load(open(f'{EV}/cpu-par-1170/pi-5-1-27w/cd1.json'))['requests'] if r['step'] == 'heat']


def cut(first, n=19):
    rows = []
    for i, r in enumerate(heat[first - rules.TAIL:first + n]):
        if i == rules.TAIL:
            rows.append(dict(kind='reading', when='before window', temp=r['temp']))
        rows.append(dict(kind='request', phase='heat' if i < rules.TAIL else 'window', n=i, decode_ms=255000 / r['tok_s']))
        if i >= rules.TAIL:
            rows.append(dict(kind='reading', when=f'after {i}', temp=r['temp']))
    return rows


for i in range(24, len(heat) - 19, 19):
    wins[f'cd1-4 from {i}'] = cut(i)

print('1. Recorded windows. "Over the level": the window\'s mean and its slowest request against the base, late replies taken off')
passed = {}
for name, rows in wins.items():
    if name[0] != 'c' or name.startswith('cd1'):
        rules.mark_late(rows)
    was = old.throttled(rows) or (None if name.startswith('cd1') else old.void(rows))
    verdict, why = rules.judge(rows)
    print(f'  {name:14} base {rules.base(rows):7.1f} ms, {spread(rows)}; old: {was or "counts"}; new: {f"{verdict}: {why}" if verdict else "counts"}')
    if not verdict:
        passed[name] = rows
print('  onset of the #1837 step in the heat run, windows starting at its requests 6 to 13:',
      ', '.join(str(rules.judge(x)[0]) for x in ((rules.mark_late(y), y)[1] for y in map(cut, range(5, 13)))))

print('\n2. Slowdown added to every request from the n-th of the window on: windows caught, of those that count')
print('   Old rule with the temperatures raised by 15 C, because it asks for 75 C; new rule as recorded and raised')
one = {n: r for n, r in passed.items() if n.endswith('-t1')}
four = {n: r for n, r in passed.items() if n.startswith('cd1')}


def slowed(rows, start, factor, ramp=False, warmer=0.0):
    rows = copy.deepcopy(rows)
    q = rules.window(rows)
    for r in rows:
        if r['kind'] == 'reading':
            r['temp'] += warmer
    for i, r in enumerate(q):
        if i + 1 >= start:
            f = factor * ((i + 2 - start) / (len(q) + 1 - start) if ramp else 1)
            r['decode_free_ms'] = rules.decode(r) * (1 + f)
    return rows


for label, group in (('1 thread', one), ('4 threads, pi-5-1', four)):
    for ramp in (False, True):
        for start in (1, 2, 4, 6):
            line = []
            for pct in (0.5, 0.8, 1.1, 1.5, 2.5):
                x = [slowed(r, start, pct / 100, ramp) for r in group.values()]
                hot = [slowed(r, start, pct / 100, ramp, 15) for r in group.values()]
                line.append(f'{pct} %: old {sum(bool(old.throttled(r)) for r in hot)}, new {sum(bool(rules.judge(r)[0]) for r in x)}'
                            f' ({sum(rules.judge(r)[0] == "throttled" for r in hot)} as throttled when hot)')
            print(f'  {label}, {"rising to the end" if ramp else "in one step"}, from request {start}, of {len(group)}: ' + '; '.join(line))
print('  largest shift of the decode mean in a window that still counts:')
for label, group in (('1 thread', one), ('4 threads, pi-5-1', four)):
    worst = (0, None)
    for name, rows in group.items():
        for start in range(1, 20):
            for ramp in (False, True):
                for pct in [x / 20 for x in range(1, 101)]:
                    x = slowed(rows, start, pct / 100, ramp)
                    if start > len(rules.window(rows)) or rules.judge(x)[0]:
                        continue
                    m = s.mean(map(rules.decode, rules.window(x))) / s.mean(map(rules.decode, rules.window(rows))) - 1
                    worst = max(worst, (m, f'{name}, from request {start}, {pct} %{", rising" if ramp else ""}'))
    print(f'    {label}: {worst[0] * 100:.2f} % ({worst[1]})')

print('\n3. Late replies of k1 to k6')
tel = {f'k{i}': rules.prompt_times(open(f'{EV}/pi5-cpu-final/slmos/k{i}-telnet.txt').read()) for i in range(1, 7)}
bases = rules.smallest(tel.values())
for k, t in tel.items():
    n, odd = rules.boot_late(t, bases)
    con = open(f'{EV}/pi5-cpu-final/slmos/{k}-console.txt').read()
    tag, other, gap = rules.console_late(con)
    took = [r['took_ms'] for f in glob.glob(f'{EV}/pi5-cpu-final/slmos/{k}-*.jsonl') for r in load(f) if 'took_ms' in r]
    print(f'  {k}: by the times {n}; on the console {old.console_late(con)[0]} with all tags, {tag} for {" and ".join(rules.TAGS)}, {other} for others; gap: {gap}; '
          f'{sum(x > 90 for x in took)} of {len(took)} readings took over 90 ms; '
          f'{"confirmed" if n == tag and not odd and not gap else "not confirmed"}')

print('  ten boots of 2026-12-22 (cpu-par-1170/speed-pi-5-2), by the times / on the console, others:')
sets = {}
for f in sorted(glob.glob(f'{EV}/cpu-par-1170/speed-pi-5-2/*-telnet.txt')):
    sets.setdefault('main' in f, {})[os.path.basename(f)[:3]] = (rules.prompt_times(open(f).read()),
                                                                open(f.replace('-telnet', '-console'), errors='replace').read())
for boots in sets.values():
    bases = rules.smallest(t for t, _ in boots.values())
    for boot, (t, con) in boots.items():
        (n, odd), (tag, other, gap) = rules.boot_late(t, bases), rules.console_late(con)
        print(f'    {boot}: {n} / {tag}, {other}; {"confirmed" if n == tag and not odd and not gap else "not confirmed"}')
