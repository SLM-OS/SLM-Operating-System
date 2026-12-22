#!/usr/bin/env python3
"""One SLM-OS boot of the #1541 comparison (diagnostic image).

usage: warm_run.py <ip> <arm> <boot> [runs]     arm: cold, warm-linux-25w, ...
Reads BPMP's debug tree idle, then decodes p1 (256 tokens) <runs> times back to
back with Qwen2.5-1.5B and reads the tree again during runs 2 and <runs>, over
a second telnet session. Writes ../warm-reset/<arm>-<boot>.txt (everything) and
appends one line per run to ../warm-reset/runs.jsonl."""
import json
import os
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import run_cycle as rc  # noqa: E402

OUT = os.path.join(HERE, '../warm-reset')
TREE = ['clk/gpc0clk/rate clk/gpc0clk/pto_counter clk/gpusysclk/pto_counter clk/nafll_gpc0/pto_counter clk/gpc0clk/parent',
        'clk/emc/rate clk/emc/pto_counter adc/gpu_adc/uv adc/gpu_adc/state speedo/gpu powergate/gpu/state',
        'soctherm/gpu_throt_status soctherm/cpu_throt_status',
        'regulator/vdd_core/voltage regulator/vdd_core/state regulator/vdd_cpu/voltage cvc/status']


def tree(sh):
    return '\n'.join(sh.cmd('clocks debug ' + t) for t in TREE)


def main():
    ip, arm, boot = sys.argv[1:4]
    n = int(sys.argv[4]) if len(sys.argv) > 4 else 15
    f = open(f'{OUT}/{arm}-{boot}.txt', 'a')

    def log(tag, text):
        f.write(f'##### {rc.pr.iso(time.time())} {tag}\n{text}\n')
        f.flush()
    a, b = rc.pr.Shell(ip), rc.pr.Shell(ip)
    log('state', '\n'.join(a.cmd(c) for c in ('kernel status', 'cpu', 'clocks', 'thermal')))
    log('tree idle, before load', tree(b))
    a.cmd('slm load /boot/models/' + rc.MODELS['qwen']['gguf'])
    log('launch', a.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on'))
    path = rc.PROMPTS + '/p1.txt'
    for r in range(1, n + 1):
        t = None
        if r in (2, n):
            def under_load(run=r):
                time.sleep(1.0)
                log(f'tree under load, run {run}', tree(b))
            t = threading.Thread(target=under_load)
            t.start()
        q = rc.ask(a, path)
        if t:
            t.join()
        rec = dict(arm=arm, boot=boot, run=r, **q)
        with open(f'{OUT}/runs.jsonl', 'a') as g:
            g.write(json.dumps(rec) + '\n')
        print(arm, boot, r, q['prompt_ms'], q['decode_tok_s'], q['gpu_c_before'], q['gpu_c_after'], flush=True)
    log('tree idle, after load', tree(b))
    log('state', '\n'.join(a.cmd(c) for c in ('clocks', 'thermal')))


if __name__ == '__main__':
    main()
