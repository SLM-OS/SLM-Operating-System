#!/usr/bin/env python3
"""Prompts that fill a small context, against the same prompts at --ctx 4096 (#1744).

usage: small_ctx.py run <ip> <sha> <model> <out.jsonl> <prompt-dir>
       small_ctx.py report <out.jsonl>      (no board; exits 1 if a rule of METHOD-small-ctx.md fails)

run: the model is loaded in handle 0, `clocks fixed` given. For each context C and prompt
length n of CASES the prompt runs at --ctx 4096 with --max C - n + 1, then at --ctx C with
--max 64, so the small session stops because it is full. A prompt over C must be refused.
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../kernels/tools'))
import sweep  # noqa: E402  (also sets the path for run_cycle)

CASES = [(100, 70), (100, 99), (100, 100), (65, 64), (65, 65)]
OVER = {100: 127, 65: 100}
LAUNCH = 'slm launch 0 --ctx {} --sampler greedy --seed 1 --gpu on'


def run(ip, sha, model, out, pdir):
    import run_cycle as rc
    sh = rc.pr.Shell(ip)
    ok = sweep.check(sh, sha, rc)
    os.makedirs(pdir, exist_ok=True)
    recs, text = [], {}

    def session(ctx, cases, most):
        print(sh.cmd(LAUNCH.format(ctx)).strip())
        for c, n in cases:
            if n not in text:
                text[n] = sweep.exact(sh, model, n, pdir)
            q = sweep.ask(sh, text[n], most(c, n))
            st = sh.cmd('slm stats 0 --gpu')
            recs.append(dict(sha=sha, model=model, kind='text', ctx=ctx, case=c, want=n,
                             arena_mb=int(re.search(r'arena=(\d+)MB', st)[1]), stats=st, **q))
            print({k: v for k, v in recs[-1].items() if k not in ('stats', 'sha')}, flush=True)

    session(4096, CASES, lambda c, n: c - n + 1)
    over = {c: sweep.exact(sh, model, n, pdir) for c, n in OVER.items()}
    sh.cmd('slm close 0')
    for ctx in OVER:
        session(ctx, [x for x in CASES if x[0] == ctx], lambda c, n: 64)
        sh.cmd('slm reset 0')
        reply = sh.cmd(f'slm prompt 0 --raw --max 4 "{sweep.esc(over[ctx])}"', 60)
        recs.append(dict(sha=sha, model=model, kind='over', ctx=ctx, want=OVER[ctx], reply=reply[-300:]))
        print('over', ctx, repr(reply[-200:]))
        sh.cmd('slm close 0')
    ok = sweep.check(sh, sha, rc) and ok
    with open(out, 'a') as f:
        for r in recs:
            f.write(json.dumps(dict(r, clocks_ok=ok)) + '\n')
    return 0 if ok else 1


def report(path):
    recs = [json.loads(line) for line in open(path)]
    big = {(r['model'], r['case'], r['want']): r for r in recs if r['kind'] == 'text' and r['ctx'] == 4096}
    bad = seen = 0
    for r in recs:
        why = [] if r['clocks_ok'] else ['clocks']
        if r['kind'] == 'over':
            if 'context full' not in r['reply'] or not re.search(r'tokens=0 ', r['reply']):
                why.append('not refused')
            line = f'{r["model"]:5} ctx {r["ctx"]:4} prompt {r["want"]:3}  over the limit'
        elif r['ctx'] == 4096:
            continue
        else:
            b = big[r['model'], r['case'], r['want']]
            for k in ('n', 'steps', 'tokens', 'text'):
                if r[k] != b[k]:
                    why.append(f'{k} differs')
            if not r['text']:
                why.append('empty text')
            if r['n'] != r['want'] or r['batch'] != min(256, r['ctx']):
                why.append('length or batch')
            line = (f'{r["model"]:5} ctx {r["ctx"]:4} prompt {r["n"]:3}  steps {r["steps"]}  tokens {r["tokens"]:2} '
                    f'stop {r["stop"]:12} batch {r["batch"]:3}  arena {r["arena_mb"]} MB (4096: {b["arena_mb"]})  '
                    f'GPU {b["gpu_ms"]} -> {r["gpu_ms"]} ms')
        seen += 1
        bad += bool(why)
        print(line, ' ', ', '.join(why) or 'ok')
    print(f'{seen} checks, {bad} failed')
    return 1 if bad or seen != 14 else 0


if __name__ == '__main__':
    if len(sys.argv) == 7 and sys.argv[1] == 'run':
        sys.exit(run(*sys.argv[2:]))
    if len(sys.argv) == 3 and sys.argv[1] == 'report':
        sys.exit(report(sys.argv[2]))
    raise SystemExit(__doc__)
