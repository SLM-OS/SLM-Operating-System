#!/usr/bin/env python3
"""check_smcfg.py <serial log> [...]: opcheck times with the shared memory
configuration off and on. Expects 8 opcheck runs in the order of CHECKS.md:
Qwen off, on, off, on, then Llama off, on, off, on. The setting is read from
the lines, not assumed. Exit 0: complete, whatever the verdict. 1: a result was
wrong. 2: runs or lines missing, or in another order."""
import re
import sys

# 64 rows: (off, on) predicted, us. Off: boot B of 66a6f450, or that scaled by K.
CAUSE = {
    ('qwen', 'mm_q'): (107, 80), ('qwen', 'mm_o'): (106, 80),
    ('qwen', 'mm_gate'): (446, 338), ('qwen', 'mm_down_alt'): (624, 394),
    ('llama', 'mm_q'): (137, 104), ('llama', 'mm_o'): (139, 104),
    ('llama', 'mm_gate'): (513, 388), ('llama', 'mm_down_alt'): (548, 362),
}
MEASURED = {k for k in CAUSE if k[1] != 'mm_down_alt'}

runs, last, open_ = [], 0, False
for path in sys.argv[1:]:
    for m in re.finditer(r'\[opcheck\] (\w+) rows=(\d+) ([^:\n]+):[^\n]*?gpu (\d+) us, smcfg (\d+)/(\d+)/(\d+)',
                         open(path, errors='replace').read()):
        op, rows = m[1], int(m[2])
        if not open_ or (op != 'lm_head' and rows < last):
            runs.append({})
            open_ = True
        last = rows
        runs[-1][(op, rows)] = (m[3], int(m[4]), m[5] != '0')
        if op == 'lm_head':
            open_, last = False, 0
if len(runs) != 8:
    sys.exit(print(f'{len(runs)} opcheck runs found, not 8') or 2)
keys = [set(r) for r in runs]
for i, r in enumerate(runs):
    want = i % 2 == 1
    # smcfg-all sets every line; smcfg only launches over 16 KB, so the 64-row Q4_K matmuls.
    is_set = {k for k, v in r.items() if v[2]}
    form = 'off' if not is_set else 'smcfg-all' if len(is_set) == len(r) else 'smcfg'
    if (form != 'off') != want or (want and ('mm_gate', 64) not in is_set):
        sys.exit(print(f'run {i + 1}: setting is {form}, expected {"on" if want else "off"}') or 2)
    print(f'run {i + 1}: {form}, set on {len(is_set)} of {len(r)} lines')
    if keys[i] != keys[i // 4 * 4]:
        sys.exit(print(f'run {i + 1}: lines missing: {sorted(keys[i // 4 * 4] ^ keys[i])}') or 2)

bad, moved, verdicts = 0, [], []
for g, model in enumerate(('qwen', 'llama')):
    r = runs[4 * g:4 * g + 4]
    print(f'{model}: off 1, on 1, off 2, on 2 (us)')
    for k in r[0]:
        wrong = [x[k][0] for x in r if x[k][0] != 'ok']
        bad += len(wrong)
        t = [x[k][1] for x in r]
        off, on = (t[0], t[2]), (t[1], t[3])
        # A change counts when both on runs lie outside both off runs, by over 3 % and 1 us.
        gap = min(off) - max(on) if max(on) < min(off) else max(off) - min(on) if min(on) > max(off) else 0
        real = abs(gap) > max(1, 0.03 * min(off))
        note = ''
        if real:
            note = f'{"FASTER" if gap > 0 else "SLOWER"} {100 * (sum(on) / sum(off) - 1):+.0f} %'
            moved.append((model, *k, note))
        p = CAUSE.get((model, k[0])) if k[1] == 64 else None
        if p:
            v = ('as predicted' if max(on) <= 1.10 * p[1] else
                 'no effect' if min(on) >= 0.95 * min(off) else 'between')
            note += f'  [predicted {p[0]} -> {p[1]}: {v}]'
            if (model, k[0]) in MEASURED:
                verdicts.append(v)
        print(f'  {k[0]:12} rows={k[1]:<2} {t[0]:5} {t[1]:5} {t[2]:5} {t[3]:5}  {" ".join(wrong)} {note}')
print('Changed beyond noise:')
for m in moved:
    print('  %s %s rows=%d: %s' % m)
if len(verdicts) != len(MEASURED):
    sys.exit(print('64-row matmul lines missing') or 2)
print('Verdict:', 'the fields are the cause' if set(verdicts) == {'as predicted'} else
      'the fields are NOT the cause' if set(verdicts) == {'no effect'} else
      'mixed, read the lines: ' + ', '.join(verdicts))
print('results:', f'{bad} WRONG' if bad else 'all ok')
sys.exit(1 if bad else 0)
