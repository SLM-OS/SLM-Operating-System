#!/usr/bin/env python3
"""GPU time per class, llama.cpp against SLM-OS, in ms (#1488).

usage: gap_table.py > profile/gap-table.md     (run from docs/evidence/gpu-speed-1488)
Inputs: profile/llamacpp/*-ub64-on.csv and profile/slmos/serial-profiles.txt.
SLM-OS totals are sums of the per-class lines of the last step: the "decode N
steps" headline averages every step since launch, so it mixes prompts."""
import re
import statistics as st
import sys

sys.path.insert(0, 'tools')
import llamacpp_steps as lc  # noqa: E402

CLASSES = ['layer matmuls (+ activation quantize)', 'LM head', 'attention + KV append', 'SwiGLU', 'RMSNorm', 'RoPE', 'add', 'embed / get_rows']
LMHEAD = (37984, 32064)
SLM = {'Mm': 0, 'Gqa': 2, 'SwiGlu': 3, 'RmsNorm': 4, 'Rope': 5, 'Add': 6, 'Embed': 7}


def lc_vec(p):
    v = [0.0] * 8
    for s, e, grid, name in p:
        f = lc.family(name)
        i = (1 if grid[0] in LMHEAD else 0) if f.startswith('matmul') or f.startswith('quant') else \
            {'attention': 2, 'attention mask': 2, 'KV append': 2, 'RMSNorm': 4, 'RoPE': 5, 'add': 6, 'embed / get_rows': 7}[f]
        v[i] += (e - s) / 1e6
    return v


def lc_get(model, layers, prompt, what):
    lc.LAYERS = layers
    ps = lc.passes(lc.load(f'profile/llamacpp/{model}-{prompt}-ub64-on.csv'))
    if what == 'decode':
        return [st.median(x) for x in zip(*(lc_vec(p) for p in ps[-29:-1]))]
    return lc_vec(ps[1] if what == 'first' else ps[-32])


def slm_blocks():
    out = []
    for b in open('profile/slmos/serial-profiles.txt').read().split('=====')[1:]:
        dec, pre = b.split('last prefill step, ')
        rows = int(pre.split()[0])
        vs = []
        for part in (dec, pre):
            v = [0.0] * 8
            for k, n, us in re.findall(r'\[slm\]\s+(\w+) N=(\d+): \d+ launches, (\d+) us', part):
                i = next(j for q, j in SLM.items() if k.startswith(q))
                v[1 if i == 0 and int(n) > 100000 else i] += int(us) / 1e3
            vs.append(v)
        out.append((rows, *vs))
    return out


def table(title, a, b, note=''):
    print(f'\n### {title}\n\n| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |\n|---|---:|---:|---:|')
    for c, x, y in zip(CLASSES, a, b):
        print(f'| {c} | {x:.2f} | {y:.2f} | {y - x:+.2f} |')
    print(f'| **total GPU** | **{sum(a):.2f}** | **{sum(b):.2f}** | **{sum(b) - sum(a):+.2f}** |')
    if note:
        print('\n' + note)


if __name__ == '__main__':
    q2048, qshort, lshort, l2048 = slm_blocks()
    for name, m, n, short, long in (('Qwen2.5-1.5B', 'qwen', 28, qshort, q2048), ('Llama-3.2-1B', 'llama', 16, lshort, l2048)):
        table(f'{name}, decode, short context', lc_get(m, n, 'p1', 'decode'), short[1])
        table(f'{name}, decode, near 2048', lc_get(m, n, 'L2048', 'decode'), long[1])
        a = lc_get(m, n, 'p1' if m == 'qwen' else 'L2048', 'first')
        table(f'{name}, first prompt step', a, short[2], f'SLM-OS {short[0]} rows; llama.cpp ' +
              ('63 rows.' if m == 'qwen' else '64 rows, and it runs the LM head only on the last step of a prompt.'))
        table(f'{name}, last prompt step near 2048', lc_get(m, n, 'L2048', 'last'), long[2],
              f'SLM-OS {long[0]} rows; llama.cpp {"63" if m == "qwen" else "64"} rows.')
