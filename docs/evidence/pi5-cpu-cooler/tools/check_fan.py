#!/usr/bin/env python3
"""Was the fan at full speed in a Pi OS boot, from the first idle window on?

usage: check_fan.py <folder> <boot> [<lowest rpm>]      (default 7900: full speed minus about 5 %)
<boot>-t*.jsonl and <boot>-p*.jsonl (board_loop.py) hold speed and PWM at every reading: PWM must be 255.
<boot>-state.txt holds the speed only. Exit code 1: the boot is void."""
import glob
import json
import re
import sys

d, boot = sys.argv[1:3]
low = int(sys.argv[3]) if len(sys.argv) > 3 else 7900
bad, rpms, n = [], [], 0
for f in sorted(glob.glob(f'{d}/{boot}-[tp]*.jsonl')):
    for r in map(json.loads, open(f)):
        if r['kind'] != 'reading':
            continue
        n += 1
        v = r['fan_rpm_pwm']
        rpms.append(int(v[0]) if v else 0)
        if len(v) != 2 or v[1] != '255' or int(v[0]) < low:
            bad.append(f'{f.rsplit("/", 1)[-1]} {r["when"]}: {v}')
states = re.findall(r'##### (\S+) (.*)\n(?:.*\n)*?fan (\d*)', open(f'{d}/{boot}-state.txt').read())
for at, tag, rpm in states:
    if tag == 'boot':  # before the first idle window
        continue
    rpms.append(int(rpm or 0))
    if int(rpm or 0) < low:
        bad.append(f'state {at} {tag}: {rpm or "none"} rpm')
print(f'{boot}: {n} readings with PWM, {len(states)} state readings, '
      f'{min(rpms, default=0)} to {max(rpms, default=0)} rpm' + ('' if not bad else f': {len(bad)} BAD'))
print('\n'.join(bad[:10]))
sys.exit(bool(bad) or not n)
