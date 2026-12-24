#!/usr/bin/env python3
"""Self-test of pi5_check.py --sides on made-up boots; no board. usage: python3 pi5_check_test.py
Every case gives the exit code and a text the checker must print. The numbers are invented."""
import os, subprocess, sys, tempfile
CHECK = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'pi5_check.py')
R = range

def boot(d, late=(), slow=(), ft=1340, dec=44.9, drop=0.989, temp=44, at=8):
    """late / slow: counted requests (0 to 11) with a late first token / a delayed decode.
    at: the request at which decode drops to `drop` of its speed (the step)."""
    os.makedirs(d)
    t = ''
    for i in R(30):
        f, r = ft + 103 * (i - 18 in late), dec * (drop if i >= at else 1)
        if i - 18 in slow: r = 127 / (127 / r + 0.1)
        t += f'===== T cmd: thermal\nthermal\nSoC temperature: {temp} C\nslmos> \n===== end (1 B)\n'
        t += (f'===== T cmd: slm prompt 0 x\nslm prompt 0 "x"\nVirtual\n[slm] ttft={f} ms  decode={r:.3f} tok/s'
              '  total=1 ms tokens=128 bytes=2 stop=max\nslmos> \n===== end (1 B)\n')
    with open(d + '/bench.txt', 'w') as f: f.write(t + f'SoC temperature: {temp} C\n')

def late(*n): return [dict(late=R(k)) for k in n]
two = [{}, {}]
even, odd, eight, seven = R(0, 12, 2), R(1, 12, 2), (0, 1, 3, 4, 6, 7, 9, 10), (0, 1, 3, 4, 6, 7, 9)
CASES = [  # name, exit code, text, A's boots, B's boots
    ('clean', 0, 'bars met', two, two),
    ('3 and 6 of 24 late: medians', 0, 'first token: the bar is applied to the median', late(3, 0), late(3, 3)),
    ('10 of 24 late: quartile', 0, 'first token: the bar is applied to the quartile', late(5, 5), late(5, 5)),
    ('late first tokens leave decode on its median', 0, 'decode: the bar is applied to the median', late(5, 5), late(5, 5)),
    ('2a: B over 60 %', 2, 'first token: B has more than 60 % delayed', late(7, 7), late(8, 7)),
    ('2a: A over 60 %', 2, 'first token: A has more than 60 % delayed', late(8, 7), late(7, 7)),
    ('2a: 14 of 24 is under 60 %', 0, 'B: 14 of 24', late(7, 7), late(7, 7)),
    ('2a: decode over 60 %', 2, 'decode: B has more than 60 % delayed', [dict(slow=seven)] * 2, [dict(slow=eight), dict(slow=seven)]),
    ('2a: all late in one figure or the other, each at half', 0, 'B: 24 of 24 counted requests delayed (first token 12, decode 12)',
     [dict(late=even, slow=odd)] * 2, [dict(late=even, slow=odd)] * 2),
    ('2b: B has 6 more', 3, 'at least 6 in 24 more', late(2, 0), late(4, 4)),
    ('2b: B has 5 more', 0, 'bars met', late(2, 0), late(4, 3)),
    ('2b: A has 6 more', 0, 'bars met', late(4, 4), late(2, 0)),
    ('2b: 6 more delayed decodes', 3, 'at least 6 in 24 more', two, [dict(slow=R(3))] * 2),
    ('2b: 3 more in each figure', 3, 'B: 6 of 24 counted requests delayed (first token 3, decode 3)', two, [dict(late=R(3)), dict(slow=R(3))]),
    ('2b: three boots, 9 of 36 more', 3, 'at least 6 in 24 more', [{}] * 3, late(3, 3, 3)),
    ('2b: three boots, 8 of 36 more', 0, 'bars met', [{}] * 3, late(3, 3, 2)),
    ('median misses, quartile meets', 0, 'NOTE for the PR text: the median first token', late(5, 4), late(7, 7)),
    ('over three quarters late in one boot', 2, 'too many delays to count', two, late(11, 0)),
    ('different sides of the step', 2, 'different sides of the slowdown', two, [dict(drop=1), {}]),
    ('no step in any boot', 0, 'bars met', [dict(drop=1)] * 2, [dict(drop=1)] * 2),
    ('step inside the counted requests', 2, 'inside the counted', two, [dict(at=24), {}]),
    ('temperatures', 2, 'differ by 4.0 C', two, [dict(temp=48), {}]),
    ('decode slower', 4, 'MISSED, every B boot worse: True', two, [dict(dec=44.5)] * 2),
    ('first token slower', 4, 'BAR MISSED', two, [dict(ft=1370)] * 2),
    ('first token slower and delayed', 4, 'quartile first token: A 1340.000, B 1370.000', late(5, 5), [dict(late=R(5), ft=1370)] * 2),
]
bad = 0
with tempfile.TemporaryDirectory() as top:
    for n, (name, code, text, *both) in enumerate(CASES):
        dirs = [[f'{top}/{n}/{s}{i + 1}' for i in R(len(boots))] for s, boots in zip('AB', both)]
        for ds, boots in zip(dirs, both):
            for d, b in zip(ds, boots): boot(d, **b)
        p = subprocess.run([sys.executable, '-B', CHECK, '--sides', '18', *dirs[0], '--', *dirs[1]], capture_output=True, text=True)
        good = p.returncode == code and text in p.stdout
        bad += not good
        print('ok  ' if good else 'FAIL', f'{name}: exit {p.returncode}')
        if not good: print(p.stdout, p.stderr)
print(f'{len(CASES)} cases, failed: {bad}')
sys.exit(bool(bad))
