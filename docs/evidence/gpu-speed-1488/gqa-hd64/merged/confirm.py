#!/usr/bin/env python3
"""confirm.py <dir of the confirmation run (RAW_1488)> <raw/slmos-1.txt of #1711's boot A> <boot A serial logs...>

One speed boot of the merged image (#1710, #1711, #1712): median of runs 2-6
per series against CHECKS.md's bars, every text against 58acead1's (the
baseline's), and the opcheck lines that show which kernels ran: lm_head rows=1
1800 to 2300 us, gqa rows=64 at most 100 us (slm_gqa_w8 took 568 on Llama).
The prediction is printed beside each figure and is not a bar.
Exit 0 when all bars hold, 1 when one does not, 2 when runs are missing."""
import collections
import glob
import json
import re
import statistics as st
import sys

# model, prompt: (better decode of #1710's confirmation and #1711, better first
# token of the two; predicted decode, predicted first token)
REF = {('qwen', 'p1'): (62.59, 68, 62.6, 68), ('qwen', 'L512'): (61.82, 481, 61.8, 481),
       ('qwen', 'L2048'): (58.91, 1973, 58.9, 1973), ('llama', 'p1'): (73.23, 83, 80.1, 76),
       ('llama', 'L512'): (61.65, 459, 79.2, 388), ('llama', 'L2048'): (59.72, 1872, 76.3, 1564)}


def texts(path):
    out, model = collections.defaultdict(set), None
    s = open(path, errors='replace').read()
    for m in re.finditer(r'===== \S+ cmd: (.*?)\n(.*?)===== end', s, re.S):
        if m[1].startswith('slm load'):
            model = 'qwen' if 'qwen' in m[1] else 'llama'
        if m[1].startswith('@prompt:'):
            out[(model, m[1])].add(m[2][:m[2].rfind('[slm] ttft=')])
    return out


runs = collections.defaultdict(list)
for line in open(sys.argv[1] + '/slmos-runs.jsonl'):
    r = json.loads(line)
    if r['run'] > 1:
        runs[(r['cycle'], r['model'], r['prompt'])].append((r['decode_tok_s'], r['prompt_ms']))
bad = 0
for cyc in sorted({k[0] for k in runs}):
    for (model, prompt), (tok, ttft, ptok, pttft) in REF.items():
        v = runs.get((cyc, model, prompt), [])
        if len(v) != 5:
            print(f'boot {cyc} {model} {prompt}: {len(v)} warm runs, not 5')
            sys.exit(2)
        d, t = st.median(x[0] for x in v), st.median(x[1] for x in v)
        for name, ok, got, bar, pred in (('decode', d >= 0.995 * tok, d, f'>= {0.995 * tok:.2f}', ptok),
                                         ('first token', t <= ttft + 1, t, f'<= {ttft + 1}', pttft)):
            bad += not ok
            print(f'boot {cyc} {model:5} {prompt:5} {name:11} {got:8.2f}  bar {bar:9} predicted {pred:<6} {"PASS" if ok else "FAIL"}')
if not runs:
    print('no runs')
    sys.exit(2)
ref = texts(sys.argv[2])
for path in sorted(glob.glob(sys.argv[1] + '/slmos-[0-9]*.txt')):
    new = texts(path)
    if len(ref) != 6 or set(new) != set(ref):
        print(f'{path}: series missing')
        sys.exit(2)
    for k in ref:
        ok = new[k] == ref[k] and len(ref[k]) == 1
        bad += not ok
        print(f'{path.rsplit("/", 1)[1]} text {k[0]} {k[1]}: {"PASS" if ok else "FAIL"}')
heads = [m for p in sys.argv[3:] for m in re.findall(r'\[opcheck\] lm_head rows=1 (\w+):.*?gpu (\d+) us', open(p, errors='replace').read())]
if len(heads) != 2:
    print(f'opcheck lm_head lines: {len(heads)}, not 2')
    sys.exit(2)
for verdict, us in heads:
    ok = verdict == 'ok' and 1800 <= int(us) <= 2300
    bad += not ok
    print(f'opcheck lm_head rows=1 {verdict} {us} us  bar 1800 to 2300 {"PASS" if ok else "FAIL"}')
gqa = [m for p in sys.argv[3:] for m in re.findall(r'\[opcheck\] gqa rows=64 (\w+):.*?gpu (\d+) us', open(p, errors='replace').read())]
if len(gqa) != 2:
    print(f'opcheck gqa rows=64 lines: {len(gqa)}, not 2')
    sys.exit(2)
for verdict, us in gqa:
    ok = verdict == 'ok' and int(us) <= 100
    bad += not ok
    print(f'opcheck gqa rows=64 {verdict} {us} us  bar <= 100 {"PASS" if ok else "FAIL"}')
print('confirm:', 'PASS' if not bad else f'{bad} bars missed')
sys.exit(1 if bad else 0)
