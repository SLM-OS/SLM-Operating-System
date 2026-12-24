#!/usr/bin/env python3
"""Jetson: the merge tree's boot against plain main's boot of the same session (LAST-BOOTS.md).
usage: last_eval.py limits <main dir>             print the limits, before the first boot of the merge tree
       last_eval.py check <main dir> <new dir> <kernels dir>
Dirs are boot.sh output; <kernels dir> is docs/evidence/ttft-1744/kernels (stored texts)."""
import glob, json, math, re, statistics as st, sys
ORDER = [(m, p) for m in ('qwen', 'llama') for p in ('p1', 'L512', 'L2048')]
bad = 0


def ok(c, s):
    global bad
    bad += not c; print('ok  ' if c else 'FAIL', s)


def bench(path):
    out = []
    for b in open(path, encoding='utf-8', errors='replace').read().replace('\r', '').split('===== ')[1:]:
        m = re.search(r'\[slm\] ttft=(\d+) ms +decode=([\d.]+)', b)
        if m and 'cmd: slm prompt' in b.split('\n', 1)[0]:
            out.append((re.search(r'/(\w+)\.txt', b)[1], int(m[1]), float(m[2]), b[:m.start()].split('\n', 2)[2]))
    return out


def sweep(d):
    f, t = {}, {}
    for r in map(json.loads, open(f'{d}/sweep.jsonl')):
        if r['kind'] == 'time': f.setdefault((r['model'], r['n']), []).append(r['gpu_ms'])
        else: t[r['model'], r['n']] = r['text']
    return {k: st.median(v) for k, v in f.items()}, t


def limits(d):
    out = {}
    for m, p in ORDER:
        x = [r for r in bench(f'{d}/{m}-bench.txt') if r[0] == p]
        assert len(x) == 3, f'{d}: {len(x)} runs of {m} {p}'
        t, dec = st.median(r[1] for r in x), st.median(r[2] for r in x)
        out[m, p] = (t + max(1, math.ceil(t / 100)), 0.995 * dec, t, dec)
    return out


mode, main = sys.argv[1:3]
L = limits(main)
for (m, p), (t, d, t0, d0) in L.items():
    print(f'{m} {p}: main {t0} ms, {d0} tok/s -> at most {t} ms, at least {d:.2f} tok/s')
if mode == 'limits': sys.exit()
new, k = sys.argv[3:5]
base = [f'{k}/{d}' for d in ('slmos-3/B', 'slmos-3/C', 'slmos-4/D', 'slmos-4/E')]
stored = {(m, r[0]): r[3] for d in base for m in ('qwen', 'llama') for f in glob.glob(f'{d}/{m}-bench.txt') for r in bench(f)}
swept = {}
for d in base: swept.update(sweep(d)[1])
for d, n in ((main, 'main'), (new, 'new')):
    for f in ('start', 'end'):
        ok(re.search(r'mode +fixed, 0 clock changes', open(f'{d}/{f}.txt').read()), f'{n}: clocks fixed ({f})')
    for m, p in ORDER:
        x = [r[3] for r in bench(f'{d}/{m}-bench.txt') if r[0] == p]
        ok(len(x) == 3 and all(t == stored[m, p] for t in x), f'{n} {m} {p}: 3 texts equal the stored one')
    t = sweep(d)[1]
    ok(len(t) == 24 and all(swept.get(q) == v for q, v in t.items()), f'{n}: 24 odd-length texts equal the stored ones')
for (m, p), (t, d, _, _) in L.items():
    x = [r for r in bench(f'{new}/{m}-bench.txt') if r[0] == p]
    a, b = st.median(r[1] for r in x), st.median(r[2] for r in x)
    ok(a <= t and b >= d, f'{m} {p}: {a} ms (at most {t}), {b} tok/s (at least {d:.2f})')
a, b = sweep(main)[0], sweep(new)[0]
ok(set(a) == set(b), f'{len(b)} lengths')
w = max((b[q] - a[q], q) for q in a if q in b)
print('     worst length against main: %+.2f ms GPU at %s (no limit, one boot each)' % w)
print('FAILED:', bad); sys.exit(bool(bad))
