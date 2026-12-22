#!/usr/bin/env python3
"""usage: par_sum.py <capture>: figures of each `poll` run in a par_run.py capture (#1170)."""
import re, sys, statistics as st
t = open(sys.argv[1]).read()
runs = re.split(r'(?=##### \S+ slm launch )', t)[1:]
ref = None
for r in runs:
    k = re.search(r'threads=(\d+) ', r)[1]
    ps = re.findall(r'##### (\S+) @prompt:\S+\n(.*?)\[slm\] ttft=(\d+) ms\s+decode=([\d.]+)[^\n]*total=(\d+) ms tokens=(\d+)', r, re.S)
    ref = ref or ps[0][1]
    ps1 = ps[1:]
    pol = re.findall(r'##### \S+ \[second session\] thermal\n(.*?)slmos>', r, re.S)
    f = lambda rx: [re.search(rx, p)[1] for p in pol]
    if not pol:
        print(f'K={k}: not a `poll` run, skipped')
        continue
    c = lambda l: {x: l.count(x) for x in sorted(set(l))}
    tm = [float(x) for x in f(r'temperature: ([\d.]+)')]
    print(f'K={k} from {ps1[0][0] if ps1 else None} last start {ps1[-1][0] if ps1 else None} n={len(ps1)}')
    if ps1:
        v = [float(p[3]) for p in ps1]
        print('  tok/s', v, 'mean', round(st.mean(v), 2), 'ttft', [int(p[2]) for p in ps1], 'same text', all(p[1] == ref for p in ps))
    print('  throttle', c(f(r'Throttling:\s+(\S+)')), 'MHz', c(f(r'([\d.]+) MHz measured')), 'C', min(tm), max(tm))
    m = re.findall(r'steps    : (\d+) threaded.*?(\d+) us in all.*?loops    : (\d+) shared.*?(\d+) us waiting.*?caller   : (\d+) chunks\n(.*?)slmos', r, re.S)
    for n, us, lo, jo, ca, cp in m:
        if int(n) == 0: continue
        n, us, jo = int(n), int(us), int(jo)
        print(f'  step {us/n/1e3:.2f} ms, join {100*jo/us:.1f} %, caller {ca} chunks')
        for a, b, w, x in re.findall(r'CPU (\d)\s+: (\d+) chunks, (\d+) us working, (\d+) us waiting', cp):
            print(f'    CPU {a}: {b} chunks, {int(w)/int(b):.2f} us each, {int(w)/n/1e3:.2f} ms working and {int(x)/n/1e3:.2f} ms waiting a step')
