#!/usr/bin/env python3
"""Tables of the heat and energy run: energy.py <name>   (reads <name>.json and <name>-power.json)

The energy of a window is labctl's figure for exactly the driver's window. It holds whole
prompts: prefill, decode, the mailbox delays (#1732) and the short pause between two prompts.
J/token = energy / generated tokens. "Above idle" takes the idle power off for the whole
window. "After the step" means: after the slowdown of about 1 % (README), judged by the
decode time less whole delays of 101 ms, against the times found in run B."""
import json
import statistics as st
import sys

D = 101.0
FAST = {1: 5760.5, 2: 3716.9, 3: 2951.4, 4: 2928.3}   # tables-by-state.txt
SLOW = {1: 5827.7, 2: 3753.8, 3: 2985.8, 4: 2970.1}
n = sys.argv[1]
b = json.load(open(f'{n}.json'))
power = {(w['since'][:23], w['until'][:23]): w for w in json.load(open(f'{n}-power.json'))}


def ms(v, p=2):
    return f'{st.mean(v):.{p}f} ± {st.stdev(v):.{p}f}'


for r in b['requests']:
    r['ms'] = 256000 / r['tok_s']
    fits = []
    for state, base in (('before', FAST), ('after', SLOW)):
        d = max(0, round((r['ms'] - base[r['threads']]) / D))
        fits.append((abs(r['ms'] - base[r['threads']] - D * d), state, d))
    _, r['state'], r['d'] = min(fits)
    r['clean'] = r['ms'] - D * r['d']

heat = [r for r in b['requests'] if r['step'] == 'heat']
hot = [r for r in heat if r['state'] == 'after']
step = next(i for i, r in enumerate(heat) if r['state'] == 'after')
print('## Heat: 4 threads back to back\n')
print(f'{len(heat)} prompts with the uncounted first one; before the step: 1 to {step}; after it: {step + 1} to {len(heat)}, '
      f'all of them after: {all(r["state"] == "after" for r in heat[step:])}')
print(f'the step: request at {heat[step]["start"][11:19]}, {heat[step].get("temp")} °C after it\n')
print('| requests | decode ms, as measured | without the delays | min-max without | delays | °C |')
print('|---|---:|---:|---:|---:|---:|')
for name, rs in (('before the step', heat[:step]), ('first 20 after it', hot[:20]), ('last 20', hot[-20:]), ('all after it', hot)):
    t = [r['temp'] for r in rs if 'temp' in r]
    print(f'| {name} ({len(rs)}) | {ms([r["ms"] for r in rs], 1)} | {ms([r["clean"] for r in rs], 1)} | '
          f'{min(r["clean"] for r in rs):.0f}-{max(r["clean"] for r in rs):.0f} | {sum(r["d"] for r in rs)} | {min(t)}-{max(t)} |')
w = next(w for w in b['windows'] if w['step'] == 'heat')
s = power[w['since'][:23], w['until'][:23]]['samples']
print('\nmean W per minute:', ' '.join(f'{st.mean(x["watts"] for x in s[i:i + 6]):.2f}' for i in range(0, 60, 6)))
rec = [r for r in b['requests'] if r['step'] == '4']
print('\nafter 300 s idle, 4 threads:', '; '.join(f'{r["start"][11:19]} {r["ms"]:.0f} ms {r["d"]} delays {r["state"]} {r["temp"]} °C' for r in rec))

idle = {}
for k, p in power.items():
    if p['mean_watts'] < 7:
        idle['cool' if '07:29' in k[0] else 'warm'] = p
I = {k: p['mean_watts'] for k, p in idle.items()}
print('\n## Energy\n')
for k, p in idle.items():
    print(f'idle, {k}: {p["mean_watts"]} W over {p["window_seconds"]:.0f} s ({p["min_watts"]}-{p["max_watts"]}), coverage {p["coverage"]}, gaps {p["gap_count"]}')
print('\n| window | since UTC | s | prompts | after the step | delays | decode tok/s | without delays | W | J | coverage, gaps | J/token | above idle (cool) | above idle (warm) | all-in tok/s |')
print('|---|---|' + '---:|' * 13)
rows = {}
for w in b['windows']:
    if w['step'][0] != 'e':
        continue
    p = power[w['since'][:23], w['until'][:23]]
    rs = [r for r in b['requests'] if r['step'] == w['step'] and r['counted'] and w['since'] <= r['start'] <= w['until']]
    assert len(rs) == w['prompts'], (w, len(rs))
    k = w['threads']
    e = dict(jt=p['energy_joules'] / w['tokens'], w=p['mean_watts'], raw=st.mean(r['tok_s'] for r in rs),
             clean=st.mean(256000 / r['clean'] for r in rs), all=w['tokens'] / w['seconds'], d=sum(r['d'] for r in rs))
    for i in I:
        e[i] = (p['energy_joules'] - I[i] * p['window_seconds']) / w['tokens']
    rows.setdefault(k, []).append(e)
    after = sum(r['state'] == 'after' for r in rs)
    print(f'| {k} threads, {len(rows[k])} | {w["since"][11:19]} | {w["seconds"]:.1f} | {w["prompts"]} | {after} of {len(rs)} | {e["d"]} | '
          f'{e["raw"]:.2f} | {e["clean"]:.2f} | {e["w"]:.2f} | {p["energy_joules"]:.1f} | {p["coverage"]}, {p["gap_count"]} | '
          f'{e["jt"]:.4f} | {e["cool"]:.4f} | {e["warm"]:.4f} | {e["all"]:.2f} |')
print('\n| threads | windows | W | J/token | above idle (cool) | above idle (warm) | decode tok/s | without delays | all-in tok/s |')
print('|---:|' + '---:|' * 8)
for k in sorted(rows):
    f = lambda x, p: ms([e[x] for e in rows[k]], p) if len(rows[k]) > 1 else f'{rows[k][0][x]:.{p}f}'
    print(f'| {k} | {len(rows[k])} | {f("w", 2)} | {f("jt", 4)} | {f("cool", 4)} | {f("warm", 4)} | {f("raw", 2)} | {f("clean", 2)} | {f("all", 2)} |')
print('\n4 minus 3 threads by pair:')
for x, p in (('jt', 4), ('cool', 4), ('warm', 4), ('w', 2), ('raw', 2), ('clean', 2), ('all', 2)):
    d = [f[x] - t[x] for t, f in zip(rows[3], rows[4])]
    print(f'  {x}: {ms(d, p)} ({100 * st.mean(d) / st.mean(t[x] for t in rows[3]):+.1f} %); ' + ', '.join(f'{v:+.{p}f}' for v in d))
print('\nwords:', {t[4] for t in b['thermal']}, len(b['thermal']), 'readings; all texts the reference:',
      all(r['same_text'] for r in b['requests']), len(b['requests']), 'requests')
