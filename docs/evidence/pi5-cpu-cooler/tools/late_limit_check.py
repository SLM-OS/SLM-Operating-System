#!/usr/bin/env python3
"""Compare the late-reply counts under the rule in force and under a candidate limit. Changes no rule and no figure.

usage: late_limit_check.py <dir>...    each dir holds boots with one image: k<N>-telnet.txt and k<N>-console.txt

In force: a decode belongs to k late replies if it is at most 12 ms + 1.2 % of the base above base + k * 101 ms.
Candidate, for decodes only: 12 ms + 2 % of the base, at most 85 ms (from 89 ms on, k and k + 1 would overlap)."""
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rules  # noqa: E402

if hasattr(rules, 'TAGS'):
    sys.exit('rules.py has both amendments now and this script would count the second tag twice; use late_rates.py or summarize.py')
ALSO = '0x00030004'


def candidate(times, bases):
    n, odd = 0, []
    for g, v in times.items():
        first = g[2] == 'first'
        up = rules.TOL + rules.WARM * bases[g] if first else min(rules.TOL + .02 * bases[g], 85)
        for ms in v:
            k = rules.late(ms, bases[g], up if first else rules.TOL, up)
            n += k or 0
            if k is None:
                odd.append((g[2], round(ms - bases[g], 1)))
    return n, odd


for d in sys.argv[1:]:
    boots = sorted(re.search(r'(k\d+)-telnet', f)[1] for f in glob.glob(f'{d}/k*-telnet.txt') if re.search(r'/k\d+-telnet', f))
    times = {b: rules.prompt_times(open(f'{d}/{b}-telnet.txt').read()) for b in boots}
    bases = rules.smallest(times.values())
    print(d)
    for b in boots:
        try:
            text = open(f'{d}/{b}-console.txt', errors='replace').read()
        except FileNotFoundError:
            print(f'  {b}: no console file')
            continue
        tag, other, gap = rules.console_late(text)
        also = text.split('Debug Shell', 1)[-1].count(f'slow reply to tag {ALSO}, ')
        (n, odd), (m, odd2) = rules.boot_late(times[b], bases), candidate(times[b], bases)
        print(f'  {b}: console {tag} + {also} = {tag + also}, other tags {other - also}, gap {gap}; in force {n}, no fit {odd}; candidate {m}, no fit {odd2}')
