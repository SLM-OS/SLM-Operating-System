#!/usr/bin/env python3
"""Compare the runs of the #1744 final benchmark by ../METHOD.md's rules.

usage: final_tables.py            published Linux figures against the ones here
       final_tables.py control    also the control boot against the five Linux boots
       final_tables.py result [linux-dir]   SLM-OS against Linux, and what may be claimed

Reads <side>/runs.csv and windows.csv, made by gpu-speed-1488/tools/baseline_tables.py
from <side>/raw (side: linux, control, slmos), and the servers' own prompt times from
the raw replies. Published figures: gpu-speed-1488/baseline."""
import collections
import csv
import glob
import json
import os
import statistics as st
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FINAL = os.path.join(HERE, '..')
PUBLISHED = os.path.join(HERE, '../../../gpu-speed-1488/baseline')
LIMIT = {'first token, ms': 1.5, 'decode, tok/s': 0.5, 'energy, J/token': 1.0}
MODELS, PROMPTS = ('qwen', 'llama'), ('p1', 'L512', 'L2048')
LENGTH = {('qwen', 'p1'): 64, ('llama', 'p1'): 66, 'L512': 512, 'L2048': 2048}
LABEL = {'SLM-OS': 'slmos-', 'llama.cpp': 'linux-llama-', 'Ollama': 'linux-ollama-'}


def side(d):
    """{(what, model, prompt, runtime): {boot: value}}"""
    f, per = collections.defaultdict(dict), collections.defaultdict(list)
    p = f'{d}/void-boots.txt'  # "<boot> <reason>", boots replaced as a whole
    void = {int(x.split()[0]) for x in open(p)} if os.path.exists(p) else set()
    for r in csv.DictReader(open(f'{d}/runs.csv')):
        if int(r['run']) > 1 and int(r['cycle']) not in void:
            k = (r['model'], r['prompt'], r['runtime'], int(r['cycle']))
            per[('first token, ms',) + k].append(float(r['ttft_ms']))
            per[('decode, tok/s',) + k].append(float(r['decode_tok_s']))
    for p in glob.glob(f'{d}/raw/linux-*-*.jsonl'):
        _, boot, rest = os.path.basename(p).split('-')
        model, rt, _ = rest.split('.')
        for x in map(json.loads, open(p)):
            if x['run'] > 1 and int(boot) not in void:
                own = x.get('prompt_ms') if rt == 'llama' else x['prompt_eval_ms']
                k = (model, x['prompt'].split('.')[0], {'llama': 'llama.cpp', 'ollama': 'Ollama'}[rt], int(boot))
                per[('own prompt time, ms',) + k].append(own)
                per[('client minus own, ms',) + k].append(x['wall_ttft_ms'] - own)
    for k, v in per.items():
        if len(v) != 5:
            print('NOT 5 REQUESTS:', d, k, len(v))
        f[k[:4]][k[4]] = st.median(v)
    for r in csv.DictReader(open(f'{d}/windows.csv')):
        if '/decode' not in r['label'] or float(r['coverage']) < 0.9 or int(r['cycle']) in void:
            continue
        for rt, pre in LABEL.items():
            for m in MODELS:
                if r['label'].startswith(f'{pre}{m}/'):
                    f['energy, J/token', m, 'p1', rt].setdefault(int(r['cycle']), float(r['j_tok']))
    return f


def med(v):
    return st.median(v.values())


def span(v, p):
    return f'{med(v):.{p}f} [{min(v.values()):.{p}f}-{max(v.values()):.{p}f}]'


def name(m, q):
    return f'{ {"qwen": "Qwen", "llama": "Llama"}[m]} | {LENGTH.get((m, q)) or LENGTH[q]}'


PLACES = {'first token, ms': 1, 'decode, tok/s': 2, 'energy, J/token': 4, 'own prompt time, ms': 1, 'client minus own, ms': 1}


def compare(old, new, a, b):
    beyond = 0
    for what, limit in LIMIT.items():
        print(f'\n### {what}: {b} against {a} (limit {limit} %)\n\n| Model | Prompt | Runtime | {a} | {b} | Difference | |\n|---|---|---|---|---|---|---|')
        for m in MODELS:
            for q in PROMPTS[:1] if what.startswith('energy') else PROMPTS:
                for rt in ('llama.cpp', 'Ollama'):
                    o, n = old[what, m, q, rt], new[what, m, q, rt]
                    if not n:
                        print(f'| {name(m, q)} | {rt} | - | MISSING | | |')
                        beyond += 1
                        continue
                    d = (med(n) / med(o) - 1) * 100
                    out = abs(d) > limit
                    beyond += out
                    p = PLACES[what]
                    print(f'| {name(m, q)} | {rt} | {span(o, p)} | {span(n, p) if len(n) > 1 else f"{med(n):.{p}f}"} | {d:+.2f} % | {"BEYOND THE LIMIT" if out else ""} |')
    print(f'\nBoots: {a} {len(next(iter(old.values())))}, {b} {len(next(iter(new.values())))}. Figures beyond their limit or missing: {beyond} of 28')
    return beyond


def verdict(what, s, r, own):
    """METHOD.md, "Statistics". Better is lower, except for decode."""
    a, b = med(s), med(r)
    sign = -1 if what.startswith('decode') else 1
    apart = max(s.values()) < min(r.values()) or min(s.values()) > max(r.values())
    d = (a / b - 1) * 100
    if not apart or abs(d) < LIMIT[what]:
        return 'not claimed'
    if sign * d > 0:
        return 'SLM-OS is behind'
    if what.startswith('first') and (a + 1) / med(own) - 1 > -LIMIT[what] / 100:
        return 'not claimed: within the timing difference'
    return 'SLM-OS leads'


linux = side(f'{FINAL}/linux')
mode = sys.argv[1] if len(sys.argv) > 1 else ''
if mode == 'result':
    if len(sys.argv) > 2:
        linux = side(sys.argv[2])
    slm = side(f'{FINAL}/slmos')
    for what in LIMIT:
        p = PLACES[what]
        print(f'\n### {what}\n\n| Model | Prompt | SLM-OS | Runtime | Linux | SLM-OS against it | against its own prompt time (SLM-OS + 1 ms) | Claim |\n|---|---|---|---|---|---|---|---|')
        for m in MODELS:
            for q in PROMPTS[:1] if what.startswith('energy') else PROMPTS:
                for rt in ('llama.cpp', 'Ollama'):
                    s, r, own = slm[what, m, q, 'SLM-OS'], linux[what, m, q, rt], linux['own prompt time, ms', m, q, rt]
                    if len(s) != 5 or len(r) != 5:
                        print(f'NOT FIVE BOOTS: {len(s)} and {len(r)}')
                    x = f'{((med(s) + 1) / med(own) - 1) * 100:+.1f} %' if what.startswith('first') else ''
                    print(f'| {name(m, q)} | {span(s, p)} | {rt} | {span(r, p)} | {(med(s) / med(r) - 1) * 100:+.1f} % | {x} | {verdict(what, s, r, own)} |')
elif mode == 'control':
    sys.exit(bool(compare(linux, side(f'{FINAL}/control'), 'five boots', 'control boot')))
else:
    old = side(PUBLISHED)
    compare(old, linux, 'published', 'now')
    print('\n### How the first token is timed on Linux: client / own / difference, ms\n\n| Model | Prompt | Runtime | published | now |\n|---|---|---|---|---|')
    for m in MODELS:
        for q in PROMPTS:
            for rt in ('llama.cpp', 'Ollama'):
                cell = [' / '.join(f'{med(x[w, m, q, rt]):.1f}' for w in ('first token, ms', 'own prompt time, ms', 'client minus own, ms')) for x in (old, linux)]
                print(f'| {name(m, q)} | {rt} | {cell[0]} | {cell[1]} |')
    print('\n### By run order, now: median of the boots with llama.cpp first / with Ollama first\n\n| Model | Prompt | Runtime | First token, ms | Decode, tok/s | J/token |\n|---|---|---|---|---|---|')
    for m in MODELS:
        for q in PROMPTS:
            for rt in ('llama.cpp', 'Ollama'):
                cells = []
                for w in LIMIT:
                    v = linux.get((w, m, q, rt), {})
                    g = [[x for b, x in v.items() if b % 2 == k] for k in (1, 0)]
                    cells.append(' / '.join(f'{st.median(x):.{PLACES[w]}f}' if x else '-' for x in g))
                print(f'| {name(m, q)} | {rt} | {" | ".join(cells)} |')
