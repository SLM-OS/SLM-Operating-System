#!/usr/bin/env python3
"""The table of ../METHOD-lengths.md from ../lengths/raw.

usage: lengths_table.py [raw-dir] [void Linux boot ...]     void boots are left out"""
import collections
import glob
import json
import os
import statistics as st
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from lengths_prompts import LENGTHS  # noqa: E402

LIMIT = 1.5


def main():
    raw = sys.argv[1] if len(sys.argv) > 1 else f'{HERE}/../lengths/raw'
    void = {int(x) for x in sys.argv[2:]}
    slm, wall, own, texts = (collections.defaultdict(lambda: collections.defaultdict(list)) for _ in range(4))
    for x in map(json.loads, open(f'{raw}/slmos-runs.jsonl')):
        texts[x['model'], x['n']]['SLM-OS'].append(x['text'])
        if x['run'] > 1:
            slm[x['model'], x['n']][x['boot']].append(x['ttft_ms'])
    for p in sorted(glob.glob(f'{raw}/linux-*.jsonl')):
        boot = int(os.path.basename(p).split('-')[1])
        if boot in void:
            continue
        for x in map(json.loads, open(p)):
            model, n = x['prompt'].split('.')[0].split('-')
            texts[model, int(n)]['llama.cpp'].append(x['text'])
            if x['run'] > 1:
                wall[model, int(n)][boot].append(x['wall_ttft_ms'])
                own[model, int(n)][boot].append(x['prompt_ms'])

    def boots(d):
        if any(len(v) != 5 for v in d.values()) or len(d) != 2:
            print('NOT TWO BOOTS OF FIVE:', {k: len(v) for k, v in d.items()})
        return [st.median(d[b]) for b in sorted(d)]
    for model in ('qwen', 'llama'):
        print(f'\n{model}\n\n| Prompt tokens | SLM-OS, ms | llama.cpp, ms | its own prompt time, ms | Difference | Result |\n|---|---|---|---|---|---|')
        for n in LENGTHS:
            s, w, o = (boots(d[model, n]) for d in (slm, wall, own))
            S, W, O = st.mean(s), st.mean(w), st.mean(o)
            diff = 100 * (S / W - 1)
            lead = max(s) < min(w) and diff <= -LIMIT and 100 * ((S + 1) / O - 1) <= -LIMIT
            behind = min(s) > max(w) and diff >= LIMIT
            print(f'| {n} | {S:.1f} [{min(s):g}, {max(s):g}] | {W:.1f} [{min(w):.1f}, {max(w):.1f}] | {O:.1f} | {diff:+.1f} % | '
                  f'{"SLM-OS ahead" if lead else "SLM-OS behind" if behind else "not claimed"} |')
    print()
    for key, t in sorted(texts.items()):
        kinds = {k: sorted(set(v)) for k, v in t.items()}
        if len(kinds['SLM-OS']) != 1:
            print('SLM-OS TEXT NOT CONSTANT', key, kinds['SLM-OS'])
        if [x.strip() for x in kinds['SLM-OS']] != [x.strip() for x in kinds.get('llama.cpp', [])]:
            print('text differs from llama.cpp', key, kinds)


if __name__ == '__main__':
    main()
