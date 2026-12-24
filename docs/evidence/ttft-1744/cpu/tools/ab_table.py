#!/usr/bin/env python3
"""Compare boots of ab.sh. usage: ab_table.py A=dir,dir B=dir,dir
Medians and ranges per image and boot; a decode drop counts as real if B's median
is more than 0.2 % under A's and each B boot's median is under each A boot's."""
import re, statistics as st, sys
arms = {a.split('=')[0]: a.split('=')[1].split(',') for a in sys.argv[1:]}
drop = False
for m, ns in (('qwen', (64, 512, 2048)), ('llama', (66, 512, 2048))):
    got = {}
    for arm, dirs in arms.items():
        for d in dirs:
            r = re.findall(r'ttft=(\d+) ms +decode=([\d.]+)', open(f'{d}/{m}-bench.txt', errors='replace').read())
            assert len(r) == 18, (d, m, len(r))
            for i in range(3):
                got.setdefault((arm, i), []).append([(int(a), float(b)) for a, b in r[i * 6:i * 6 + 6]])
    for i, n in enumerate(ns):
        med = {}
        for arm in arms:
            boots = got[arm, i]
            dec = [b for x in boots for _, b in x]
            tt = [a for x in boots for a, _ in x]
            med[arm] = st.median(dec), [st.median(b for _, b in x) for x in boots]
            print(f'{m} {n:4} {arm}: first token {st.median(tt):6.1f} ms [{min(tt)}-{max(tt)}]  decode {med[arm][0]:.3f} '
                  f'[{min(dec):.3f}-{max(dec):.3f}] tok/s, per boot {" ".join(f"{x:.3f}" for x in med[arm][1])}')
        d = 100 * (med['B'][0] / med['A'][0] - 1)
        real = d < -0.2 and max(med['B'][1]) < min(med['A'][1])
        drop |= real
        print(f'{"":13}decode B against A: {d:+.2f} %{"  DROP" if real else ""}')
sys.exit(drop)
