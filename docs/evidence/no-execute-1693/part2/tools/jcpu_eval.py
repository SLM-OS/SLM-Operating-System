#!/usr/bin/env python3
"""usage: jcpu_eval.py limits <J0 dir> | check <J0 dir> <J1 dir> <J1 console>     rule: LAST-BOOTS.md"""
import math, re, statistics as st, sys
bad = 0; T = (1, 2, 4, 6)
def ok(c, s):
    global bad
    bad += not c; print('ok  ' if c else 'FAIL', s)
def txt(d, n): return open(f'{d}/{n}.txt').read().replace('\r', '').split('\n', 1)[1].strip()      # without the echoed command
def load(d):
    s = open(f'{d}/cpu.log').read(); r = {k: [(int(a), float(b)) for a, b in re.findall(rf'^req threads={k} .*ttft=(\d+) decode=([\d.]+)', s, re.M)] for k in T}
    assert all(len(v) == 3 for v in r.values()) and s.rstrip().endswith('done'), d
    return s, r
def lim(v):
    f, d = [x[0] for x in v], [x[1] for x in v]; a, b = st.median(f), st.median(d)
    return a, b, a + max(1, math.ceil(a / 100), max(f) - min(f)), b - max(0.005 * b, max(d) - min(d))
def judge(d, s, name):
    for k in T: ok(all(txt(d, f'req-{k}-{i}') == R for i in (1, 2, 3)) and txt(d, f'warm-{k}-0') == R, f'{name}, {k} threads: 4 texts equal the reference')
    for k, l in re.findall(r'^POOL (\w+) (.*)', s, re.M):
        n = int(k.rstrip('b')); c = re.findall(r'CPU (\d+) : (\d+) chunks', l); steps = int(re.search(r'(\d+) threaded', l)[1])
        good = 'lost CPUs' not in l and ' 0 redone' in l and ' 0 failed' in l and ' 0 pools reclaimed' in l and '0 found the pool taken' in l
        ok(good and (steps == 0 and not c if n == 1 else steps > 0 and len([x for x in c if int(x[1]) > 0]) >= n - 1),
           f'{name}, {k}: {steps} threaded steps, chunks on CPUs ' + (', '.join(f'{x[0]} ({x[1]})' for x in c) or 'none but the caller'))
    for t, on, ticks, smp in re.findall(r'^ALIVE (\w+) online=(\d+) ticks=\[(.*?)\] smp_done=(\d+)', s, re.M):
        ok(on == '6' and smp == '5' and len(ticks.split(',')) == 6 and all(int(x) > 0 for x in ticks.split(',')), f'{name} {t}: {on} CPUs online, ticks in 2 s {ticks}, bench smp {smp} of 5')
    ok(len(re.findall(r'^ALIVE ', s, re.M)) == 2, f'{name}: both liveness checks there')
    c = re.findall(r'mode +fixed, (\d+) clock change', s); ok(len(c) >= 2 and set(c) == {'0'}, f'{name}: clocks fixed, changes {c}')
m, a = load(sys.argv[2]); R = txt(sys.argv[2], 'req-1-1'); judge(sys.argv[2], m, 'main')
for k in T: print('main, %d threads: first token %d ms, decode %.3f tok/s -> at most %d ms, at least %.3f tok/s' % ((k,) + lim(a[k])))
if sys.argv[1] == 'check':
    n, b = load(sys.argv[3]); judge(sys.argv[3], n, 'new')
    for k in T:
        x, y = st.median(v[0] for v in b[k]), st.median(v[1] for v in b[k]); _, _, f, d = lim(a[k]); ok(x <= f and y >= d, f'new, {k} threads: {x} ms (at most {f}), {y} tok/s (at least {d:.3f})')
    con = re.sub(r'\A\[Captured [^\n]*\n', '', open(sys.argv[4], errors='replace').read()); e = con.count("Task 'hello' exiting with code 0"); h = re.findall(r'^HELLO threads=(\d) commands=(\d+) started=(\d+)', n, re.M)
    for k in (4, 6) if h else (): ok(txt(sys.argv[3], f'beside-{k}-1') == R, f'new, {k} threads beside user programs: text equal')
    ok(not h or len(h) == 2 and all(x[1] == x[2] for x in h) and e == sum(int(x[2]) for x in h), f'new: user programs {h}, {e} exits with code 0 on the console')
    ok(not re.search(r'\[ERROR\]|\[FAIL\]|PANIC|FAULT|Unhandled', con), 'new: no error line on the console')
print('FAILED:', bad); sys.exit(bool(bad))
