#!/usr/bin/env python3
"""One boot of the first-token measurement at other prompt lengths (../METHOD-lengths.md).

usage: run_lengths.py linux <ip> <boot> <raw-dir>           llama.cpp only
       run_lengths.py slmos <ip> <boot> <raw-dir> <sha>
       run_lengths.py check <boot> <raw-dir>                Linux: mode, clocks, counters, token counts

Lengths go up on odd boots and down on even ones. Six requests of 4 output tokens per
length. Server start, clocks, state records and the client are run_final.py's."""
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import run_final  # noqa: E402
from lengths_prompts import LENGTHS  # noqa: E402

PROMPTS = os.path.abspath(os.path.join(HERE, '../lengths/prompts'))
RUNS, OUTPUT = 6, 4


def order(boot):
    return LENGTHS if boot % 2 else LENGTHS[::-1]


def slmos(c, ip, boot, raw):
    log = c['pr'].Log(raw, 'slmos', boot)
    sh = c['LoggedShell'](ip, f'{raw}/slmos-{boot}.txt')
    sh.f = Scrub(sh.f)
    if f'sha {os.environ["SHA_1488"]})' not in sh.cmd('kernel status'):
        raise SystemExit('not the image')
    log.state('clocks fixed', sh.cmd('clocks fixed'))
    c['pr'].slm_state(log, sh, 'start')
    for model in ('qwen', 'llama'):
        sh.cmd('slm load /boot/models/' + c['MODELS'][model]['gguf'])
        log.state(f'{model} launch', sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on'))
        for n in order(boot):
            c['check_clocks'](sh, boot, f'{model} {n} before')
            for r in range(1, RUNS + 1):
                sh.cmd('slm reset 0')
                out = sh.cmd(f'@prompt:{PROMPTS}/{model}-{n}.txt:{OUTPUT}')
                m = c['pr'].STATS.search(out)
                if not m:
                    raise SystemExit(f'no stats line: {out[-400:]}')
                st = sh.cmd('slm stats 0 --gpu')
                rec = dict(boot=boot, model=model, n=n, run=r, ttft_ms=int(m[1]), tokens=int(m[4]), stop=m[5],
                           tokens_in=int(re.search(r'tokens_in=(\d+)', st)[1]), gpu=re.search(r'prefill .*steps.*', st)[0],
                           text=out[:m.start()].split('\n', 1)[-1].strip('\n'))
                with open(f'{raw}/slmos-runs.jsonl', 'a') as f:
                    f.write(json.dumps(rec) + '\n')
                if rec['tokens_in'] != n:
                    raise SystemExit(f'{model} {n}: {rec["tokens_in"]} tokens counted')
                print(boot, model, n, r, rec['ttft_ms'], rec['tokens'], repr(rec['text']), flush=True)
            c['check_clocks'](sh, boot, f'{model} {n} after')
        out = sh.cmd('slm outcheck 0', 300)
        log.state(f'{model} outcheck', out)
        print(boot, model, 'outcheck', ' '.join(re.findall(r'\b(?:PASS|FAIL)\b.*', out))[:200], flush=True)
        sh.cmd('slm close 0')
        if model == 'qwen':
            sh.cmd('slm unload 0')
    c['pr'].slm_state(log, sh, 'end')
    sh.close()


class Scrub:
    """The shell log without the path of the checkout."""

    def __init__(self, f):
        self.f = f

    def write(self, s):
        self.f.write(s.replace(PROMPTS + '/', ''))

    def flush(self):
        self.f.flush()


def linux(c, ip, boot, raw):
    pr = c['pr']
    log = pr.Log(raw, 'linux', boot)
    log.state('as booted', pr.ssh(ip, 'nvpmodel -q; systemctl is-active ollama; efibootmgr | grep -E "^Boot(Next|Order)"; '
                                      + pr.JSTATE, check=False))
    log.state('set maxn', pr.ssh(ip, 'nvpmodel -m 2 < /dev/null; sleep 3; jetson_clocks; sleep 2; nvpmodel -q; '
                                     'rm -rf /tmp/d1p; mkdir -p /tmp/d1p'))
    subprocess.run(['scp', '-q', '-r', PROMPTS, f'root@{ip}:/tmp/d1p/prompts'], check=True)
    for model in ('qwen', 'llama'):
        start = pr.START['llama'].replace(pr.MODEL, '/root/d1/' + c['MODELS'][model]['gguf'])
        log.state(f'{model} start', pr.ssh(ip, start))
        for n in order(boot):
            log.state(f'{model} {n} before', pr.ssh(ip, pr.JSTATE))
            f = f'{model}-{n}{".nobos" if model == "llama" else ""}.txt'
            out = pr.ssh(ip, f'python3 -I /root/d1/llm_http_bench.py llama {pr.URL["llama"]} /tmp/d1p/{model}.jsonl {RUNS} {OUTPUT} '
                             f'/tmp/d1p/prompts/{f}')
            print(boot, *out.strip().splitlines(), sep='\n  ', flush=True)
            log.state(f'{model} {n} after', pr.ssh(ip, pr.JSTATE))
        subprocess.run(['scp', '-q', f'root@{ip}:/tmp/d1p/{model}.jsonl', f'{raw}/linux-{boot}-{model}.llama.jsonl'], check=True)
        subprocess.run(['scp', '-q', f'root@{ip}:/tmp/d1p/server.log', f'{raw}/server-{boot}-{model}.txt'], check=True)
        log.state(f'{model} stop', pr.ssh(ip, 'pkill -x llama-server; sleep 2', check=False))


def check(boot, raw):
    parts = re.split(r'^##### (\S+) (.*)$', open(f'{raw}/state-linux-{boot}.txt').read(), flags=re.M)
    bad, n, first, last = 0, 0, None, None
    for tag, body in zip(parts[2::3], parts[3::3]):
        m = re.search(r'^counters: (.*)$', body, re.M)
        if m:
            first, last = first or m[1], m[1]
        if not re.fullmatch(r'(qwen|llama) \d+ (before|after)', tag):
            continue
        n += 1
        if not ('MAXN_SUPER' in body and re.search(r'gpu cur/min/max Hz: 1020000000 1020000000 1020000000', body)
                and 'emc Hz: 3199000000' in body and re.search(r'cpu kHz:( 1728000){6}', body) and m and m[1] == first):
            bad += 1
            print('NOT MATCHED', tag)
    for model in ('qwen', 'llama'):
        r = [json.loads(x) for x in open(f'{raw}/linux-{boot}-{model}.llama.jsonl')]
        wrong = [x['prompt'] for x in r if x['prompt_n'] != int(x['prompt'].split('.')[0].split('-')[1])]
        bad += len(wrong) + (len(r) != RUNS * len(LENGTHS))
        print(f'boot {boot} {model}: {len(r)} requests, {len(wrong)} with another prompt_n than the length')
    print(f'boot {boot}: {n} state records, {bad} faults; counters first {first} last {last}')
    return bool(bad or n != 4 * len(LENGTHS))


if __name__ == '__main__':
    if len(sys.argv) < 4:
        raise SystemExit(__doc__)
    if sys.argv[1] == 'check':
        sys.exit(check(int(sys.argv[2]), sys.argv[3]))
    what, ip, boot, raw = sys.argv[1], sys.argv[2], int(sys.argv[3]), os.path.abspath(sys.argv[4])
    os.makedirs(raw, exist_ok=True)
    if what == 'slmos':
        os.environ.update(FIXED_1488='1', SHA_1488=sys.argv[5])
        slmos(run_final.load(raw, ('llama',)), ip, boot, raw)
    else:
        c, t = run_final.load(raw, ('llama',)), time.time()
        while abs(c['pr'].offset(ip)[0]) > 1:
            if time.time() - t > 180:
                raise SystemExit("the board's clock is not set")
            time.sleep(3)
        linux(c, ip, boot, raw)
        sys.exit(check(boot, raw))
