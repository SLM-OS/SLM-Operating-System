#!/usr/bin/env python3
"""The shell half of one boot of the #1541 cold/warm pair on jetson-nano-1.

usage: pair_run.py <ip> cold|warm <out-dir>      env: SHA_1488=<8-digit sha>
The same steps in the same order on both boots: image check, `clocks fixed`
before any GPU work, clock read-back, Qwen2.5-1.5B p1 with 256 tokens 15
times, clock read-back, `slm outcheck`. The compared figure, fixed before the
boots, is the median of runs 2 to 6 (D1's rule); the change from run 1 to run 15
is reported apart.
Writes <out-dir>/<arm>.txt (shell log) and appends to runs.jsonl and
clock-checks.jsonl. Exit 3: the clocks did not match, the boot is void."""
import json
import os
import re
import statistics
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
ip, arm, out = sys.argv[1:4]
if arm not in ('cold', 'warm'):
    raise SystemExit(__doc__)
sha = os.environ['SHA_1488']
os.environ['FIXED_1488'], os.environ['RAW_1488'] = '1', out
import run_cycle as rc  # noqa: E402

RUNS = 15


def check(sh, tag):
    rc.check_clocks(sh, arm, tag)
    with open(f'{out}/clock-checks.jsonl') as f:
        return json.loads(f.readlines()[-1])['ok']


def main():
    if os.path.exists(f'{out}/{arm}.txt'):
        raise SystemExit(f'{arm}.txt exists: this boot was already measured')
    sh = rc.LoggedShell(ip, f'{out}/{arm}.txt')
    if f'sha {sha})' not in sh.cmd('kernel status'):
        raise SystemExit(f'not image {sha}')
    sh.cmd('clocks fixed')
    ok = [check(sh, 'start')]
    sh.cmd('cpu')
    sh.cmd('slm load /boot/models/' + rc.MODELS['qwen']['gguf'])
    sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on')
    ok.append(check(sh, 'p1 before'))
    rate = []
    for run in range(1, RUNS + 1):
        q = rc.ask(sh, f'{rc.PROMPTS}/p1.txt')
        with open(f'{out}/runs.jsonl', 'a') as f:
            f.write(json.dumps(dict(arm=arm, run=run, **q)) + '\n')
        print(arm, run, q['prompt_ms'], q['decode_tok_s'], q['tokens'], q['gpu_c_before'], q['gpu_c_after'], flush=True)
        rate.append(q['decode_tok_s'])
    ok.append(check(sh, 'p1 after'))
    sh.cmd('slm stats 0 --gpu')
    text = sh.cmd('slm outcheck 0', 300)
    print('outcheck', *re.findall(r'\b(?:PASS|FAIL)\b.*', text))
    ok.append(check(sh, 'end'))
    sh.close()
    print(f'{arm}: median of runs 2-6 {statistics.median(rate[1:6]):.3f} tok/s', 'clocks matched' if all(ok) else 'VOID: clocks')
    print(f'{arm}: run 1 {rate[0]:.3f}, run {RUNS} {rate[-1]:.3f} tok/s, change {(rate[-1] / rate[0] - 1) * 100:+.2f} %')
    if not all(ok):
        sys.exit(3)


if __name__ == '__main__':
    main()
