#!/usr/bin/env python3
"""TCP half of images/1711/CHECKS.md. usage: checks_1711.py <board-ip> <part> <model-handle>
parts: prof   (session open with the profile on) reset, p1 with --max 32
       proflong  reset, L2048 with --max 8
       ref    p1 with --max 64, normal launch: writes raw/ref-p1.txt
       hang   the same prompt after `slm gpu inject hang` and a new launch, then once more;
              compares both texts with raw/ref-p1.txt
       longgpu / longcpu   launch on that path, L2048 (--max 1), then L512.nobos (--max 16):
              prompt steps and decode past 2048 positions; writes raw/long-<path>.txt
       lens   540 tokens on the GPU program and on the CPU path, compared
       longcmp   compares the two long texts
       gputexts   GPU: the 68-token and the A8 prompt, compared with ref/ (58acead1's texts)
       edge   GPU: L2048, L512.nobos x4 (4092 tokens), --max 64 on the last: must end 'context full'
       full   GPU: L2048, L512.nobos x3 (--max 1 each), then --max 600: runs to the context end
Every reply goes to raw/checks.txt. Exit 0 only if every comparison made holds."""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.join(HERE, 'baseline-tree')
RAW = os.path.join(HERE, 'raw')
sys.path.insert(0, os.path.join(TREE, 'docs/evidence/d1-power/tools'))
import power_run as pr  # noqa: E402

P = os.path.join(TREE, 'scripts/bench/prompts/llama32/')
LAUNCH = 'slm launch {} --ctx 4096 --sampler greedy --seed 1 --gpu {}'


class Sh(pr.Shell):
    def cmd(self, c, limit=120):
        t = time.time()
        out = super().cmd(c, limit)
        with open(f'{RAW}/checks.txt', 'a') as f:
            f.write(f'===== {pr.iso(t)} {c.replace(P, "")}\n{out}\n===== end {time.time() - t:.1f} s\n')
        return out


def text(out):
    """generated text: after the echoed command line, before the stats line"""
    m = pr.STATS.search(out)
    if not m:
        raise SystemExit(f'no stats line: {out[-300:]!r}')
    print(m[0], flush=True)
    return out[:m.start()].split('\n', 1)[1].strip('\n')


def save(name, s):
    with open(f'{RAW}/{name}', 'w') as f:
        f.write(s)


def load(name):
    with open(f'{RAW}/{name}') as f:
        return f.read()


def same(a, b, what):
    ok = a == b and len(a) > 0
    print(f'{what}: {"IDENTICAL" if ok else "DIFFERENT"} ({len(a)} and {len(b)} characters)')
    if not ok:
        print(f'  a: {a!r}\n  b: {b!r}')
    return ok


def main():
    ip, part, h = sys.argv[1:4]
    if part == 'longcmp':
        return same(load('long-gpu.txt'), load('long-cpu.txt'), 'GPU against CPU past 2048 positions')
    sh = Sh(ip)
    ok = True
    if part == 'prof':
        sh.cmd('slm reset 0')
        text(sh.cmd(f'@prompt:{P}p1.txt:32'))
    elif part == 'proflong':
        sh.cmd('slm reset 0')
        text(sh.cmd(f'@prompt:{P}L2048.txt:8'))
    elif part == 'ref':
        sh.cmd('slm reset 0')
        save('ref-p1.txt', text(sh.cmd(f'@prompt:{P}p1.txt:64')))
    elif part == 'hang':
        for n in (1, 2):
            sh.cmd('slm reset 0')
            ok = same(text(sh.cmd(f'@prompt:{P}p1.txt:64')), load('ref-p1.txt'), f'run {n} against ref') and ok
    elif part in ('longgpu', 'longcpu'):
        path = part[4:]
        print(sh.cmd(LAUNCH.format(h, 'on' if path == 'gpu' else 'cpu')))
        limit = 120 if path == 'gpu' else 1500
        text(sh.cmd(f'@prompt:{P}L2048.txt:1', limit))
        save(f'long-{path}.txt', text(sh.cmd(f'@prompt:{P}L512.nobos.txt:16', limit)))
        print(sh.cmd('slm stats 0'))
        sh.cmd('slm close 0')
    elif part == 'lens':
        got = {}
        for path, names in (('on', (540,)), ('cpu', (540,))):
            print(sh.cmd(LAUNCH.format(h, path)))
            for n in names:
                sh.cmd('slm reset 0')
                print(path, n)
                got[path, n] = text(sh.cmd(f'@prompt:{HERE}/prompts/llama-T{n}.txt:32', 600))
                print(re.search(r'kv_used.*', sh.cmd('slm stats 0'))[0])
            sh.cmd('slm close 0')
        for n in (540,):
            ok = same(got['on', n], got['cpu', n], f'{n} tokens, GPU against CPU') and ok
    elif part == 'full':
        print(sh.cmd(LAUNCH.format(h, 'on')))
        text(sh.cmd(f'@prompt:{P}L2048.txt:1'))
        for _ in range(2):
            text(sh.cmd(f'@prompt:{P}L512.nobos.txt:1'))
        out = sh.cmd(f'@prompt:{P}L512.nobos.txt:600')
        print(text(out)[-300:])
        print(sh.cmd('slm stats 0'))
        sh.cmd('slm close 0')
    elif part == 'gputexts':
        print(sh.cmd(LAUNCH.format(h, 'on')))
        t68 = text(sh.cmd(f'@prompt:{HERE}/prompts/llama-T68.txt:32'))
        sh.cmd('slm reset 0')
        text(sh.cmd(f'@prompt:{P}L2048.txt:1'))
        a8 = text(sh.cmd(f'@prompt:{P}L512.nobos.txt:16'))
        print(sh.cmd('slm stats 0'))
        sh.cmd('slm close 0')
        for got, name in ((t68, 't68-gpu'), (a8, 'a8-gpu')):
            ok = same(got, open(f'{HERE}/ref/{name}.txt').read(), name + ' against 58acead1') and ok
    elif part == 'edge':
        print(sh.cmd(LAUNCH.format(h, 'on')))
        text(sh.cmd(f'@prompt:{P}L2048.txt:1'))
        for _ in range(3):
            text(sh.cmd(f'@prompt:{P}L512.nobos.txt:1'))
        out = sh.cmd(f'@prompt:{P}L512.nobos.txt:64')
        print(out[-400:])
        print(sh.cmd('slm stats 0'))
        sh.cmd('slm close 0')
    else:
        raise SystemExit(__doc__)
    sh.close()
    return ok


if __name__ == '__main__':
    sys.exit(0 if main() else 1)
