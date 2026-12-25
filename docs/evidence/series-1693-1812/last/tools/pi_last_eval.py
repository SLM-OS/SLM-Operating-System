#!/usr/bin/env python3
"""usage: pi_last_eval.py limits <P0 log> <P0 console> | check <P0 log> <P0 console> <P1 log> <P1 console>   (rule: LAST-BOOTS.md)"""
import os; ROOT = os.path.abspath(__file__).split('/docs/evidence/')[0]
import glob, re, sys
W = ROOT + '/docs/evidence/series-1693-1812/pi-5-1/'
bad = 0
def ok(c, s):
    global bad
    bad += not c; print('ok  ' if c else 'FAIL', s)
def load(log, con):
    r = [(int(a), float(b), c, int(d), int(e)) for a, b, c, d, e in re.findall(r'^REQ (\d+) temp=([\d.]+) throttle=(\S+) ttft=(\d+) decode=(\d+)', open(log).read(), re.M)]
    part = re.split(r'usage: poke[^\n]*', open(con, errors='replace').read())
    assert len(r) == 16 and len(part) >= 18, f'{log}: {len(r)} requests, {len(part) - 1} markers'
    ms = [[int(x) for x in re.findall(r'slow reply to tag \S+ (\d+) ms', s)] for s in part[1:17]]
    base = min(x[3] for x in r); out = []
    for (n, temp, thr, t, d), v in zip(r, ms):
        k = round((t - base) / 101); f = min(k, len(v))         # the lines that fell into the first token
        out.append((n, temp, thr, t - sum(v[:f]), d - sum(v[f:]), k <= len(v)))
        print(f'  {n}: {temp} C, throttle {thr}, ttft {t}, decode {d}, slow lines {v} -> {out[-1][3]}, {out[-1][4]}')
    return out
def ref():
    t = set()
    for f in glob.glob(W + '*-measure.log'):
        for b in re.split(r'^>>> \S+ ', open(f, errors='replace').read(), flags=re.M):
            if b.startswith('@prompt') and '[slm] ttft' in b: t.add(b.split('\n', 1)[1].split('[slm] ttft')[0].replace('\r', '').strip())
    return t
STEP, TOP = 17, 52                     # ms at 3 threads, from cpu-par-1170/pi-5-1-27w: see LAST-BOOTS.md
def cold(x):
    """number of requests before the warm step: the first from which every later one is more than STEP ms above the fastest"""
    fd = min(v[4] for v in x); n = len(x)
    while n and x[n - 1][4] - fd > STEP: n -= 1
    return n
def judge(log, x, name):
    fd = min(v[4] for v in x); n = cold(x)
    ok(all(v[2] == '0x0' for v in x) and re.search(r'^END temp=\S+ throttle=0x0', open(log).read(), re.M), f'{name}: throttle word 0x0 at every reading')
    ok(all(v[5] for v in x), f'{name}: no first-token delay without a slow-reply line')
    print(f'{name}: {n} requests before the warm step')
    ok(all(v[4] - fd <= STEP for v in x[:n]), f'{name}: requests before the step all within {STEP} ms ({[v[4] - fd for v in x[:n]]})')
    ok(all(v[4] - fd <= TOP for v in x[n:]), f'{name}: requests after it at most {TOP} ms above ({[v[4] - fd for v in x[n:]]})')
    T = {open(f'{log}.text{n}').read().replace('\r', '').strip() for n in range(1, 17)}
    ok(len(R) == 1 and T == R, f'{name}: 16 texts equal the series\' reply ({len(R)} stored)')
R = ref(); mode = sys.argv[1]; m = load(*sys.argv[2:4]); judge(sys.argv[2], m, 'main')
def states(x):
    """before the step (at least 2 requests) and well after it (the third request after it onwards, at least 4): fastest decode, fastest first token"""
    n = cold(x); o = {}
    for k, v, least in (('before', x[:n], 2), ('after', x[n + 2:], 4)):
        if len(v) >= least: o[k] = (min(y[4] for y in v), min(y[3] for y in v), len(v))
    return o
A = states(m)
for k, (d, t, c) in A.items(): print(f'main, {k} the step ({c} requests): decode {d} ms, first token {t} ms -> at most {d * 1.005:.1f} and {t * 1.01:.1f} ms')
if mode == 'check':
    n = load(*sys.argv[4:6]); judge(sys.argv[4], n, 'new'); B = states(n); both = [k for k in A if k in B]
    ok(both, f'a state that both boots have (main {list(A)}, new {list(B)})')
    for k in both: ok(B[k][0] <= A[k][0] * 1.005 and B[k][1] <= A[k][1] * 1.01, f'new, {k} the step ({B[k][2]} requests): decode {B[k][0]} ms, first token {B[k][1]} ms')
print('FAILED:', bad); sys.exit(bool(bad))
