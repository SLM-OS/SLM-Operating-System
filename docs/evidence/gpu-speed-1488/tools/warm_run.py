#!/usr/bin/env python3
"""One phase of an SLM-OS boot of the #1541 comparison (diagnostic image).

usage: warm_run.py <ip> <arm> <boot> <phase>     arm: cold, warm, ...
phases, in order on one boot, each its own call:
  base      Qwen2.5-1.5B in the baseline's run order (p1, L512, L2048, six
            each), then p1 15 times back to back, as in the issue
  rereq     ask BPMP for GPC 1020 MHz again (`clocks gpc 1020`), then p1 x 8
  step      ask for 510 MHz, then for 1020 MHz, then p1 x 8
  again     p1 x 8 with nothing changed (control for time and temperature)
  p15       in place of base: p1 15 times only
  p15old    the same on an image without `clocks debug`: speed and
            temperature only
Around every run: GPU temperature. Before every run and, over a second telnet
session, 1.5 s into every run: requested and measured GPC rate, measured EMC
rate, GPU rail ADC. Fails closed: any BPMP reply that is late, missing or
implausible stops the script and marks the boot void in void-boots.txt.
Writes ../warm-reset/<arm>-<boot>.txt and runs.jsonl."""
import json
import os
import re
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import run_cycle as rc  # noqa: E402

OUT = os.path.abspath(os.path.join(HERE, '../warm-reset'))
FAST = ['clk/gpc0clk/rate', 'clk/gpc0clk/pto_counter', 'clk/emc/pto_counter', 'adc/gpu_adc/uv']
SLOW = ['clk/gpusysclk/rate', 'clk/gpusysclk/pto_counter', 'clk/nafll_gpc0/rate', 'clk/nafll_gpc0/pto_counter',
        'clk/gpc0clk/parent', 'clk/emc/rate', 'adc/gpu_adc/state', 'powergate/gpu/state',
        'soctherm/gpu_throt_status', 'soctherm/cpu_throt_status', 'cvc/status']


def read(sh, paths):
    """{path: text}; raises on any failed read"""
    out = {}
    for p in paths:
        text = sh.cmd('clocks debug ' + p)
        m = re.search(re.escape(p) + r' rc=(-?\d+): (.*?)\s*slmos>', text, re.S)
        if not m or m[1] != '0' or not m[2].strip():
            raise RuntimeError(f'BPMP read failed: {p}: {text[-200:]!r}')
        out[p] = m[2].strip()
    return out


def fast(sh):
    t = time.time()
    r = read(sh, FAST)
    v = dict(req_hz=int(r[FAST[0]]), gpc_hz=int(r[FAST[1]]), emc_hz=int(r[FAST[2]]),
             gpu_uv=int(re.search(r'(\d{6,7})', r[FAST[3]])[1]))
    if not (100e6 < v['req_hz'] < 1.4e9 and 100e6 < v['gpc_hz'] < 1.4e9 and 100e6 < v['emc_hz'] < 3.4e9
            and 400000 < v['gpu_uv'] < 1200000):
        raise RuntimeError(f'BPMP value implausible: {r}')
    return dict(t=t, **v)


def main():
    ip, arm, boot, phase = sys.argv[1:5]
    log = f'{OUT}/{arm}-{boot}.txt'
    a, b = rc.LoggedShell(ip, log), rc.LoggedShell(ip, log + '.bpmp')
    try:
        run(a, b, arm, boot, phase)
    except Exception as e:
        with open(f'{OUT}/void-boots.txt', 'a') as f:
            f.write(f'{arm} {boot} {phase} {rc.pr.iso(time.time())} {e}\n')
        raise


def run(a, b, arm, boot, phase):
    clk = phase != 'p15old'
    if phase in ('base', 'p15', 'p15old'):
        for c in ('kernel status', 'cpu', 'clocks', 'thermal'):
            a.cmd(c)
        if clk:
            fast(b), read(b, SLOW)
        a.cmd('slm load /boot/models/' + rc.MODELS['qwen']['gguf'])
        a.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on')
        todo = (['p1'] * 6 + ['L512'] * 6 + ['L2048'] * 6 if phase == 'base' else []) + ['p1'] * 15
    else:
        for mhz in {'rereq': (1020,), 'step': (510, 1020), 'again': ()}[phase]:
            text = a.cmd(f'clocks gpc {mhz}')
            if text.count('rc=0') != 2:
                raise RuntimeError(f'rate request failed: {text!r}')
            print(text.replace('slmos>', '').strip(), flush=True)
        todo = ['p1'] * 8
    for n, name in enumerate(todo, 1):
        if not clk:
            q = rc.ask(a, f'{rc.PROMPTS}/{name}.txt')
            with open(f'{OUT}/runs.jsonl', 'a') as f:
                f.write(json.dumps(dict(arm=arm, boot=boot, phase=phase, prompt=name, n=n, **q)) + '\n')
            print(arm, boot, phase, name, n, q['prompt_ms'], q['decode_tok_s'], q['gpu_c_before'], q['gpu_c_after'], flush=True)
            continue
        idle = fast(b)
        got = {}

        def under_load():
            time.sleep(1.5)
            try:
                got['load'] = fast(b)
            except Exception as e:
                got['error'] = e
        t = threading.Thread(target=under_load)
        t.start()
        q = rc.ask(a, f'{rc.PROMPTS}/{name}.txt')
        t.join()
        if 'error' in got:
            raise got['error']
        rec = dict(arm=arm, boot=boot, phase=phase, prompt=name, n=n, idle=idle, load=got['load'], **q)
        with open(f'{OUT}/runs.jsonl', 'a') as f:
            f.write(json.dumps(rec) + '\n')
        g = got['load']
        print(arm, boot, phase, name, n, q['prompt_ms'], q['decode_tok_s'], f"{g['req_hz'] / 1e6:.0f}/{g['gpc_hz'] / 1e6:.1f} MHz",
              f"emc {g['emc_hz'] / 1e6:.0f}", f"{g['gpu_uv'] / 1000:.1f} mV", q['gpu_c_before'], q['gpu_c_after'],
              f"idle {idle['gpc_hz'] / 1e6:.1f} MHz {idle['gpu_uv'] / 1000:.1f} mV", flush=True)
    if clk:
        print({k: v[:60] for k, v in read(b, SLOW).items()}, flush=True)


if __name__ == '__main__':
    main()
