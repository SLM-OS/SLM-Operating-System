#!/usr/bin/env python3
"""Late replies that fall into neither the first-token time nor the decode time of a prompt.

usage: late_outside_times.py <slmos dir>
Calculation only: it changes no rule and no figure. For each prompt: the time from sending it to sending the next command, less the
total that `slm` prints. Unmatched lines on the console should show here as about 101 ms more than the other prompts have."""
import glob
import re
import sys
from datetime import datetime

LINE = re.compile(r'^##### (\S+Z) (.*)$', re.M)
STATS = re.compile(r'\[slm\] ttft=(\d+) ms\s+decode=([\d.]+) tok/s\s+total=(\d+) ms tokens=(\d+)')


def ms(x):
    return datetime.fromisoformat(x.replace('Z', '+00:00')).timestamp() * 1000


for f in sorted(glob.glob(f'{sys.argv[1]}/k*-telnet.txt')):
    boot = re.search(r'/(k\d+)-telnet', f)
    if not boot:
        continue
    p, rest, threads = LINE.split(open(f).read()), [], None
    for i in range(1, len(p) - 1, 3):
        at, cmd, text = p[i:i + 3]
        if cmd.startswith('slm launch') and (m := re.search(r'threads=(\d)', text)):
            threads = m[1]
        m = STATS.search(text)
        if m and i + 3 < len(p):
            rest.append((ms(p[i + 3]) - ms(at) - float(m[3]), threads, at))
    rest.sort(reverse=True)
    far = [r for r in rest if r[0] > 80]
    print(f'{boot[1]}: {len(rest)} prompts, {len(far)} with more than 80 ms outside the total'
          + ''.join(f' ({r[0]:.0f} ms, {r[1]} threads, {r[2]})' for r in far) + f'; largest of the others {rest[len(far)][0]:.0f} ms')
