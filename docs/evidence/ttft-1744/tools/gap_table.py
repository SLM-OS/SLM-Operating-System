#!/usr/bin/env python3
"""The tables of ../profile/gap-table.md, from the raw files (METHOD.md).

usage: gap_table.py > ../profile/gap-table.md"""
import json
import statistics as st

from profiles import CLASSES, LAYERS, PROF, lc_runs, lc_vec, med, slm_runs, slm_vec

STEPS = {'L512': 8, 'L2048': 32}
R = slm_runs()
LC = {ub: lc_runs(ub) for ub in (512, 64)}
MM = [c for c in CLASSES if c.startswith(('attn_', 'ffn_'))]


def sel(phases, prompt, boot=None):
    phases = (phases,) if isinstance(phases, str) else phases
    return [r for r in R if r['phase'] in phases and r['prompt'] == prompt and r['counted'] and boot in (None, int(r['boot']))]


def m(runs, f):
    return st.median(f(r) for r in runs)


def pre(r):
    return [s for s in r['steps'] if s['rows'] > 1]


def table(head, rows):
    print('| ' + ' | '.join(head) + ' |')
    print('|---' * len(head) + '|')
    for r in rows:
        print('| ' + ' | '.join(x if isinstance(x, str) else f'{x:.2f}' for x in r) + ' |')
    print()


def slm_norm(prompt):
    """ms per 64 tokens over a whole prompt, from the profiled steps at 0 and at the end."""
    a, b, n = med([slm_vec(r) for r in sel('P', 'p1')]), med([slm_vec(r) for r in sel('P', prompt)]), STEPS[prompt]
    v = {c: (a[c] + b[c]) / 2 for c in CLASSES}
    v['LM head'] /= n
    v['RMSNorm'] *= (56 + 1 / n) / 57
    return v


def lc_norm(ub, prompt):
    return med([{c: sum(lc_vec(p)[c] for p in q) / STEPS[prompt] for c in CLASSES} for q in LC[ub][prompt]])


def lc_client():
    """{(ub, cupti, prompt): median client first token, ms}, first request of each prompt left out."""
    out = {}
    for ub in (512, 64):
        for on in ('off', 'on'):
            by = {}
            for line in open(f'{PROF}/llamacpp/ub{ub}-{on}.jsonl'):
                d = json.loads(line)
                by.setdefault(d['prompt'].removesuffix('.txt'), []).append(d['wall_ttft_ms'])
            for p, v in by.items():
                out[ub, on, p] = st.median(v[1:])
    return out


C = lc_client()
print('# Prompt time per kernel, Qwen2.5-1.5B on jetson-nano-2 (#1744)\n')
print('Made by `tools/gap_table.py` from the raw files here; method in `../METHOD.md`. All times in ms, medians.\n')

print('## 1. First token\n')
rows = []
for name, ph in (('main (A1, A2)', ('A1', 'A2')), ('fields on every launch (B)', 'B'), ('all but the Q6_K matmul (C)', 'C')):
    rows.append([name] + [m(sel(ph, p, b), lambda r: r['prompt_t'][2] / 1e3) for p in STEPS for b in (1, 2)]
                + [m(sel(ph, 'p1'), lambda r: r['decode_tok_s'])])
table(['SLM-OS', '512, boot 1', '512, boot 2', '2048, boot 1', '2048, boot 2', 'decode tok/s (p1, 256 tokens)'], rows)
table(['llama-server, client time', '512', '2048'],
      [[f'ubatch {ub}, CUPTI {on}'] + [C[ub, on, p] for p in STEPS] for ub in (512, 64) for on in ('off', 'on')])
same = all(len({r['reply'] for r in R if r['prompt'] == p and r['tokens'] == t}) == 1 for p, t in (('p1', 256), ('L512', 8), ('L2048', 8)))
print(f'Same reply in every SLM-OS run of a prompt, whatever the options: {"yes" if same else "NO"}.\n')

print('## 2. SLM-OS, one 64-row step by kernel (profiled: every launch waits for the one before)\n')
P = [med([slm_vec(r) for r in sel('P', p)]) for p in ('p1', 'L512', 'L2048')]
def detail(prompt):
    d = {}
    for r in sel('P', prompt):
        for (shape, kern, tensor, n), (cnt, us) in r['kern'].items():
            if shape == 'prefill':
                d.setdefault((kern, tensor, n), []).append((cnt, us))
    return {k: (v[0][0], st.median(u for _, u in v)) for k, v in d.items()}
D = [detail(p) for p in ('p1', 'L512', 'L2048')]
rows = [[f'{t or k} ({k})' if t else k, str(D[0][k, t, n][0])] + [x[k, t, n][1] / 1e3 for x in D] + [f'{D[1][k, t, n][1] / D[1][k, t, n][0]:.0f}']
        for k, t, n in sorted(D[0], key=lambda x: -D[1][x][1])]
rows.append(['**sum**', str(sum(v[0] for v in D[0].values()))] + [sum(v[1] for v in x.values()) / 1e3 for x in D] + [''])
g = [m(sel('P', p), lambda r: pre(r)[-1]['gpu'] / 1e3) for p in ('p1', 'L512', 'L2048')]
u = [m(sel(('A1', 'A2'), p), lambda r: pre(r)[-1]['gpu'] / 1e3) for p in ('p1', 'L512', 'L2048')]
rows += [['same step, GPU start to end, profiled', ''] + g + [''], ['same step, not profiled (main)', ''] + u + [''],
         ['sum minus the unprofiled step', ''] + [sum(v[1] for v in x.values()) / 1e3 - y for x, y in zip(D, u)] + ['']]
table(['Kernel', 'Launches', 'at 0', 'at 448', 'at 1984', 'us per launch at 448'], rows)
a0, a4, a19 = (p['attention + KV write'] for p in P)
print(f'Attention at 448 on the line from 0 to 1984: {a0 + (a19 - a0) * 448 / 1984:.2f}, measured {a4:.2f}.\n')

print('## 3. Where the first token goes (main, not profiled)\n')
rows = []
parts = [('tokenize the prompt', lambda r: r['prompt_t'][0]), ('tokens ready to first step', lambda r: r['prompt_t'][1] - r['prompt_t'][0]),
         ('GPU, start to end, all steps', lambda r: sum(s['gpu'] for s in pre(r))),
         ('submit and wait beyond the GPU time', lambda r: sum(s['run'] - s['gpu'] for s in pre(r))),
         ('token copy and cbuf patches', lambda r: sum(s['patch'] for s in pre(r))),
         ('after the run (logits copy)', lambda r: sum(s['after'] for s in pre(r)))]
rest = lambda r: r['prompt_t'][2] - sum(f(r) for _, f in parts)
for name, f in parts + [('not in a timer (between steps, sampling)', rest), ('**first token**', lambda r: r['prompt_t'][2])]:
    rows.append([name] + [m(sel(('A1', 'A2'), p), f) / 1e3 for p in STEPS])
table(['Part', '512 (8 steps)', '2048 (32 steps)'], rows)

print('## 4. Gap by class, ms per 64 prompt tokens\n')
print('llama.cpp\'s activation quantize, fixup and bias adds are in its matmuls. Share: of the first token difference at the default ubatch.\n')
for p, n in STEPS.items():
    s, l, e = slm_norm(p), lc_norm(512, p), lc_norm(64, p)
    main = m(sel(('A1', 'A2'), p), lambda r: r['prompt_t'][2]) / 1e3 / n
    gpu = m(sel(('A1', 'A2'), p), lambda r: sum(x['gpu'] for x in pre(r))) / 1e3 / n
    tot = main - C[512, 'off', p] / n
    row = lambda name, a, b, c: [name, a, b, a - b, f'{100 * (a - b) / tot:.0f} %', c, a - c]
    rows = sorted((row(c, s[c], l[c], e[c]) for c in CLASSES), key=lambda x: -x[3])
    ss, ll, ee = (sum(x.values()) for x in (s, l, e))
    rows += [row('sum of kernels', ss, ll, ee), row('launches that overlap (SLM-OS, unprofiled minus sum)', gpu - ss, 0, 0),
             row('outside the kernels', main - gpu, C[512, 'off', p] / n - ll, C[64, 'off', p] / n - ee),
             row('**first token / steps**', main, C[512, 'off', p] / n, C[64, 'off', p] / n)]
    print(f'### {p[1:]} tokens\n')
    table(['Class', 'SLM-OS', 'llama.cpp ub 512', 'difference', 'share', 'llama.cpp ub 64', 'difference at 64 rows'], rows)

print('## 5. Step size against kernel speed (first token, unprofiled)\n')
rows = []
for p in STEPS:
    a = m(sel(('A1', 'A2'), p), lambda r: r['prompt_t'][2]) / 1e3
    x, y = C[512, 'off', p], C[64, 'off', p]
    rows.append([p[1:], a - x, y - x, a - y, f'{100 * (y - x) / (a - x):.0f} %'])
table(['Tokens', 'gap', 'llama.cpp ub 64 minus ub 512 (step size)', 'SLM-OS minus ub 64 (same rows)', 'step size share'], rows)

print('## 6. Matmul work per 64-row launch (computed from the shapes)\n')
print('One mma is m16n8k16. Peak 3.44 G mma/s, weights at 71.9 GB/s (both measured earlier, `docs/design/slm-gpu-program.md`).\n')
SH = [('attn_q', 'MmQ4k', 1536, 1536), ('attn_k', 'MmQ4k', 1536, 256), ('attn_v', 'MmQ4k', 1536, 256), ('attn_v', 'MmQ6k', 1536, 256),
      ('attn_output', 'MmQ4k', 1536, 1536), ('ffn_gate', 'MmQ4k', 1536, 8960), ('ffn_up', 'MmQ4k', 1536, 8960),
      ('ffn_down', 'MmQ4k', 8960, 1536), ('ffn_down', 'MmQ6k', 8960, 1536)]
rows, tm, tb, tt = [], 0, 0, 0
for t, k, kk, n in SH:
    cnt, us = D[1][k, t, n]
    mma, wb = kk * n * 64 / 2048, kk * n / 256 * {'MmQ4k': 144, 'MmQ6k': 210}[k]
    tm, tb, tt = tm + cnt * mma / 3.44e6, tb + cnt * wb / 71.9e6, tt + us / 1e3
    rows.append([f'{t} {k[2:4]}_K', str(cnt), f'{mma:.0f}', f'{wb / 1e6:.2f}', f'{64 * kk * 2 / 1e3:.0f}', f'{mma / 3440:.1f}', f'{wb / 71900:.1f}', f'{us / cnt:.1f}'])
table(['Matmul', 'launches', 'mma', 'weights, MB', 'x (FP16), KB', 'us at mma peak', 'us to read the weights once', 'us measured'], rows)
print(f'Per step: {tt:.1f} ms measured, {tm:.1f} at the mma peak, {tb:.1f} to read the weights once.\n')
rows = []
lm = {ub: {p: sum(lc_norm(ub, p)[c] for c in MM) for p in STEPS} for ub in (512, 64)}
for b in (128, 256, 512):
    save = tb * (1 - 64 / b)
    rows.append([str(b), save] + [save * n for n in STEPS.values()])
table(['Rows per step', 'saved per 64 tokens', 'at 512 tokens', 'at 2048 tokens'], rows)
print(f'llama.cpp\'s own matmuls, ub 64 to 512, per 64 tokens: {lm[64]["L512"]:.2f} to {lm[512]["L512"]:.2f} ({lm[64]["L512"] - lm[512]["L512"]:.2f} saved).\n')

print('## 7. The last layer\'s FFN\n')
last = {}
for (k, t, n), (cnt, us) in D[1].items():
    if t in ('ffn_gate', 'ffn_up') or k in ('SwiGlu', 'Add', 'RmsNorm') or (t, k) == ('ffn_down', 'MmQ6k'):
        last[k, t] = us / cnt / 1e3
ff = sum(last.values())
print(f'llama.cpp runs it only for the row whose logits are asked for; SLM-OS runs it for all 64 rows of every step. '
      f'Mean launch times of its six kernels (norm, gate, up, SwiGLU, down, add) add up to {ff:.2f} ms per step: '
      f'{7 * ff:.1f} ms over the 7 steps without logits at 512 tokens, {31 * ff:.1f} ms over 31 at 2048.\n')

print('## 8. Shared memory fields\n')
rows = []
for p in ('p1', 'L512', 'L2048'):
    q = [m(sel(ph, p), lambda r: pre(r)[-1]['gpu'] / 1e3) for ph in (('A1', 'A2'), 'B', 'C')]
    f = [m(sel(ph, p), lambda r: r['prompt_t'][2] / 1e3) for ph in (('A1', 'A2'), 'B', 'C')]
    rows.append([p] + q + f)
table(['Prompt', 'last step GPU: main', 'all', 'all but Q6_K', 'first token: main', 'all', 'all but Q6_K'], rows)
pa, pb = (med([slm_vec(r) for r in sel(ph, 'L512')]) for ph in ('P', 'PB'))
print(f'Profiled (no overlap), 512 tokens, sum of the last step: main {sum(pa.values()):.2f}, all {sum(pb.values()):.2f}; '
      f'Q6_K ffn_down {pa["ffn_down Q6_K"]:.2f} and {pb["ffn_down Q6_K"]:.2f}.')
