#!/usr/bin/env python3
"""Check the boots of pi5_boot.sh against METHOD-pi5.md.
usage: pi5_check.py REF_DIR BOOT_DIR [WARMUP]          one boot
       pi5_check.py --sides WARMUP A1 A2 -- B1 B2      the measured boots together
REF_DIR: the first boot of image A (the boot itself for that one). WARMUP: requests that
don't count (default 18).
One boot: exit 1 if a text, a token count, the throttle word, the number of requests or the
default-thread request is wrong; the temperature rule and the delays are printed only.
Sides: the rules between boots, then the bars. Exit 0 bars met, 2 no verdict, 3 tell the lead
before any verdict, 4 a bar missed. Run the one-boot check on every boot first."""
import re, sys
from statistics import median, quantiles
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
low = lambda v: quantiles(v, n=4, method='inclusive')[0]
high = lambda v: quantiles(v, n=4, method='inclusive')[2]
pct = lambda a, b: 100 * (a / b - 1)

class Boot:
    def __init__(s, d, w):
        t = read(d, 'bench.txt')
        s.name, s.req = d.rstrip('/').split('/')[-1], requests(t)
        s.temp = [float(x) for x in re.findall(r'SoC temperature: ([\d.]+)', t)]
        if None in s.req or len(s.temp) != len(s.req) + 1 or len(s.req) != w + 12:
            sys.exit(f'FAIL incomplete: {d}: {len(s.req)} requests, {len(s.temp)} temperatures, {w} of them warm-up')
        c = s.req[w:]
        s.ft, s.dec = [q[1] for q in c], [q[2] for q in c]
        dms = [(q[3] - 1) * 1000 / q[2] for q in c]  # decode time from the printed rate
        s.late_ft = [f > low(s.ft) + 50 for f in s.ft]
        s.late_dec = [t > low(dms) + 50 for t in dms]
        s.late = [a or b for a, b in zip(s.late_ft, s.late_dec)]
        # over three quarters delayed: the lower quartile is a delayed value too, and the count is wrong
        s.flooded = low(s.ft) > min(s.ft) + 50 or low(dms) > min(dms) + 50
        s.start = median(s.temp[w:-1])
        first = [q[2] for q in s.req[:5]]
        # (by the medians, which is the rule; by the upper quartiles, which delays don't move)
        s.step = pct(median(s.dec), median(first)), pct(high(s.dec), high(first))
        s.drift = pct(median(s.dec[6:]), median(s.dec[:6])), pct(high(s.dec[6:]), high(s.dec[:6]))
    def show(s):
        print(f'{s.name}: median first token {median(s.ft)} ms, decode {median(s.dec):.3f} tok/s; quartiles {low(s.ft)} ms (lower), {high(s.dec):.3f} tok/s (upper)')
        print(f'  delayed {sum(s.late)} of {len(s.late)} (first token {sum(s.late_ft)}, decode {sum(s.late_dec)}); median start {s.start:.1f} C')
        print(f'  step, counted against the first five: {s.step[0]:+.2f} % (upper quartiles {s.step[1]:+.2f} %); last six against first six: {s.drift[0]:+.2f} % (upper quartiles {s.drift[1]:+.2f} %)')

def sides(w, a, b):
    print('\n'.join(('A ' if x in a else 'B ') + x.name for x in a + b))
    for x in a + b: x.show()
    none, lead = [], []
    past = [[x.step[i] <= -0.7 for x in a + b] for i in (0, 1)]
    if past[0] != past[1]: lead.append('medians and upper quartiles put a boot on different sides of the slowdown')
    elif len(set(past[0])) > 1: none.append('the boots are on different sides of the slowdown')
    for x in a + b:
        over = [abs(v) > 0.5 for v in x.drift]
        if all(over): none.append(f'{x.name}: decode changes by more than 0.5 % inside the counted requests')
        elif any(over): lead.append(f'{x.name}: medians and upper quartiles disagree on a decode change inside the counted requests')
        if x.flooded: none.append(f'{x.name}: too many delays to count them')
    spread = max(x.start for x in a + b) - min(x.start for x in a + b)
    if spread > 3: none.append(f'median temperatures differ by {spread:.1f} C')
    share, late = [], {'first token': [], 'decode': []}
    for n, s in (('A', a), ('B', b)):
        m = sum(len(x.late) for x in s)
        k, f, d = (sum(sum(l) for l in ls) for ls in ([x.late for x in s], [x.late_ft for x in s], [x.late_dec for x in s]))
        share.append(k / m)
        print(f'{n}: {k} of {m} counted requests delayed (first token {f}, decode {d})')
        for what, c in (('first token', f), ('decode', d)):
            late[what].append(c / m)
            if c / m > 0.6: none.append(f'{what}: {n} has more than 60 % delayed')
    # the delays a PR causes: either figure late, so none can hide in the split
    if share[1] - share[0] >= 0.25: lead.append('B has at least 6 in 24 more delayed requests than A')
    use = {what: max(v) > 0.25 for what, v in late.items()}
    miss = {}
    for q in (False, True):
        for what, f, better, limit in (('first token', (low if q else median), -1, 1.0), ('decode', (high if q else median), 1, 0.5)):
            v = lambda x: x.ft if what == 'first token' else x.dec
            fa, fb = (f([y for x in s for y in v(x)]) for s in (a, b))
            d = pct(fb, fa)
            miss[q, what] = -better * d > limit
            all_worse = max(better * f(v(x)) for x in b) < min(better * f(v(x)) for x in a)
            print(f'{"quartile" if q else "median  "} {what}: A {fa:.3f}, B {fb:.3f}, {d:+.2f} % -> ' + (f'MISSED, every B boot worse: {all_worse}' if miss[q, what] else 'met'))
    for what in use:
        print(f'{what}: the bar is applied to the', 'quartile (a side has more than a quarter delayed)' if use[what] else 'median')
        if use[what] and miss[False, what] and not miss[True, what]:
            print(f'NOTE for the PR text: the median {what} misses the bar that the quartile meets')
    for s in none: print('NO VERDICT:', s)
    for s in lead: print('TELL THE LEAD before any verdict:', s)
    if none: return 2
    if lead: return 3
    missed = any(miss[use[what], what] for what in use)
    print('BAR MISSED' if missed else 'bars met')
    return 4 if missed else 0

if sys.argv[1] == '--sides':
    i = sys.argv.index('--')
    W = int(sys.argv[2])
    A, B = ([Boot(d, W) for d in s] for s in (sys.argv[3:i], sys.argv[i + 1:]))
    if len(A) != len(B) or len(A) < 2:
        sys.exit('FAIL two or more boots on each side, the same number')
    sys.exit(sides(W, A, B))

R, N = sys.argv[1:3]
W = int(sys.argv[3]) if len(sys.argv) > 3 else 18
boot, ref = Boot(N, W), requests(read(R, 'bench.txt'))
req, temp = boot.req, boot.temp
if not ref or None in ref:
    sys.exit('FAIL incomplete reference')
words = re.findall(r'Throttling: +(.*)', ''.join(read(N, f) for f in ('start.txt', 'bench.txt', 'end.txt', 'default.txt')))
ok(words and all(w == '0x0 (now: none; since boot: none)' for w in words), f'throttle word 0x0 in all {len(words)} readings')
same = lambda a, b: a[0] == b[0] and a[3:] == b[3:]
ok(all(same(q, ref[0]) for q in req + ref), f'{len(req)} texts and token counts equal the reference ({ref[0][3]} tokens)')
d = read(N, 'default.txt')
two = requests(d)
k = read(N, 'threads.txt').strip()  # main's default, written by pi5_boot.sh
ok(k and f' threads={k} ' in d and len(two) == 1 and two[0] is not None and same(two[0], ref[0]), f'default thread count is {k}, its text and token count equal the reference')
print(' n  start C  first token ms  tok/s')
for i, q in enumerate(req):
    print(f'{i + 1:2}  {temp[i]:7.1f}  {q[1]:14}  {q[2]:.3f}' + ('' if i >= W else '  warm-up') + ('  delayed' if i >= W and boot.late[i - W] else ''))
boot.show()
print('FAILED:', bad)
sys.exit(bool(bad))
