#!/usr/bin/env python3
"""Recompute every figure from the raw files. usage: analyze_39.py <raw-dir>

#1543's analyze.py with #39's comparisons and a time-to-first-token table.

Reads raw/power/samples-*.json (labctl power_samples with every reading),
raw/windows.jsonl (window limits, tokens) and raw/calls.jsonl (power_on stamp,
serial prompt arrival). Writes raw/../windows.csv (one line per window) and
prints the summary tables (mean, sample sd, n, worst coverage, longest gap).

Energy: trapezoid over the readings, linear interpolation at the window's
edges. Coverage: share of the window between readings at most 2 s apart
(labctl's own rule allows 15 s; this one is stricter). A window with coverage
under 0.9 is not used.

Pi SLM-OS decode: windows.jsonl holds the decode part of its one request; the
window used here is the whole request (prompt processing included), so that it
matches the Linux windows (LOG.md, review round 1).

Jetson decode comparisons must also hold in each third of the window, because
power drifts within it (LOG.md, review round 1)."""
import csv
import glob
import json
import math
import os
import statistics as st
import sys
from bisect import bisect_left
from collections import defaultdict
from datetime import datetime, timezone

raw = sys.argv[1]
MAXGAP = 2.0


def ts(s):
    return datetime.fromisoformat(s.replace('Z', '+00:00')).timestamp()


samples = defaultdict(dict)
for f in glob.glob(f'{raw}/power/samples-*.json'):
    d = json.load(open(f))
    if len(d['samples']) != d['sample_count']:
        print('skipped (averaged into buckets):', f)
        continue
    for s in d['samples']:
        samples[d['sbc_name']][ts(s['at'])] = s['watts']
S = {k: sorted(v.items()) for k, v in samples.items()}


def window(sbc, a, b):
    pts = S.get(sbc, [])
    t = [p[0] for p in pts]
    i, j = bisect_left(t, a), bisect_left(t, b)
    if not t or i == 0 or j >= len(t):
        return None

    def at(x, k):
        (t0, w0), (t1, w1) = pts[k - 1], pts[k]
        return w0 + (w1 - w0) * (x - t0) / (t1 - t0)
    inner = pts[i:j]
    p = [(a, at(a, i))] + inner + [(b, at(b, j))]
    edge = [pts[i - 1]] + inner + [pts[j]]
    gaps = [(min(y[0], b) - max(x[0], a), y[0] - x[0]) for x, y in zip(edge, edge[1:])]
    lost = sum(c for c, g in gaps if g > MAXGAP)
    e = sum((y[0] - x[0]) * (x[1] + y[1]) / 2 for x, y in zip(p, p[1:]))
    w = [x[1] for x in inner]
    return dict(seconds=b - a, joules=e, watts=e / (b - a), min=min(w), max=max(w), samples=len(w),
                coverage=1 - lost / (b - a), gaps=sum(g > MAXGAP for _, g in gaps), longest_s=max(g for _, g in gaps))


rows = []
for line in open(f'{raw}/windows.jsonl'):
    w = json.loads(line)
    if w['label'].endswith('/boot-network') or w.get('void'):
        continue
    sbc = 'pi-5-2' if w['label'].startswith('pi-') else 'jetson-nano-1'
    if w['label'] == 'pi-slmos-smol/decode':
        q = w['requests'][0]
        w['since'] = datetime.fromtimestamp(ts(w['until']) - q['total_ms'] / 1000, timezone.utc).isoformat(
            timespec='milliseconds').replace('+00:00', 'Z')
    r = window(sbc, ts(w['since']), ts(w['until']))
    if r is None:
        print('no samples for', w['cycle'], w['label'])
        continue
    reqs = w.get('requests') or []
    r.update(cycle=w['cycle'], label=w['label'], since=w['since'], until=w['until'], tokens=w.get('tokens'))
    if reqs:
        use = reqs[1:] if len(reqs) > 1 else reqs
        r['tok_s'] = st.mean((q['tokens'] - 1) / (q['decode_ms'] / 1000) for q in use)  # D1's definition
        r['decode_share'] = sum(q['decode_ms'] for q in use) / 1000 / r['seconds']
    rows.append(r)

# boots: raw/boots.jsonl {cycle, label, sbc, on, until}; made by boots.py from calls.jsonl
for line in (open(f'{raw}/boots.jsonl') if os.path.exists(f'{raw}/boots.jsonl') else ()):
    b = json.loads(line)
    r = window(b['sbc'], ts(b['on']), ts(b['until']))
    if r is None:
        print('no samples for boot', b)
        continue
    r.update(cycle=b['cycle'], label=b['label'], since=b['on'], until=b['until'])
    rows.append(r)

by = {(r['label'], r['cycle']): r for r in rows}
for r in rows:
    if r.get('tokens'):
        base = r['label'].rsplit('/', 1)[0]
        r['j_tok'] = r['joules'] / r['tokens']
        pre, post = by.get((base + '/idle-pre', r['cycle'])), by.get((base + '/idle-post', r['cycle']))
        if pre and post:
            r['idle_w'] = (pre['watts'] + post['watts']) / 2
            r['j_tok_net'] = (r['watts'] - r['idle_w']) * r['seconds'] / r['tokens']

# the Jetson decode windows in thirds: power drifts up within a window
for r in rows:
    if r['label'].endswith('/decode') and 'idle_w' in r:
        a, d = ts(r['since']), r['seconds'] / 3
        rate = r['tokens'] / r['seconds']
        r['thirds'] = []
        for k in range(3):
            w = window('jetson-nano-1', a + k * d, a + (k + 1) * d)['watts']
            r['thirds'].append(dict(watts=w, j_tok=w / rate, j_tok_net=(w - r['idle_w']) / rate))

cols = ['cycle', 'label', 'since', 'until', 'seconds', 'samples', 'coverage', 'gaps', 'longest_s', 'joules', 'watts',
        'min', 'max', 'tokens', 'tok_s', 'decode_share', 'j_tok', 'idle_w', 'j_tok_net']
with open(f'{raw}/../windows.csv', 'w', newline='') as f:
    o = csv.writer(f)
    o.writerow(cols)
    for r in sorted(rows, key=lambda r: r['since']):
        o.writerow([f'{r[c]:.4f}' if isinstance(r.get(c), float) else r.get(c, '') for c in cols])

G = defaultdict(list)
for r in rows:
    if r['coverage'] < 0.9:
        print('NOT USED (coverage):', r['cycle'], r['label'], r['coverage'])
        continue
    G[r['label']].append(r)
    if 'j_tok_net' in r:
        G[r['label'].replace('/decode', '/idle-loaded')].append(
            dict(watts=r['idle_w'], coverage=1, longest_s=0, cycle=r['cycle'], derived=True))


def ms(v, d):
    return f'{st.mean(v):.{d}f} ± {st.stdev(v):.{d}f}' if len(v) > 1 else f'{v[0]:.{d}f}'


print(f'\n{"label":34} {"figure":14} {"mean ± sd":>20} n  [min max]  worst cov, longest gap s')
for k in sorted(G):
    for c, d in (('watts', 2), ('seconds', 1), ('joules', 0), ('tok_s', 2), ('decode_share', 3), ('j_tok', 4),
                 ('j_tok_net', 4)):
        v = [r[c] for r in G[k] if c in r]
        if not v or (c in ('seconds', 'joules') and 'boot' not in k):
            continue
        print(f'{k:34} {c:14} {ms(v, d):>20} {len(v)}  [{min(v):.{d}f} {max(v):.{d}f}]  '
              f'{min(r["coverage"] for r in G[k]):.3f}, {max(r["longest_s"] for r in G[k]):.2f}')


def betai(a, b, x):
    """regularized incomplete beta by numeric integration (no scipy here)"""
    n = 20000
    # substitute t = x*u^(1/a) to remove the endpoint singularity
    s = sum((1 - x * ((i + .5) / n) ** (1 / a)) ** (b - 1) for i in range(n)) / n
    return x ** a / a * s / math.exp(math.lgamma(a) + math.lgamma(b) - math.lgamma(a + b))


def welch(x, y):
    vx, vy = st.variance(x) / len(x), st.variance(y) / len(y)
    t = (st.mean(x) - st.mean(y)) / math.sqrt(vx + vy)
    df = (vx + vy) ** 2 / (vx ** 2 / (len(x) - 1) + vy ** 2 / (len(y) - 1))
    return t, df, betai(df / 2, .5, df / (df + t * t))


print('\ndrift within the Jetson decode windows: mean watts of each third, averaged over the cycles')
for k in sorted(G):
    if all('thirds' in r for r in G[k]):
        v = [st.mean(r['thirds'][i]['watts'] for r in G[k]) for i in range(3)]
        print(f'{k:34} {v[0]:.2f} {v[1]:.2f} {v[2]:.2f}  last/first {100 * (v[2] / v[0] - 1):+.1f} %')

def shown(x, y):
    return (max(x) < min(y) or max(y) < min(x)) and welch(x, y)[2] < .01


print('\ncomparisons (rule: ranges do not overlap and Welch p < 0.01; Jetson decode: also in each third of the window)')
DEC = ('watts', 'tok_s', 'j_tok', 'j_tok_net')
BEF, AUTO, FIX = 'slmos-before', 'slmos-after', 'slmos-fixed'
M25, MAX = [[f'linux-{m}-{r}' for r in ('llama', 'ollama')] for m in ('25w', 'maxn')]
PAIRS = [(f'{AUTO}/idle-shell', f'{BEF}/idle-shell', 'watts')]
PAIRS += [(f'{s}/idle-shell', f'linux-{m}/idle-login', 'watts') for s in (AUTO, BEF) for m in ('25w', 'maxn')]
for x, y in [(AUTO, BEF), (FIX, BEF), (AUTO, FIX)] + [(AUTO, q) for q in M25 + MAX] + [(FIX, q) for q in MAX]:
    PAIRS += [(f'{x}/idle-loaded', f'{y}/idle-loaded', 'watts')] + [(f'{x}/decode', f'{y}/decode', c) for c in DEC]
for a, b, c in PAIRS:
    x, y = [r[c] for r in G[a] if c in r], [r[c] for r in G[b] if c in r]
    if len(x) < 2 or len(y) < 2:
        continue
    t, df, p = welch(x, y)
    verdict = 'separated' if shown(x, y) else 'NOT SHOWN'
    if c != 'tok_s' and 'thirds' in G[a][0] and 'thirds' in G[b][0]:
        parts = [([r['thirds'][i][c] for r in G[a]], [r['thirds'][i][c] for r in G[b]]) for i in range(3)]
        if verdict == 'separated' and not all(shown(*q) for q in parts):
            verdict = 'NOT SHOWN (window-dependent)'
        verdict += '  thirds ' + ' '.join(f'{100 * (st.mean(q[0]) / st.mean(q[1]) - 1):+.1f}%' for q in parts)
    print(f'{a:24} vs {b:28} {c:10} diff {st.mean(x) - st.mean(y):+9.3f} ({100 * (st.mean(x) / st.mean(y) - 1):+6.1f} %) '
          f'p={p:.1e} {verdict}')

print('\nprompt time as each runtime reports it, ms: request 1 (from idle clocks in auto mode), later requests')
P = defaultdict(lambda: ([], []))
for line in open(f'{raw}/windows.jsonl'):
    w = json.loads(line)
    if w['label'].endswith('/decode') and not w.get('void'):
        q = [r['prompt_ms'] for r in w['requests']]
        P[w['label']][0].append(q[0])
        P[w['label']][1].append(st.mean(q[1:]))
for k in sorted(P):
    print(f'{k:34} {ms(P[k][0], 1):>16}   {ms(P[k][1], 1):>16}   n={len(P[k][0])}')
