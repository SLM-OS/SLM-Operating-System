#!/usr/bin/env python3
"""The SLM-OS runs of METHOD.md on one boot (#1744).

usage: slmos_profile.py <ip> <boot> <sha> [setup] [phase ...]
Drives the telnet shell. Writes ../profile/slmos/boot<n>-shell.txt and appends
to runs.jsonl there. `slm gpu profile` prints on the serial console only, so a
serial capture has to run beside this. It holds one block per line of runs.jsonl,
in the same order."""
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '../profile/slmos')
os.environ['RAW_1488'] = OUT
sys.path.insert(0, os.path.join(HERE, '../../gpu-speed-1488/tools'))
import run_cycle as rc  # noqa: E402

A = [('p1', 3, 256), ('L512', 5, 8), ('L2048', 5, 8)]
P = [('p1', 3, 2), ('L512', 3, 2), ('L2048', 3, 2)]
PHASES = {
    'A1': ('wfi lean', A), 'P': ('wfi lean profile', P), 'B': ('wfi lean smcfg-all', A),
    'C': ('wfi lean smcfg-notq6', A), 'PB': ('wfi lean profile smcfg-all', [('L512', 2, 2)]), 'A2': ('wfi lean', A),
}


def main():
    ip, boot, sha = sys.argv[1:4]
    phases = sys.argv[4:] or ['setup', *PHASES]
    os.makedirs(OUT, exist_ok=True)
    sh = rc.LoggedShell(ip, f'{OUT}/boot{boot}-shell.txt')
    out = sh.cmd('kernel status')
    if f'sha {sha}' not in out:
        raise SystemExit(f'not image {sha}: {out}')
    if phases[0] == 'setup':
        phases = phases[1:]
        sh.cmd('clocks fixed')
        time.sleep(2)
        sh.cmd('slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf')
        for _ in range(3):
            print(sh.cmd('slm gpu smoke 400').strip().splitlines()[-2], flush=True)
    for ph in phases:
        opts, series = PHASES[ph]
        t = sh.cmd('clocks')
        ok = rc.clocks_ok(t)
        print(boot, ph, 'clocks', 'ok' if ok else 'NOT MATCHED: VOID', flush=True)
        sh.cmd('slm gpu opts ' + opts)
        if 'GPU program' not in sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on'):
            raise SystemExit('no GPU program')
        for name, runs, toks in series:
            for r in range(runs + 1):
                sh.cmd('slm reset 0')
                out = sh.cmd(f'@prompt:{rc.PROMPTS}/{name}.txt:{toks}')
                m = rc.pr.STATS.search(out)
                if not m:
                    raise SystemExit(f'no stats line: {out[-400:]}')
                rec = dict(boot=boot, phase=ph, prompt=name, run=r, counted=r > 0, clocks_ok=ok, ttft_ms=int(m[1]),
                           decode_tok_s=float(m[2]), tokens=int(m[4]), reply=out[:out.rfind('[slm] ttft')].split('\n', 1)[-1])
                with open(f'{OUT}/runs.jsonl', 'a') as f:
                    f.write(json.dumps(rec) + '\n')
                print(boot, ph, name, r, m[1], m[2], m[4], flush=True)
                sh.cmd('slm gpu profile 0')
        sh.cmd('slm close 0')
    t = sh.cmd('clocks')
    print(boot, 'end clocks', 'ok' if rc.clocks_ok(t) else 'NOT MATCHED: VOID', flush=True)
    sh.close()


main()
