#!/usr/bin/env python3
"""Check one boot of METHOD-slmos-3.md. usage: check_boot.py MAIN_DIR BOOT_DIR"""
import json, re, statistics as st, sys
M, N = sys.argv[1:3]
bad = []
def ok(c, s):
    print('ok  ' if c else 'FAIL', s)
    if not c: bad.append(s)
def rows(d): return [json.loads(l) for l in open(d + '/sweep.jsonl')]
def times(d):
    f = {}
    for r in rows(d):
        if r['kind'] == 'time': f.setdefault((r['model'], r['n']), []).append(r['gpu_ms'])
    return {k: st.median(v) for k, v in f.items()}
def replies(p):
    t = open(p).read().replace('\r', '')
    return [x.split('slm prompt')[-1] for x in re.findall(r'\n([^\n]*(?:\n(?!\[slm\] ttft|=====)[^\n]*)*)\n\[slm\] ttft', t)]
ok(all(r['clocks_ok'] for r in rows(N)), 'clocks fixed through the sweep')
for f in ('start', 'end'):
    ok(re.search(r'mode +fixed, 0 clock changes', open(f'{N}/{f}.txt').read()) is not None, f'clocks fixed, 0 changes ({f})')
BARS = {'qwen': [(48, 62.29), (271, 61.54), (1106, 58.64)], 'llama': [(53, 79.67), (195, 78.83), (800, 75.86)]}
for m in BARS:
    got = re.findall(r'ttft=(\d+) ms +decode=([\d.]+)', open(f'{N}/{m}-bench.txt').read())
    ok(len(got) == 6, f'{m}: 6 benchmark prompts')
    for i, (t, d) in enumerate(got):
        bt, bd = BARS[m][i // 2]
        ok(int(t) <= bt and float(d) >= bd, f'{m} prompt {i // 2 + 1}: first token {t} ms (at most {bt}), {d} tok/s (at least {bd})')
    ok(replies(f'{M}/{m}-bench.txt') == replies(f'{N}/{m}-bench.txt'), f'{m}: benchmark texts equal main')
a, b = times(M), times(N)
worst = max((b[k] - a[k], k) for k in a)
ok(set(a) == set(b) and worst[0] <= 1, 'slowest against main: %+.2f ms at %s' % worst)
EXP = {('qwen', 137): 92.6, ('qwen', 192): 98, ('qwen', 193): 111, ('llama', 137): 71, ('llama', 192): 75, ('llama', 193): 84}
for k, e in EXP.items(): ok(abs(b[k] - e) <= 3, '%s %.1f ms, expected %.1f' % (k, b[k], e))
def texts(d): return {(r['model'], r['n']): {k: v for k, v in r.items() if 'text' in k or 'sha' in k} for r in rows(d) if r['kind'] == 'text'}
x, y = texts(M), texts(N)
same = [k for k in y if k in x and x[k]['text'] == y[k]['text']]
ok(len(y) == 24 and len(same) == 24, '24 odd-length texts equal main\'s (%d)' % len(same))
print('FAILED: %d' % len(bad)); sys.exit(bool(bad))
