#!/usr/bin/env python3
"""Extra checks for the merged #1715 image; check_1715.py keeps the bars.

    check_merged.py smcfg <serial log(s) of Qwen's opcheck, then Llama's>
    check_merged.py speed <dir with slmos-runs.jsonl>

smcfg: 17/34/42 on exactly the slm_mm_q4k_hmma_ahead launches, 0/0/0 elsewhere.
speed: first token within 2 % (1 ms at p1) of the unmerged 4715629d.
Exit 0 pass, 1 fail, 2 lines or runs missing."""
import collections
import json
import re
import statistics as st
import sys

AHEAD = ({'mm_q', 'mm_o', 'mm_gate', 'mm_down_alt'},
         {'mm_q', 'mm_o', 'mm_gate', 'mm_down_alt', 'mm_k'})
REF = {('qwen', 'p1'): 55, ('qwen', 'L512'): 374, ('qwen', 'L2048'): 1545,
       ('llama', 'p1'): 56, ('llama', 'L512'): 226, ('llama', 'L2048'): 936}


def smcfg(paths):
    text = '\n'.join(open(p, errors='replace').read() for p in paths)
    model, last, seen, bad = 0, 0, set(), 0
    for m in re.finditer(r'\[opcheck\] (\w+) rows=(\d+) (\w+):[^\n]*?smcfg (\d+/\d+/\d+)', text):
        op, rows = m[1], int(m[2])
        if op != 'lm_head':
            if rows < last:
                model += 1
            last = rows
        if model > 1:
            break
        ahead = op in AHEAD[model] and 9 <= rows <= 64
        want = '17/34/42' if ahead else '0/0/0'
        if ahead:
            seen.add((model, op, rows))
        if m[4] != want:
            bad += 1
            print(f'{("qwen", "llama")[model]} {op} rows={rows}: smcfg {m[4]}, want {want}')
    need = {(i, o, r) for i in (0, 1) for o in AHEAD[i] for r in (9, 63, 64)}
    for miss in sorted(need - seen):
        print('no line:', miss)
    if model != 1 or need - seen:
        return 2
    print(f'{len(seen)} lines with 17/34/42 expected, {bad} wrong in all')
    return 1 if bad else 0


def speed(folder):
    runs = collections.defaultdict(list)
    for line in open(folder + '/slmos-runs.jsonl'):
        r = json.loads(line)
        if r['run'] > 1:
            runs[(r['cycle'], r['model'], r['prompt'])].append(r['prompt_ms'])
    if not runs:
        return 2
    bad = 0
    for cyc in sorted({k[0] for k in runs}):
        for key, ref in REF.items():
            v = runs.get((cyc, *key), [])
            if len(v) != 5:
                print(cyc, key, len(v), 'warm runs, not 5')
                return 2
            t = st.median(v)
            ok = abs(t - ref) <= max(1.0, 0.02 * ref)
            bad += not ok
            print(f'boot {cyc} {key[0]:5} {key[1]:5} {t:6.0f} ms, 4715629d {ref}: '
                  f'{"PASS" if ok else "more than 2 % off: report"}')
    return 1 if bad else 0


if len(sys.argv) < 3 or sys.argv[1] not in ('smcfg', 'speed'):
    sys.exit(__doc__)
rc = smcfg(sys.argv[2:]) if sys.argv[1] == 'smcfg' else speed(sys.argv[2])
print(f'check_merged {sys.argv[1]}:', {0: 'PASS', 1: 'FAIL', 2: 'INCOMPLETE'}[rc])
sys.exit(rc)
