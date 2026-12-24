"""Readers for the raw files of METHOD.md (#1744): slm_runs() and lc_runs()."""
import csv
import glob
import gzip
import json
import os
import re
import statistics as st
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROF = os.path.join(HERE, '../profile')
sys.path.insert(0, os.path.join(HERE, '../../gpu-speed-1488/tools'))
from llamacpp_steps import family  # noqa: E402

CLASSES = ['attn_q', 'attn_k + attn_v', 'attn_output', 'ffn_gate + ffn_up + SwiGLU', 'ffn_down Q4_K', 'ffn_down Q6_K',
           'attention + KV write', 'residual add', 'RMSNorm', 'RoPE', 'embedding', 'LM head']
LAYERS = 28


# ---------------- SLM-OS
def slm_class(kernel, tensor):
    if tensor in ('attn_k', 'attn_v'):
        return 'attn_k + attn_v'
    if tensor in ('ffn_gate', 'ffn_up') or kernel == 'SwiGlu':
        return 'ffn_gate + ffn_up + SwiGLU'
    if tensor == 'ffn_down':
        return 'ffn_down ' + {'MmQ4k': 'Q4_K', 'MmQ6k': 'Q6_K'}[kernel]
    if tensor:
        return {'lm_head': 'LM head'}.get(tensor, tensor)
    return {'Gqa': 'attention + KV write', 'Add': 'residual add', 'RmsNorm': 'RMSNorm', 'Rope': 'RoPE'}.get(kernel, 'embedding')


def slm_runs():
    """One dict per run: runs.jsonl's line, plus `prompt_t` (tokens, first step,
    first token; us), `steps` (list of dicts, us) and `kern` ({(shape, kernel,
    tensor, n): (launches, us)})."""
    runs = [json.loads(x) for x in open(f'{PROF}/slmos/runs.jsonl')]
    out = []
    for boot in sorted({r['boot'] for r in runs}):
        text = ''.join(open(f).read() for f in sorted(glob.glob(f'{PROF}/slmos/boot{boot}-serial-*.txt')))
        blocks = re.split(r'(?=\[slm\] decode \d+ steps:)', text)[1:]
        mine = [r for r in runs if r['boot'] == boot]
        if len(blocks) != len(mine):
            raise SystemExit(f'boot {boot}: {len(blocks)} profile blocks for {len(mine)} runs')
        for r, b in zip(mine, blocks):
            m = re.search(r'\[ttft\] prompt: tokens at (\d+), first step at (\d+), first token at (\d+)', b)
            r['prompt_t'] = [int(x) / 1e3 for x in m.groups()]
            r['steps'] = []
            for m in re.finditer(r'\[ttft\] step (.*)', b):
                s = {k: int(v) for k, v in (x.split('=') for x in m[1].split())}
                for k in ('at', 'patch', 'run', 'after', 'gpu'):
                    s[k] /= 1e3
                r['steps'].append(s)
            r['kern'] = {}
            for shape, kern, _, tensor, n, cnt, us in re.findall(
                    r'\[slm\]   (\w+) (\w+)( (\w+) K=\d+ N=(\d+))?: (\d+) launches, (\d+) us', b):
                r['kern'][shape, kern, tensor, int(n or 0)] = (int(cnt), int(us))
            pre = [s for s in r['steps'] if s['rows'] > 1]
            if sum(s['rows'] for s in pre) != {'p1': 64, 'L512': 512, 'L2048': 2048}[r['prompt']]:
                raise SystemExit(f'block does not fit run {r["boot"], r["phase"], r["prompt"], r["run"]}')
            # The printed time is whole ms, cut off.
            if int(r['prompt_t'][2] / 1e3) != r['ttft_ms']:
                raise SystemExit(f'ttft {r["ttft_ms"]} is not the block\'s {r["prompt_t"][2]}')
            out.append(r)
    return out


def slm_vec(r):
    """{class: ms} of a profiled run's last prompt step."""
    v = dict.fromkeys(CLASSES, 0.0)
    for (shape, kern, tensor, _), (_, us) in r['kern'].items():
        if shape == 'prefill':
            v[slm_class(kern, tensor)] += us / 1e3
    return v


# ---------------- llama.cpp
def lc_events(path):
    with gzip.open(path, 'rt') as f:
        rows = list(csv.reader(x for x in f if not x.startswith('#')))[1:]
    # The class needs only the mangled name's keywords, so no demangling.
    return sorted((int(r[0]), int(r[1]), tuple(map(int, r[2:5])), r[9]) for r in rows)


def lc_family(name):
    return 'matmul' if 'mul_mat_q' in name and 'fixup' not in name else family(name)


def lc_passes(ev):
    att = [i for i, e in enumerate(ev) if 'flash_attn_ext' in e[3]]
    if len(att) % LAYERS:
        raise SystemExit('attention launches are not a multiple of the layers')
    starts = []
    for a in att[::LAYERS]:
        while 'rms_norm' not in ev[a][3]:
            a -= 1
        starts.append(a)
    return [ev[a:b] for a, b in zip(starts, starts[1:] + [len(ev)])]


def lc_vec(p, count=None):
    """{class: ms} of one pass. The matmuls of a layer run in the order q, v or
    k, attention, output, gate + up (one kernel with SwiGLU), down. An
    activation quantize belongs to the matmul after it; a fixup, and an add
    right after q, k or v (their bias), to the one before."""
    order = ['attn_q', 'attn_k + attn_v', 'attn_k + attn_v', 'attn_output', 'ffn_gate + ffn_up + SwiGLU', 'down']
    v = dict.fromkeys(CLASSES, 0.0)
    slot, pend, last = 0, 0.0, None
    for i, (s, e, grid, name) in enumerate(p):
        ms, f = (e - s) / 1e6, lc_family(name)
        if f == 'attention':
            if slot != 3:
                raise SystemExit(f'attention after matmul {slot}')
        if f == 'quantize activations':
            pend += ms
            continue
        if f == 'matmul':
            if grid[0] > 30000:   # the last layer's FFN on one row has grids of 2240 and 384
                c = 'LM head'
            else:
                c = order[slot]
                slot = (slot + 1) % 6
                if c == 'down':
                    c = 'ffn_down ' + ('Q6_K' if 'ggml_type14' in name or 'ggml_type)14' in name else 'Q4_K')
            v[c] += ms + pend
            pend, last = 0.0, c
            if count is not None:
                count[c] = count.get(c, 0) + 1
            continue
        if f == 'matmul fixup':
            v[last] += ms
            continue
        if f == 'add':
            v[last if last in ('attn_q', 'attn_k + attn_v') else 'residual add'] += ms
            last = None
            continue
        v[{'attention': 'attention + KV write', 'attention mask': 'attention + KV write', 'KV append': 'attention + KV write',
           'RMSNorm': 'RMSNorm', 'RoPE': 'RoPE', 'embed / get_rows': 'embedding'}[f]] += ms
        last = None
    return v


def lc_runs(ub):
    """{prompt: [run, ...]}, a run being its prompt passes (event lists). The
    first request of each prompt is left out."""
    ps = lc_passes(lc_events(f'{PROF}/llamacpp/ub{ub}-on.csv.gz'))
    pre = [p for p in ps if next(g[0] for _, _, g, n in p if 'rms_norm' in n) > 2]   # not warm-up, not decode
    out, i = {}, 0
    for name, toks in (('p1', 64), ('L512', 512), ('L2048', 2048)):
        n = -(-toks // ub)
        reqs = [pre[i + k * n:i + (k + 1) * n] for k in range(6)]
        i += 6 * n
        for q in reqs:
            if sum(next(g[0] for _, _, g, m in p if 'rms_norm' in m) for p in q) != toks:
                raise SystemExit(f'ub {ub} {name}: passes do not add up to {toks} tokens')
        out[name] = reqs[1:]
    if i != len(pre):
        raise SystemExit(f'ub {ub}: {len(pre) - i} prompt passes left over')
    return out


def med(vs):
    return {k: st.median(v[k] for v in vs) for k in vs[0]}


def busy(p):
    return sum(e - s for s, e, _, _ in p) / 1e6
