#!/usr/bin/env python3
"""Prompt time against prompt length, and texts at odd lengths, on SLM-OS (#1744).

usage: sweep.py time  <ip> <sha> <model> <out.jsonl> [runs]
       sweep.py texts <ip> <sha> <model> <out.jsonl> <prompt-dir>
       sweep.py cmp   <a.jsonl> <b.jsonl>          (no board)

time   prompts of n equal words, one token each, --max 1. Records the first token
       (ms) and the GPU time and steps of the prompt from `slm stats`.
texts  prompts of exactly n tokens of the D1 document, --max 64. On the first run
       the length is found by asking the board, and the prompt is written to
       <prompt-dir>/<model>-<n>.txt; later runs, also of other images, reuse it.
cmp    medians and texts of two files side by side.

Both check `kernel status` for <sha> and `clocks` (1728 / 1020 / 3199 MHz, fixed,
0 changes) before and after; a run with other clocks is marked void and exits 1.
Load the model in handle 0 and give `clocks fixed` first; the session is launched here.
"""
import json
import os
import re
import statistics
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../../..'))
sys.path.insert(0, os.path.join(REPO, 'docs/evidence/gpu-speed-1488/tools'))
sys.path.insert(0, os.path.join(REPO, 'scripts/bench'))

LENGTHS = [1, 2, 4, 8, 9, 12, 16, 24, 32, 40, 48, 56, 63, 64, 65, 66, 68, 72, 73, 80, 96, 100, 112, 127, 128,
           129, 130, 136, 137, 144, 160, 176, 192, 193, 200, 201, 224, 255, 256, 257, 264, 288, 320, 321,
           384, 448, 511, 512, 513, 1024, 2048]
TEXT_LENGTHS = [65, 100, 127, 129, 200, 255, 257, 320, 511, 513, 700, 1025]
STATS = re.compile(r'\[slm\] ttft=(\d+) ms\s+decode=([\d.]+) tok/s\s+total=(\d+) ms tokens=(\d+) bytes=\d+ stop=(\w+)')


def esc(t):
    return t.replace('\\', '\\\\').replace('\n', '\\n').replace('"', '\\"')


def ask(sh, text, most):
    sh.cmd('slm reset 0')
    out = sh.cmd(f'slm prompt 0 --raw --max {most} "{esc(text)}"', 120)
    m = STATS.search(out)
    if not m:
        raise SystemExit(f'no stats line: {out[-400:]}')
    st = sh.cmd('slm stats 0 --gpu')
    n = int(re.search(r'tokens_in=(\d+)', st)[1])
    g = re.search(r'prefill ([\d.]+) ms over (\d+) steps', st)
    body = out[:m.start()].split('\n', 1)[-1].strip('\r\n')
    return dict(n=n, ttft=int(m[1]), gpu_ms=float(g[1]), steps=int(g[2]), decode=float(m[2]), tokens=int(m[4]),
                stop=m[5], text=body, batch=int(re.search(r'batch=(\d+)', st)[1]))


def check(sh, sha, rc):
    out = sh.cmd('kernel status')
    if f'sha {sha})' not in out:
        raise SystemExit(f'not image {sha}: {out}')
    t = sh.cmd('clocks')
    if not rc.clocks_ok(t):
        print('CLOCKS NOT MATCHED: VOID', t)
        return False
    return True


def exact(sh, model, n, d):
    """The D1 document cut to a prompt of n tokens, tokenized by the board."""
    path = f'{d}/{model}-{n}.txt'
    if os.path.exists(path):
        return open(path, encoding='utf-8').read()
    import bench_prompts as bp
    head, tail = (bp.LLAMA3_HEAD, bp.LLAMA3_TAIL) if model == 'llama' else (bp.HEAD, bp.TAIL)
    words = open(os.path.join(REPO, 'scripts/bench/prompts/source.txt'), encoding='utf-8').read().split()

    def count(k, pad=0):
        return ask(sh, head + ' '.join(words[:k]) + ' a' * pad + tail, 1)['n']
    lo, hi = 1, n
    while lo < hi:
        mid = (lo + hi + 1) // 2
        lo, hi = (mid, hi) if count(mid) <= n else (lo, mid - 1)
    pad = n - count(lo)
    text = head + ' '.join(words[:lo]) + ' a' * pad + tail
    got = ask(sh, text, 1)['n']
    if got != n:
        raise SystemExit(f'{model} {n}: got {got} tokens')
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)
    return text


def run(what, ip, sha, model, out, extra):
    import run_cycle as rc
    sh = rc.pr.Shell(ip)
    ok = check(sh, sha, rc)
    print(sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on').strip())
    recs = []

    def keep(kind, i, want, q):
        if q['n'] != want:
            raise SystemExit(f'{want} tokens wanted, {q["n"]} counted')
        recs.append(dict(sha=sha, model=model, kind=kind, run=i, **q))
    if what == 'time':
        ask(sh, 'a' + ' a' * 511, 1)
        for i in range(int(extra[0]) if extra else 3):
            for n in LENGTHS:
                keep('time', i, n, ask(sh, 'a' + ' a' * (n - 1), 1))
    else:
        os.makedirs(extra[0], exist_ok=True)
        for n in TEXT_LENGTHS:
            keep('text', 0, n, ask(sh, exact(sh, model, n, extra[0]), 64))
    ok = check(sh, sha, rc) and ok
    sh.cmd('slm close 0')
    with open(out, 'a') as f:
        for r in recs:
            f.write(json.dumps(dict(r, clocks_ok=ok)) + '\n')
    print(what, model, sha, len(recs), 'prompts, clocks', 'ok' if ok else 'VOID')
    return 0 if ok else 1


def cmp(a, b):
    def load(p):
        t = {}
        for r in map(json.loads, open(p)):
            t.setdefault((r['model'], r['kind'], r['n']), []).append(r)
        return t
    x, y = load(a), load(b)
    differ = 0
    for key in x:
        if key not in y:
            continue
        p, q = x[key], y[key]
        ga, gb = (statistics.median(r['gpu_ms'] for r in s) for s in (p, q))
        ta, tb = (statistics.median(r['ttft'] for r in s) for s in (p, q))
        line = (f'{key[0]:5} {key[1]:4} {key[2]:5}  GPU {ga:8.2f} -> {gb:8.2f} ms  x{gb / ga:.3f}  steps {p[0]["steps"]:2} -> '
                f'{q[0]["steps"]:2}  first token {ta:6.0f} -> {tb:6.0f}')
        if key[1] == 'text':
            same = p[0]['text'] == q[0]['text']
            differ += not same
            line += '  text same' if same else '  TEXT DIFFERS'
        print(line)
    print('texts that differ:', differ)
    return 0


if __name__ == '__main__':
    if sys.argv[1] == 'cmp':
        sys.exit(cmp(*sys.argv[2:4]))
    if sys.argv[1] not in ('time', 'texts'):
        raise SystemExit(__doc__)
    sys.exit(run(sys.argv[1], *sys.argv[2:6], sys.argv[6:]))
