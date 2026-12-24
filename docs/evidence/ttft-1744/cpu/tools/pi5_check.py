#!/usr/bin/env python3
"""Check one boot of pi5_boot.sh against METHOD-pi5.md.
usage: pi5_check.py REF_DIR BOOT_DIR [WARMUP]
REF_DIR: the first boot of image A (the boot itself for that one). WARMUP: requests that
don't count (default 18). Exit 1 if a text, a token count, the throttle word, the number of
requests or the default-thread request is wrong. The warm rule and the delays are printed only."""
import re, sys
from statistics import median, quantiles
R, N = sys.argv[1:3]
W = int(sys.argv[3]) if len(sys.argv) > 3 else 18
bad = 0
def ok(c, s):
    global bad
    bad += not c
    print('ok  ' if c else 'FAIL', s)
def read(d, f): return open(f'{d}/{f}', errors='replace').read().replace('\r', '')
def requests(t):
    """(text, first token ms, decode tok/s, tokens, stop) of every prompt; None if it has no figures."""
    out = []
    for b in re.findall(r'===== \S+ cmd: slm prompt.*?\n===== end', t, re.S):
        m = re.search(r'\nslm prompt 0[^\n]*\n(.*?)\n?\[slm\] ttft=(\d+) ms +decode=([\d.]+) tok/s.*?tokens=(\d+).*?stop=(\w+)', b, re.S)
        out.append((m[1], int(m[2]), float(m[3]), int(m[4]), m[5]) if m else None)
    return out
bench = read(N, 'bench.txt')
req, ref = requests(bench), requests(read(R, 'bench.txt'))
temp = [float(x) for x in re.findall(r'SoC temperature: ([\d.]+)', bench)]
if not req or None in req or not ref or None in ref or len(temp) != len(req) + 1 or len(req) - W < 12:
    sys.exit(f'FAIL incomplete: {len(req)} requests, {len(temp)} temperatures, {W} of them warm-up')
words = re.findall(r'Throttling: +(.*)', ''.join(read(N, f) for f in ('start.txt', 'bench.txt', 'end.txt', 'default.txt')))
ok(words and all(w == '0x0 (now: none; since boot: none)' for w in words), f'throttle word 0x0 in all {len(words)} readings')
same = lambda a, b: a[0] == b[0] and a[3:] == b[3:]
ok(all(same(q, ref[0]) for q in req + ref), f'{len(req)} texts and token counts equal the reference ({ref[0][3]} tokens)')
d = read(N, 'default.txt')
two = requests(d)
ok(' threads=2 ' in d and len(two) == 1 and two[0] is not None and same(two[0], ref[0]), 'default thread count is 2, its text and token count equal the reference')
c = req[W:]
ft, dec = [q[1] for q in c], [q[2] for q in c]
dms = [(q[3] - 1) * 1000 / q[2] for q in c]  # decode time from the printed rate
low = lambda v: quantiles(v, n=4, method='inclusive')[0]
late = [f > low(ft) + 50 or t > low(dms) + 50 for f, t in zip(ft, dms)]
print(' n  start C  first token ms  tok/s')
for i, q in enumerate(req):
    print(f'{i + 1:2}  {temp[i]:7.1f}  {q[1]:14}  {q[2]:.3f}' + ('' if i >= W else '  warm-up') + ('  delayed' if i >= W and late[i - W] else ''))
print(f'counted: {len(c)}; median first token {median(ft)} ms, decode {median(dec):.3f} tok/s, start {median(temp[W:-1]):.1f} C; delayed {sum(late)}')
print(f'quartiles: first token {low(ft)} ms (lower), decode {quantiles(dec, n=4, method="inclusive")[2]:.3f} tok/s (upper)')
print(f'warm rule: lowest start {min(temp[W:-1]):.1f} C; first six against last six {100 * (median(dec[-6:]) / median(dec[:6]) - 1):+.2f} %')
print(f'step: counted against the first five requests {100 * (median(dec) / median([q[2] for q in req[:5]]) - 1):+.2f} %')
print('FAILED:', bad)
sys.exit(bool(bad))
