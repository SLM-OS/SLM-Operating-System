#!/usr/bin/env python3
"""Recompute the baseline tables from the raw files. usage: baseline_tables.py <raw-dir>

Reads linux-<c>-<model>.{llama,ollama}.jsonl, slmos-runs.jsonl, windows.jsonl,
gputemp-<c>.txt and power/samples-*.json (written by
docs/evidence/power-1543/tools/collect.py from the session log).
Writes ../runs.csv (every speed run in order, with the GPU temperature before
and after) and ../windows.csv, and prints:
  - speed: per boot the median of the warm runs, then the median [min-max] of boots;
  - drift: last warm run over first warm run of each series, per boot;
  - energy per token, median [min-max] of boots.
Decode is the rate after the first token on every side. Time to first token is
SLM-OS's own and the HTTP client's wall time on Linux.
Energy is a trapezoid over the readings; coverage counts the time between
readings more than 2 s apart as lost, and a window under 0.9 is not used."""
import collections
import csv
import glob
import json
import os
import statistics as st
import sys
from bisect import bisect_left
from datetime import datetime

raw = sys.argv[1]
MAXGAP = 2.0
PROMPTS = ('p1', 'L512', 'L2048')
RUNTIMES = ('SLM-OS', 'llama.cpp', 'Ollama')


def ts(s):
    return datetime.fromisoformat(s.replace('Z', '+00:00')).timestamp()


def temps(cycle):
    p = f'{raw}/gputemp-{cycle}.txt'
    if not os.path.exists(p):
        return []
    rows = [x.split() for x in open(p)]
    return [(float(r[0]), float(r[1]) / 1000) for r in rows if len(r) == 2]


def at(t, x):
    if not t:
        return None
    i = min(max(bisect_left(t, (x,)), 0), len(t) - 1)
    return t[i][1]


runs = []
for f in sorted(glob.glob(f'{raw}/linux-*.jsonl')):
    _, cyc, rest = os.path.basename(f).split('-')
    model, rt, _ = rest.split('.')
    t = temps(cyc)
    for line in open(f):
        d = json.loads(line)
        end = ts(d['date_utc'])
        n = d.get('predicted_n') or d.get('eval_count')
        ms = d.get('predicted_ms') or d.get('eval_ms')
        runs.append(dict(side='linux', cycle=int(cyc), model=model, runtime={'llama': 'llama.cpp', 'ollama': 'Ollama'}[rt],
                         prompt=d['prompt'].split('.')[0], run=d['run'], ttft_ms=d['wall_ttft_ms'],
                         decode_tok_s=(n - 1) / (ms / 1000), tokens=n, end=end,
                         gpu_c_before=at(t, end - d['wall_total_ms'] / 1000), gpu_c_after=at(t, end)))
if os.path.exists(f'{raw}/slmos-runs.jsonl'):
    for line in open(f'{raw}/slmos-runs.jsonl'):
        d = json.loads(line)
        runs.append(dict(side='slmos', cycle=d['cycle'], model=d['model'], runtime='SLM-OS', prompt=d['prompt'], run=d['run'],
                         ttft_ms=d['prompt_ms'], decode_tok_s=d['decode_tok_s'], tokens=d['tokens'], end=d['t_end'],
                         gpu_c_before=d['gpu_c_before'], gpu_c_after=d['gpu_c_after']))
runs.sort(key=lambda r: r['end'])
cols = ['side', 'cycle', 'model', 'runtime', 'prompt', 'run', 'ttft_ms', 'decode_tok_s', 'tokens', 'gpu_c_before', 'gpu_c_after', 'end']
with open(f'{raw}/../runs.csv', 'w', newline='') as f:
    o = csv.writer(f)
    o.writerow(cols)
    for r in runs:
        o.writerow([f'{r[c]:.3f}' if isinstance(r[c], float) else r[c] for c in cols])

S = {}
for f in glob.glob(f'{raw}/power/samples-*.json'):
    d = json.load(open(f))
    if len(d['samples']) == d['sample_count']:
        S.update((ts(s['at']), s['watts']) for s in d['samples'])
S = sorted(S.items())
T = [p[0] for p in S]


def window(a, b):
    i, j = bisect_left(T, a), bisect_left(T, b)
    if not T or i == 0 or j >= len(T):
        return None

    def w(x, k):
        (t0, w0), (t1, w1) = S[k - 1], S[k]
        return w0 + (w1 - w0) * (x - t0) / (t1 - t0)
    p = [(a, w(a, i))] + S[i:j] + [(b, w(b, j))]
    edge = [S[i - 1]] + S[i:j] + [S[j]]
    lost = sum(min(y[0], b) - max(x[0], a) for x, y in zip(edge, edge[1:]) if y[0] - x[0] > MAXGAP)
    e = sum((y[0] - x[0]) * (x[1] + y[1]) / 2 for x, y in zip(p, p[1:]))
    return dict(joules=e, watts=e / (b - a), coverage=1 - lost / (b - a))


# void.txt: "<cycle> <label> <reason>", windows that something else disturbed
void = {tuple(x.split()[:2]) for x in open(f'{raw}/void.txt')} if os.path.exists(f'{raw}/void.txt') else set()
wins = []
for line in open(f'{raw}/windows.jsonl'):
    d = json.loads(line)
    r = window(ts(d['since']), ts(d['until']))
    if r is None or (str(d['cycle']), d['label']) in void:
        print('window not used (void or no samples):', d['cycle'], d['label'])
        continue
    r.update(cycle=d['cycle'], label=d['label'], since=d['since'], until=d['until'], seconds=d['seconds'], tokens=d.get('tokens'))
    if r['tokens']:
        r['j_tok'] = r['joules'] / r['tokens']
    if r['coverage'] < 0.9:
        print('coverage under 0.9:', d['cycle'], d['label'], round(r['coverage'], 3))
    wins.append(r)
wc = ['cycle', 'label', 'since', 'until', 'seconds', 'coverage', 'joules', 'watts', 'tokens', 'j_tok']
with open(f'{raw}/../windows.csv', 'w', newline='') as f:
    o = csv.writer(f)
    o.writerow(wc)
    for r in wins:
        o.writerow([f'{r[c]:.4f}' if isinstance(r.get(c), float) else r.get(c, '') for c in wc])


def mm(v, p=2):
    v = [x for x in v if x is not None]
    return f'{st.median(v):.{p}f} [{min(v):.{p}f}-{max(v):.{p}f}] n={len(v)}' if v else '-'


key = collections.defaultdict(list)
for r in runs:
    if r['run'] > 1:
        key[r['model'], r['prompt'], r['runtime'], r['cycle']].append(r)
cycles = sorted({r['cycle'] for r in runs})
for what, p in (('ttft_ms', 1), ('decode_tok_s', 2)):
    print(f'\n### {what}: median [min-max] of per-boot medians\n\n| model | prompt | ' + ' | '.join(RUNTIMES) + ' |\n|---|---|---|---|---|')
    for m in ('qwen', 'llama'):
        for q in PROMPTS:
            cells = [mm([st.median(x[what] for x in key[m, q, rt, c]) for c in cycles if key.get((m, q, rt, c))], p) for rt in RUNTIMES]
            print(f'| {m} | {q} | ' + ' | '.join(cells) + ' |')
print('\n### drift: decode of run 6 over run 2, median [min-max] of boots; GPU C at the start and end of the series\n\n| model | prompt | runtime | ratio | C |\n|---|---|---|---|---|')
for m in ('qwen', 'llama'):
    for q in PROMPTS:
        for rt in RUNTIMES:
            s = [key[m, q, rt, c] for c in cycles if key.get((m, q, rt, c))]
            if s:
                print(f'| {m} | {q} | {rt} | {mm([x[-1]["decode_tok_s"] / x[0]["decode_tok_s"] for x in s], 4)} | '
                      f'{mm([x[0]["gpu_c_before"] for x in s], 1)} to {mm([x[-1]["gpu_c_after"] for x in s], 1)} |')
print('\n### energy, p1 with 256 tokens: J per token and mean W, median [min-max] of boots\n\n| model | runtime | J/token | W decoding | W idle, model loaded |\n|---|---|---|---|---|')
for m in ('qwen', 'llama'):
    for rt, pre in (('SLM-OS', f'slmos-{m}'), ('llama.cpp', f'linux-llama-{m}'), ('Ollama', f'linux-ollama-{m}')):
        w = [r for r in wins if r['label'].startswith(pre + '/') and r['coverage'] >= 0.9]
        print(f'| {m} | {rt} | {mm([r["j_tok"] for r in w if r["tokens"]], 4)} | {mm([r["watts"] for r in w if r["tokens"]])} | '
              f'{mm([r["watts"] for r in w if "/idle" in r["label"]])} |')
