#!/usr/bin/env python3
"""Boot 0 of ../METHOD.md: the shared memory fields, then per-launch profiles.

usage: fields.py <ip> <sha> <outdir>        phases A1 B1 A2 B2 and the profiles, both models
       fields.py report <outdir>            medians and the rule's answer

The step log and `slm gpu profile` print on the serial console only, so a serial
capture has to run beside this. Every prompt is followed by one `slm gpu profile 0`."""
import json
import os
import re
import statistics as st
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../../gpu-speed-1488/tools'))
import run_cycle as rc  # noqa: E402

LEN = ('p1', 'L512', 'L2048')
A, B = 'wfi lean', 'wfi lean smcfg-all'
PHASES = [('A1', A, 5), ('B1', B, 5), ('A2', A, 5), ('B2', B, 5), ('P', A + ' profile', 2)]


def run(ip, sha, out):
    os.makedirs(out, exist_ok=True)
    sh = rc.LoggedShell(ip, f'{out}/fields-shell.txt')
    if f'sha {sha})' not in (t := sh.cmd('kernel status')):
        raise SystemExit(f'not image {sha}: {t}')
    sh.cmd('clocks fixed')
    for model in ('qwen', 'llama'):
        sh.cmd('slm load /boot/models/' + rc.MODELS[model]['gguf'])
        for ph, opts, runs in PHASES:
            ok = rc.clocks_ok(sh.cmd('clocks'))
            sh.cmd('slm gpu opts ' + opts)
            if 'GPU program' not in sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on'):
                raise SystemExit('no GPU program')
            for name in LEN[:2] if ph == 'P' else LEN:
                for r in range(runs + 1):
                    sh.cmd('slm reset 0')
                    t = sh.cmd(f'@prompt:{rc.PROMPTS}/{rc.prompt(model, name, False)}:{256 if name == "p1" and r == 1 else 8}')
                    m = rc.pr.STATS.search(t)
                    g = re.search(r'prefill ([\d.]+) ms over (\d+) steps', sh.cmd('slm stats 0 --gpu'))
                    rec = dict(model=model, phase=ph, prompt=name, run=r, clocks_ok=ok, ttft=int(m[1]), decode=float(m[2]),
                               tokens=int(m[4]), gpu_ms=float(g[1]), steps=int(g[2]),
                               text=t[:m.start()].split('\n', 1)[-1])
                    with open(f'{out}/fields.jsonl', 'a') as f:
                        f.write(json.dumps(rec) + '\n')
                    sh.cmd('slm gpu profile 0')
                print(model, ph, name, m[1], g[1], 'clocks', ok, flush=True)
            sh.cmd('slm close 0')
        sh.cmd('slm gpu opts ' + A)
        if model == 'qwen':
            sh.cmd('slm unload 0', 600)
    print('end clocks', rc.clocks_ok(sh.cmd('clocks')))
    sh.close()


def report(out):
    rows = [json.loads(x) for x in open(f'{out}/fields.jsonl')]
    print('clocks fixed in every phase:', all(r['clocks_ok'] for r in rows))
    print('| Model | Prompt | A1 | A2 | B1 | B2 | B against A | same text |\n|---|---|---|---|---|---|---|---|')
    gain = {}
    for model in ('qwen', 'llama'):
        for name in LEN:
            v = {ph: [r for r in rows if (r['model'], r['prompt'], r['phase']) == (model, name, ph) and r['run'] > 0]
                 for ph in ('A1', 'A2', 'B1', 'B2')}
            m = {k: st.median(r['gpu_ms'] for r in x) for k, x in v.items()}
            a, b = [r['gpu_ms'] for k in ('A1', 'A2') for r in v[k]], [r['gpu_ms'] for k in ('B1', 'B2') for r in v[k]]
            d = gain[model, name] = (st.median(b) / st.median(a) - 1) * 100
            texts = {(r['tokens'] > 8, r['text']) for x in v.values() for r in x}
            same = len(texts) == len({t[0] for t in texts})
            print(f"| {model} | {name} | {m['A1']:.2f} | {m['A2']:.2f} | {m['B1']:.2f} | {m['B2']:.2f} | {d:+.2f} % | {same} |")
    faster = any(gain[m, n] <= -0.5 for m in ('qwen', 'llama') for n in LEN[1:])
    slower = any(x > 0.2 for x in gain.values())
    print('rule: fields on every prompt launch:', 'YES' if faster and not slower else 'NO')


if __name__ == '__main__':
    report(sys.argv[2]) if sys.argv[1] == 'report' else run(*sys.argv[1:4])
