#!/usr/bin/env python3
"""Bars of CHECKS.md for #1715.

    check_1715.py opcheck <serial log of boot B, one or more files>
    check_1715.py speed <dir with slmos-runs.jsonl>

opcheck: matmul times at 9, 63 and 64 rows, Qwen's opcheck first, then Llama's.
Says per tensor whether an SM ran two CTAs at once.
speed: median of runs 2-6 of every boot against the bars.
Exit 0 when all bars hold, 1 when one does not, 2 when lines or runs are missing."""
import collections
import json
import re
import statistics as st
import sys

# (model, tensor): type, before (SLM-OS, slm_mm_*_bs, b8727e3e) at 9, 63, 64 rows,
# predicted at 64 rows (JetPack median), two-CTA limit (1.10 x predicted),
# estimated least time with one CTA per SM. None: 1 CTA per SM in any case.
OPS = {
    ('qwen', 'mm_q'): ('Q4_K', (102, 107, 107), 80, 88, 101),
    ('qwen', 'mm_o'): ('Q4_K', (101, 107, 107), 80, 88, 101),
    ('qwen', 'mm_gate'): ('Q4_K', (474, 500, 501), 338, 372, 454),
    ('qwen', 'mm_down'): ('Q6_K', (800, 860, 864), 708, 778, 1065),
    ('llama', 'mm_q'): ('Q4_K', (228, 240, 240), 104, 115, 135),
    ('llama', 'mm_o'): ('Q4_K', (228, 239, 240), 104, 115, 135),
    ('llama', 'mm_gate'): ('Q4_K', (616, 652, 631), 388, 426, 538),
    ('llama', 'mm_down'): ('Q6_K', (1261, 1344, 1349), 624, 687, 974),
    ('llama', 'mm_k'): ('Q4_K', (101, 109, 108), 67, 74, None),
}
# (model, prompt): decode bar, before, first-token bar, before, predicted low, high
SPEED = {
    ('qwen', 'p1'): (62.29, 62.60, 60, 68, 53, 53),
    ('qwen', 'L512'): (61.54, 61.85, 421, 481, 361, 361),
    ('qwen', 'L2048'): (58.64, 58.93, 1732, 1972, 1492, 1492),
    ('llama', 'p1'): (79.67, 80.07, 66, 76, 53, 56),
    ('llama', 'L512'): (78.83, 79.23, 307, 387, 203, 227),
    ('llama', 'L2048'): (75.86, 76.24, 1260, 1579, 843, 939),
}


def opcheck(paths):
    got, model, last = {}, 0, 0
    for path in paths:
        for m in re.finditer(r'\[opcheck\] (\w+) rows=(\d+) (\w+):[^\n]*?gpu (\d+) us',
                             open(path, errors='replace').read()):
            rows = int(m[2])
            if m[1] == 'lm_head':       # printed last, at one row
                continue
            if rows < last:
                model += 1
            last = rows
            if model < 2:
                got[(('qwen', 'llama')[model], m[1], rows)] = (m[3], int(m[4]))
    if model != 1:
        print(f'{model + 1} opcheck runs found, not 2')
        return 2
    bad = 0
    for (mod, op), (typ, before, pred, two, one) in OPS.items():
        for rows, old in zip((9, 63, 64), before):
            if (mod, op, rows) not in got:
                print(f'{mod} {op} rows={rows}: no line')
                return 2
            verdict, us = got[(mod, op, rows)]
            ok = verdict == 'ok' and us < old
            bad += not ok
            print(f'{mod:5} {op:7} {typ} rows={rows:<2} {verdict} {us:5} us, before {old:5}: {"PASS" if ok else "FAIL"}')
        if us <= two:
            say = 'as under JetPack' + ('' if one is None else ': two CTAs per SM')
        elif us >= 0.95 * before[2]:
            say = 'NOT as under JetPack: the time of _bs, so look for the fallback line first'
        elif one is not None and us >= one:
            say = f'NOT as under JetPack: one CTA per SM fits (at least about {one} us)'
        else:
            say = 'NOT as under JetPack, cause open'
        bad += us > two
        print(f'      64 rows: predicted {pred}, limit {two}: {say}')
    return 1 if bad else 0


def speed(folder):
    runs = collections.defaultdict(list)
    for line in open(folder + '/slmos-runs.jsonl'):
        r = json.loads(line)
        if r['run'] > 1:
            runs[(r['cycle'], r['model'], r['prompt'])].append((r['decode_tok_s'], r['prompt_ms']))
    if not runs:
        print('no runs')
        return 2
    bad = 0
    for cyc in sorted({k[0] for k in runs}):
        for (mod, prompt), (dbar, dold, tbar, told, lo, hi) in SPEED.items():
            v = runs.get((cyc, mod, prompt), [])
            if len(v) != 5:
                print(f'boot {cyc} {mod} {prompt}: {len(v)} warm runs, not 5')
                return 2
            d, t = st.median(x[0] for x in v), st.median(x[1] for x in v)
            bad += (d < dbar) + (t > tbar)
            near = '' if 0.95 * lo <= t <= 1.05 * hi else ' (more than 5 % off the prediction: explain)'
            print(f'boot {cyc} {mod:5} {prompt:5} decode {d:6.2f}, bar {dbar}, before {dold}: {"PASS" if d >= dbar else "FAIL"}')
            print(f'boot {cyc} {mod:5} {prompt:5} first token {t:6.0f} ms, bar {tbar}, before {told}, '
                  f'predicted {lo}-{hi}: {"PASS" if t <= tbar else "FAIL"}{near}')
    return 1 if bad else 0


if len(sys.argv) < 3 or sys.argv[1] not in ('opcheck', 'speed'):
    sys.exit(__doc__)
rc = opcheck(sys.argv[2:]) if sys.argv[1] == 'opcheck' else speed(sys.argv[2])
print(f'check_1715 {sys.argv[1]}:', {0: 'PASS', 1: 'FAIL', 2: 'INCOMPLETE'}[rc])
sys.exit(rc)
