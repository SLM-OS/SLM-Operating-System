#!/usr/bin/env python3
"""GPU program against the CPU path on one boot (#1544): `slm outcheck` on
Qwen2.5-1.5B after jetson_qwen.py. usage: jetson_outcheck.py <ip> <out.txt>"""
import os
import sys

REPO = os.environ.get('REPO') or os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../..'))
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

sh = p.Shell(sys.argv[1])
with open(sys.argv[2], 'w') as f:
    for c in ('kernel status', 'slm close 0', 'slm launch 1 --ctx 4096 --sampler greedy --seed 1 --gpu on',
              f'@prompt:{p.P1}:64', 'slm outcheck 1'):
        o = sh.cmd(c, 100)
        f.write(o + '\n')
        print(o[-700:], flush=True)
sh.close()
