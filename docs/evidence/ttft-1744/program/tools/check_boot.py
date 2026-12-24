#!/usr/bin/env python3
"""The bars of ../METHOD.md. usage: check_boot.py <boot dir>   (compares with ../../kernels)"""
import glob
import json
import os
import re
import statistics as st
import sys

K = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../kernels')
BASE = [f'{K}/{d}' for d in ('slmos-3/B', 'slmos-3/C', 'slmos-4/D', 'slmos-4/E')]
N = sys.argv[1]
bad = 0


def ok(c, s):
    global bad
    bad += not c
    print('ok  ' if c else 'FAIL', s)


def rows(dirs):
    return [json.loads(x) for d in dirs for x in open(d + '/sweep.jsonl')]


def times(rs):
    f = {}
    for r in rs:
        if r['kind'] == 'time':
            f.setdefault((r['model'], r['n']), []).append(r['gpu_ms'])
    return {k: st.median(v) for k, v in f.items()}


def bench(path):
    """[(prompt name, first token, decode, text)] of a *-bench.txt."""
    out = []
    for b in open(path, encoding='utf-8', errors='replace').read().replace('\r', '').split('===== ')[1:]:
        m = re.search(r'\[slm\] ttft=(\d+) ms +decode=([\d.]+)', b)
        if m and 'cmd: slm prompt' in b.split('\n', 1)[0]:
            out.append((re.search(r'/(\w+)\.txt', b)[1], int(m[1]), float(m[2]), b[:m.start()].split('\n', 2)[2]))
    return out


new, old = rows([N]), rows(BASE)
ok(all(r['clocks_ok'] for r in new), 'clocks fixed through the sweep')
for f in ('start', 'end'):
    ok(re.search(r'mode +fixed, 0 clock changes', open(f'{N}/{f}.txt').read()), f'clocks fixed, 0 changes ({f})')
BARS = {'qwen': {'p1': (45, 62.63), 'L512': (248, 61.86), 'L2048': (1012, 58.94)},
        'llama': {'p1': (49, 80.08), 'L512': (181, 79.24), 'L2048': (748, 76.25)}}
for m, bars in BARS.items():
    b, texts = bench(f'{N}/{m}-bench.txt'), {}
    for d in BASE:
        for p in glob.glob(f'{d}/{m}-bench.txt'):
            texts.update({x[0]: x[3] for x in bench(p)})
    for name, (t, d) in bars.items():
        x = [r for r in b if r[0] == name]
        tt, dd = st.median(r[1] for r in x), st.median(r[2] for r in x)
        ok(len(x) == 3 and tt <= t and dd >= 0.995 * d, f'{m} {name}: first token {tt} ms (at most {t}), decode {dd} (at least {0.995 * d:.2f})')
        ok(all(r[3] == texts[name] for r in x), f'{m} {name}: text equals #1811')
a, b = times(old), times(new)
ok(set(a) == set(b), f'{len(b)} lengths')
worst = max((b[k] - a[k], k) for k in a)
ok(worst[0] <= 0.3, 'worst length against #1811: %+.2f ms GPU at %s' % worst)
gains = sorted((b[k] - a[k], k) for k in a if k[1] > 1)
print('     best %+.2f at %s, smallest gain %+.2f at %s' % (*gains[0], *gains[-1]))
x, y = ({(r['model'], r['n']): r['text'] for r in s if r['kind'] == 'text'} for s in (old, new))
diff = [k for k in y if y[k] != x.get(k)]
ok(len(y) == 24 and not diff, f'24 odd-length texts equal #1811: differ {diff}')
print('FAILED:', bad)
sys.exit(bool(bad))
