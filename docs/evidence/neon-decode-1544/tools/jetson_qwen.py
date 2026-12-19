#!/usr/bin/env python3
"""Qwen2.5-1.5B CPU decode on a Jetson (#1544), model from the NVMe ESP: p1,
16 tokens, request 1 discarded. Run after jetson_cpu.py on the same boot.
usage: jetson_qwen.py <ip> <out.txt>"""
import os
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


sh = p.Shell(ip)
print(run(sh, 'slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf'))
print(run(sh, 'slm launch 1 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'))
for _ in range(int(os.environ.get('N', '6'))):
    run(sh, 'slm reset 0')
    run(sh, f'@prompt:{p.P1}:16')
sh.close()
print('DONE qwen')
