#!/usr/bin/env python3
"""CPU decode check on a Jetson (#1544): D1's SmolLM2 CPU requests (p1, 16
tokens, request 1 discarded), then 256-token requests. usage: jetson_cpu.py <ip> <out.txt>"""
import os
import subprocess
import sys

REPO = os.environ.get('REPO') or os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../..'))
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, out = sys.argv[1:3]
f = open(out, 'w')


def run(sh, c, t=300):
    o = sh.cmd(c, t)
    f.write(o + '\n')
    f.flush()
    for m in p.STATS.finditer(o):
        print(c[:8], c[-4:], m[0], flush=True)
    return o


subprocess.run([sys.executable, f'{REPO}/scripts/tools/slm-xload.py', ip, 'smol',
                os.path.expanduser('~/models/SmolLM2-135M-Instruct.Q4_K_M.gguf'), '--connect-timeout', '60'], check=True)
sh = p.Shell(ip)
for c in ('kernel status', 'cpu', 'ls /boot/models', 'slm list'):
    print(run(sh, c))
LAUNCH = 'slm launch {} --ctx 4096 --sampler greedy --seed 1 --gpu cpu'
run(sh, LAUNCH.format(0))
for n in [16] * 6 + [256] * 2:
    run(sh, 'slm reset 0')
    run(sh, f'@prompt:{p.P1}:{n}')
run(sh, 'slm stats 0 --profile on')
run(sh, 'slm reset 0')
run(sh, f'@prompt:{p.P1}:256')
print(run(sh, 'slm stats 0 --profile on'))
run(sh, 'slm close 0')
sh.close()
print('DONE smol')
