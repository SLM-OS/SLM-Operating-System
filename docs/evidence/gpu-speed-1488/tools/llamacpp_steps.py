#!/usr/bin/env python3
"""Per-operation GPU time of llama.cpp forward passes, from cupti_kernels CSVs.

usage: llamacpp_steps.py <file.csv> --layers <n> [--decode N]
Splits the records into forward passes (one attention launch per layer; a pass
starts at the RMSNorm before its first attention; llama.cpp looks the token
embeddings up on the CPU, so there is no kernel for them), then prints, for the
first and last full prompt passes and the median of the decode passes, busy GPU
time per class: kernel family, and for matmuls the grid, which follows the
output width.
"span" is first start to last end of the pass; "gaps" is span minus busy."""
import argparse
import collections
import csv
import re
import statistics as st
import subprocess


def load(path):
    with open(path) as f:
        lines = [x for x in f if not x.startswith('#')]
    rows = list(csv.reader(lines))[1:]
    names = sorted({r[9] for r in rows})
    dem = subprocess.run(['c++filt'], input='\n'.join(names), text=True, capture_output=True, check=True).stdout.splitlines()
    dem = {n: re.sub(r'^void ', '', d) for n, d in zip(names, dem)}
    out = [(int(r[0]), int(r[1]), tuple(map(int, r[2:5])), dem[r[9]]) for r in rows]
    return sorted(out)


def family(name):
    for key, label in (('mul_mat_q_stream_k_fixup', 'matmul fixup'), ('mul_mat_vec_q', 'matmul'), ('mul_mat_q<', 'matmul'),
                       ('quantize', 'quantize activations'), ('flash_attn_mask', 'attention mask'), ('flash_attn', 'attention'),
                       ('rms_norm', 'RMSNorm'), ('rope', 'RoPE'), ('k_set_rows', 'KV append'), ('k_get_rows', 'embed / get_rows'),
                       ('bin_bcast', 'add')):
        if key in name:
            return label
    return name.split('<')[0].split('(')[0]


def passes(ev):
    att = [i for i, e in enumerate(ev) if 'flash_attn_ext' in e[3]]
    if len(att) % LAYERS:
        raise SystemExit(f'{len(att)} attention launches is not a multiple of {LAYERS} layers')
    starts = []
    for a in att[::LAYERS]:
        while 'rms_norm' not in ev[a][3]:
            a -= 1
        starts.append(a)
    return [ev[a:b] for a, b in zip(starts, starts[1:] + [len(ev)])]


def table(p):
    t = collections.OrderedDict()
    for s, e, grid, name in p:
        fam = family(name)
        key = f'{fam} grid {grid[0]}' if fam == 'matmul' else fam
        n, ns = t.get(key, (0, 0))
        t[key] = (n + 1, ns + e - s)
    return t


def show(title, ps):
    tabs = [table(p) for p in ps]
    keys = sorted({k for t in tabs for k in t}, key=lambda k: -max(t.get(k, (0, 0))[1] for t in tabs))
    span = st.median((p[-1][1] - p[0][0]) / 1e3 for p in ps)
    busy = st.median(sum(e - s for s, e, _, _ in p) / 1e3 for p in ps)
    print(f'{title}: {len(ps)} pass(es), {len(ps[0])} kernels, busy {busy:.0f} us, span {span:.0f} us')
    for k in keys:
        us = st.median(t.get(k, (0, 0))[1] / 1e3 for t in tabs)
        n = st.median(t.get(k, (0, 0))[0] for t in tabs)
        print(f'  {k:28s} {n:4.0f} launches {us:9.0f} us')


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('csv')
    ap.add_argument('--decode', type=int, default=31)
    ap.add_argument('--layers', type=int, required=True)
    a = ap.parse_args()
    LAYERS = a.layers
    ps = passes(load(a.csv))
    # Pass 0 is llama.cpp's warm-up run; the last --decode passes are decode
    # steps; the rest are the prompt's micro-batches, the last one often short.
    pre, dec = ps[1:-a.decode], ps[-a.decode:]
    print(f'## {a.csv}: {len(ps)} passes')
    print('   prompt passes, busy us:', ' '.join(f'{sum(e - s for s, e, _, _ in p) / 1e3:.0f}' for p in pre))
    full = [p for p in pre if sum(e - s for s, e, _, _ in p) > 0.5 * max(sum(e - s for s, e, _, _ in q) for q in pre)]
    show('first prompt pass', full[:1])
    if len(full) > 1:
        show('last full prompt pass', full[-1:])
    show('decode (median)', dec[2:-1])
