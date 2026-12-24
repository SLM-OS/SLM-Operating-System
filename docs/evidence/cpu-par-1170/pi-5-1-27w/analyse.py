#!/usr/bin/env python3
"""Tables of the boot series with 1 to 4 threads: analyse.py <name>...

A slow mailbox reply (#1732) holds the prompt up for about 0.101 s. The delays of a
request are the whole number of 0.101 s steps by which its decode time exceeds that of
the fastest request of the same setting in the same boot. "Without the delays" is the
rate after those steps are taken off the decode time. The TTFT likewise, but against the
fastest request of the setting in all boots, since in some boots every one was held up."""
import collections
import json
import statistics as st
import sys

D = 0.101
boots = {n: json.load(open(f'{n}.json')) for n in sys.argv[1:]}
per = collections.defaultdict(dict)
allr = collections.defaultdict(list)
F0 = {k: min(r['ttft_ms'] for b in boots.values() for r in b['requests'] if r['step'] == str(k)) for k in range(1, 5)}
for n, b in boots.items():
    for k in range(1, 5):
        rs = [r for r in b['requests'] if r['step'] == str(k) and r['counted']]
        same = [r for r in b['requests'] if r['step'] == str(k)]
        t = [256 / r['tok_s'] for r in rs]
        t0 = min(256 / r['tok_s'] for r in same)
        d = [round((x - t0) / D) for x in t]
        f = [round((r['ttft_ms'] - F0[k]) / 1000 / D) for r in rs]
        clean = [256 / (x - i * D) for x, i in zip(t, d)]
        temps = [x[2] for x in b['thermal'] if x[1].startswith(f'{k} thread')]
        per[k][n] = dict(raw=st.mean(r['tok_s'] for r in rs), clean=st.mean(clean),
                         ttft=st.mean(r['ttft_ms'] for r in rs),
                         ttft_clean=st.mean(r['ttft_ms'] - 101 * i for r, i in zip(rs, f)),
                         delays=sum(d) + sum(f), secs=sum(r['total_ms'] for r in rs) / 1000, temp=max(temps),
                         residue=max(abs((x - t0) / D - i) for x, i in zip(t, d)))
        allr[k] += [r['tok_s'] for r in rs]


def ms(v, p=2):
    return f'{st.mean(v):.{p}f} ± {st.stdev(v):.{p}f}'


print('| boot | order | ' + ' | '.join(f'{k} thr. raw / without' for k in range(1, 5)) + ' | 4-3 raw | 4-3 without | words | °C |')
print('|---|---|' + '---:|' * 8)
for n, b in boots.items():
    print(f'| {n} | {" ".join(b["steps"])} | ' + ' | '.join(f'{per[k][n]["raw"]:.2f} / {per[k][n]["clean"]:.2f}' for k in range(1, 5))
          + f' | {per[4][n]["raw"] - per[3][n]["raw"]:+.2f} | {per[4][n]["clean"] - per[3][n]["clean"]:+.2f}'
          + f' | {", ".join(sorted({t[4].split()[0] for t in b["thermal"]}))} | {max(t[2] for t in b["thermal"])} |')
print()
print('| threads | decode as measured | without delays | TTFT ms | TTFT without | delays | per s | single requests | max °C |')
print('|---:|' + '---:|' * 8)
for k in range(1, 5):
    p = list(per[k].values())
    g = lambda x: [q[x] for q in p]
    print(f'| {k} | {ms(g("raw"))} | {ms(g("clean"))} | {ms(g("ttft"), 0)} | {ms(g("ttft_clean"), 0)} | {sum(g("delays"))} | '
          f'{sum(g("delays")) / sum(g("secs")):.3f} | {min(allr[k]):.2f}-{max(allr[k]):.2f}, sd {st.stdev(allr[k]):.2f} | {max(g("temp"))} |')
for x in ('raw', 'clean', 'ttft', 'ttft_clean'):
    d = [per[4][n][x] - per[3][n][x] for n in boots]
    print(f'4 minus 3, {x}: {ms(d)} (n={len(d)}; {", ".join(f"{v:+.2f}" for v in d)}); t={st.mean(d) / (st.stdev(d) / len(d) ** .5):.2f}')
print('largest distance of a delay from a whole step:', {k: round(max(q['residue'] for q in per[k].values()), 2) for k in per})
print('all texts the reference:', all(r['same_text'] for b in boots.values() for r in b['requests']), sum(len(b['requests']) for b in boots.values()), 'requests')
