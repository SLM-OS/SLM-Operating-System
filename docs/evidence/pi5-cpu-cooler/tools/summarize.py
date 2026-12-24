#!/usr/bin/env python3
"""Per-boot figures of one side and their mean, sample sd and n (METHOD.md, "Figures").

usage: summarize.py <dir>
Reads <boot>-events.jsonl, <boot>-t<K>[r].jsonl and power/window-*.json (labctl power_samples
replies, matched by the window's start and end). Boots named c<N> (llama.cpp) or k<N> (SLM-OS) only.
For SLM-OS also <boot>-telnet.txt and <boot>-console.txt: the late firmware replies counted from the times must
equal the console's lines. If they don't, the boot has no figures "without delays" and its rules are judged on the times as
measured."""
import glob
import json
import re
import statistics as s
import sys
from datetime import datetime

import rules

d = sys.argv[1]
NAN = float('nan')


def ts(x):
    return datetime.fromisoformat(x.replace('Z', '+00:00')).timestamp()


power = [json.load(open(f)) for f in glob.glob(f'{d}/power/window-*.json')]
bad = 0


def watts(w):
    global bad
    for p in power:
        if abs(ts(p['since']) - ts(w['since'])) < .002 and abs(ts(p['until']) - ts(w['until'])) < .002:
            if p['coverage'] >= 0.9 and not p.get('readings_pending'):
                return p['mean_watts']
            print('coverage', p['coverage'], w['label'])
    bad += 1
    return NAN


def first_free(r):
    """First token of an SLM-OS request without late replies, by the smallest first token over all boots."""
    base = bases[(P1, str(w['threads']), 'first')]
    k = rules.late(r['prompt_ms'], base, *[rules.TOL + rules.WARM * base] * 2)
    return NAN if k is None else r['prompt_ms'] - rules.LATE * k


COLS = ('tok/s', 'own ttft ms', 'client ttft ms', 'all-in tok/s', 'pause per prompt ms', 'J/tok', 'J/tok above idle', 'W', 'idle W',
        'tok/s without delays', 'own ttft ms without delays')
P1 = '@prompt:scripts/bench/prompts/p1.txt:256'
files = sorted((f for f in glob.glob(f'{d}/*-events.jsonl') if re.search(r'/[ck]\d+-events', f)),
               key=lambda x: int(re.search(r'/[ck](\d+)-', x)[1]))
slmos = {f: rules.prompt_times(open(f.replace('-events.jsonl', '-telnet.txt')).read()) for f in files if '/k' in f}
bases = rules.smallest(slmos.values())
values, level = {}, {}
print('| Boot | Threads | requests | ' + ' | '.join(COLS) + ' | start °C | heat phase °C | highest °C | words | slow requests |')
for f in files:
    ev = [json.loads(x) for x in open(f)]
    boot = ev[0]['boot']
    win = {e['label']: e for e in ev if e['kind'] == 'window'}
    ok = {e['label']: e['why'] for e in ev if e['kind'] == 'verdict'}
    confirmed = False
    if f in slmos:
        n, odd = rules.boot_late(slmos[f], bases)
        other = 0
        try:
            lines, other, gap = rules.console_late(open(f.replace('-events.jsonl', '-console.txt'), errors='replace').read())
        except FileNotFoundError:
            lines, gap = 0, 'no console file'
        confirmed = n == lines and not odd and not gap
        print(f'{boot}: late replies {n} by the times, {lines} on the console, {other} more for other tags: ' + ('confirmed' if confirmed else
              f'NOT CONFIRMED (gap: {gap}, times that fit no number: {odd}); judged on the times as measured'))
    for e in ev:
        if e['kind'] == 'stop':
            print(f'{boot}: stopped: {e["why"].strip()}')
    names = sorted(w[:-7] for w in win if w.endswith('/decode'))
    for name in names:
        if f'{name}/idle-post' not in win:
            print(f'{boot} {name}: no idle window after the load, not counted')
            continue
        rows = [json.loads(x) for x in open(f'{d}/{boot}-{name}.jsonl')]
        if confirmed:
            rules.mark_late(rows)
        void = rules.judge(rows, ev[0]['config']['cool'])[1] or ok.get(name)  # the driver's verdict stays
        level.setdefault(rows[-1]['threads'], {})[f'{boot} {name}'] = rules.base(rows)
        q = [r for r in rows if r['kind'] == 'request' and r['phase'] == 'window']
        w = rows[-1]
        span, tok = w['t_end'] - w['t_start'], sum(r['tokens'] for r in q)
        load, idle = watts(win[f'{name}/decode']), (watts(win[f'{name}/idle-pre']) + watts(win[f'{name}/idle-post'])) / 2
        if load != load or idle != idle:
            void = void or 'no power value'
        total = [r['decode_ms'] + r['prompt_ms'] for r in q]
        v = (s.mean(255000 / r['decode_ms'] for r in q), s.mean(r['prompt_ms'] for r in q),
             s.mean((r['t_first'] - r['t_start']) * 1000 if 't_first' in r else NAN for r in q), tok / span,
             (span * 1000 - sum(total)) / len(q), load * span / tok, (load - idle) * span / tok, load, idle,
             s.mean(255000 / rules.decode(r) for r in q) if confirmed else NAN, s.mean(map(first_free, q)) if confirmed else NAN)
        temps = [r['temp'] for r in rows if r['kind'] == 'reading']
        st = [e for e in ev if e['kind'] == 'state' and e['tag'].startswith(name + '/')]
        start = next((e['temp'] for e in ev if e['kind'] == 'start-temperature'), None) if name == names[0] else st[1]['temp']
        words = {r['word'] for r in rows if r['kind'] == 'reading'} | {e['word'] for e in st}
        void = void or (words != {'0x0'} and 'throttle word') or None
        print(f'| {boot} | {name[1:]} | {len(q)} | ' + ' | '.join('-' if x != x else f'{x:.4f}' if 'J/' in c else f'{x:.2f}' for c, x in zip(COLS, v))
              + f' | {start} | {temps[0]}-{next(r["temp"] for r in rows if r.get("when") == "before window")} | '
              f'{max(temps + [e["temp"] for e in st])} | {" ".join(sorted(words))} | {sum(x > s.median(total) + 50 for x in total)} |'
              + (f' NOT COUNTED: {void}' if void else ''))
        assert {r['tokens'] for r in q} == {256} and len({r['text'] for r in q}) == 1, 'texts or token counts differ'
        if not void and len(values.get(w['threads'], [])) == 5:
            print(f'{boot} {name}: a sixth value, not used')
        elif not void:
            values.setdefault(w['threads'], []).append(v)
for k, vs in sorted(values.items()):
    print(f'\n{k} thread(s), n = {len(vs)}')
    for i, c in enumerate(COLS):
        x = [v[i] for v in vs if v[i] == v[i]]
        if not x:
            print(f'  {c}: not measured')
            continue
        print(f'  {c}{"" if len(x) == len(vs) else f" (n = {len(x)})"}: {s.mean(x):.4f} ± {s.stdev(x) if len(x) > 1 else float("nan"):.4f}  ({min(x):.4f} to {max(x):.4f})')
print('\nfast level of each window against the lowest of its thread count (1.0 % or more: conspicuous, METHOD.md)')
for k, by in sorted(level.items()):
    low = min(by.values())
    print(f'  {k} thread(s): ' + ', '.join(f'{n} {(x / low - 1) * 100:+.2f} %{" CONSPICUOUS" if x >= 1.01 * low else ""}' for n, x in by.items()))
print(f'\npower windows without a value: {bad}')
