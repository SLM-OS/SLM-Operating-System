#!/usr/bin/env python3
"""Check one boot of boot.sh. usage: check_boot.py REF_DIR BOOT_DIR [--checks]
REF_DIR: a boot of #1811 with the same benchmark prompts (texts)."""
import os, re, sys
R, N = sys.argv[1:3]
bad = 0
def ok(c, s):
    global bad
    bad += not c
    print('ok  ' if c else 'FAIL', s)
def read(d, f): return open(f'{d}/{f}', errors='replace').read().replace('\r', '')
def replies(t):
    """The reply of each prompt: between the echoed command and the figures."""
    out = []
    for block in re.findall(r'===== \S+ cmd: @?prompt.*?===== end|===== \S+ cmd: slm prompt.*?===== end', t, re.S):
        body = re.search(r'slm prompt 0[^\n]*\n(.*?)\n\[slm\] ttft', block, re.S)
        out.append(body[1] if body else None)
    return out
for f in ('start', 'end'):
    ok(re.search(r'mode +fixed, 0 clock changes', read(N, f + '.txt')) is not None, f'clocks fixed, 0 changes ({f})')
# First token: below main with #1823 (METHOD-proof.md, the confirming boots). B1, B2 and B1-checks were held
# against 39 / 243 / 1020 and 47 / 185 / 776 ms.
BARS = {'qwen': [(43, 62.29), (242, 61.54), (999, 58.64)], 'llama': [(47, 79.67), (176, 78.83), (732, 75.86)]}
for m in BARS:
    t = read(N, m + '-bench.txt')
    got = re.findall(r'ttft=(\d+) ms +decode=([\d.]+)', t)
    ok(len(got) == 6, f'{m}: 6 benchmark prompts')
    for i, (a, d) in enumerate(got):
        ba, bd = BARS[m][i // 2]
        ok(int(a) <= ba and float(d) >= bd, f'{m} prompt {i // 2 + 1}: first token {a} ms (at most {ba}), {d} tok/s (at least {bd})')
    a, b = replies(read(R, m + '-bench.txt')), replies(t)
    ok(len(a) == 6 and None not in a and a == b, f'{m}: 6 benchmark texts equal the reference')
    if '--checks' in sys.argv:
        ok('PASS' in read(N, m + '-outcheck.txt') and 'FAIL' not in read(N, m + '-outcheck.txt'), f'{m}: outcheck')
        h = read(N, m + '-hang.txt')
        hung = float(re.findall(r'decode=([\d.]+)', h)[0])  # the recovery's message is on the serial console only
        ok(hung < BARS[m][1][1] / 2, f'{m}: the injected hang cost time ({hung} tok/s)')
        ok(replies(h) == b[2:4], f'{m}: both texts after the hang equal the usual one')
        last = re.findall(r'ttft=(\d+) ms +decode=([\d.]+)', h)[-1]
        ok(int(last[0]) <= BARS[m][1][0] and float(last[1]) >= BARS[m][1][1], f'{m}: next prompt {last[0]} ms, {last[1]} tok/s')
print('FAILED:', bad)
sys.exit(bool(bad))
