#!/usr/bin/env python3
"""confirm.py <dir of the confirmation run (RAW_1488)> <decode/slmos-1.txt of PR #1710's evidence> <boot A serial logs...>

One speed boot of the merged image: median of runs 2-6 per series against the
bars of CHECKS.md (decode: 99.5 % of e18750a6; first token: at most 1 ms above #1712's), and every generated text against the e18750a6 boot's.
The serial logs must hold one `[opcheck] lm_head rows=1` line per model, ok and
1800 to 2300 us: slm_mm_q6k_hmma_b1 takes 3600 and 4600, so this shows which
kernel ran.
Exit 0 when all hold, 1 when one does not, 2 when runs are missing."""
import collections
import glob
import json
import re
import statistics as st
import sys

# model, prompt: (tok/s on e18750a6, time to first token in ms on #1712)
REF = {('qwen', 'p1'): (62.29, 70), ('qwen', 'L512'): (61.52, 483), ('qwen', 'L2048'): (58.64, 1973),
       ('llama', 'p1'): (73.06, 86), ('llama', 'L512'): (61.53, 678), ('llama', 'L2048'): (38.64, 5923)}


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
    for (model, prompt), (tok, ttft) in REF.items():
        v = runs.get((cyc, model, prompt), [])
        if len(v) != 5:
            print(f'boot {cyc} {model} {prompt}: {len(v)} warm runs, not 5')
            sys.exit(2)
        d, t = st.median(x[0] for x in v), st.median(x[1] for x in v)
        for name, ok, got, bar in (('decode', d >= 0.995 * tok, d, f'>= {0.995 * tok:.2f}'), ('first token', t <= ttft + 1, t, f'<= {ttft + 1}')):
            bad += not ok
            print(f'boot {cyc} {model:5} {prompt:5} {name:11} {got:8.2f}  bar {bar:9} {"PASS" if ok else "FAIL"}')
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
print('confirm:', 'PASS' if not bad else f'{bad} bars missed')
sys.exit(1 if bad else 0)
