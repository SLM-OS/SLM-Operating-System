#!/usr/bin/env python3
"""Figures beside the counted ones: fast levels, energy without the fan (calculated), and how much c5 weighs with 1 thread.

usage: extra_figures.py levels|fan|c5 <llama dir> <slmos dir>
levels: fast level of every window in ms. fan: J/token less FAN watts over the time per token; FAN is the probe's single pass.
c5: the 1-thread decode comparison with and without c5, whose fast level is 1.4 % above the lowest. It changes no counted figure."""
import contextlib
import io
import os
import runpy
import statistics as s
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rules  # noqa: E402

FAN = 1.0
what, llama, slmos = sys.argv[1:4]


def tool(name, *args):
    sys.argv = [name, *args]
    with contextlib.redirect_stdout(io.StringIO()):
        return runpy.run_path(f'{HERE}/{name}')


a, b = tool('summarize.py', llama), tool('summarize.py', slmos)
if what == 'levels':
    print('Fast level of every window, ms for 255 decoded tokens (METHOD.md, "Slowdowns"), and its distance from the lowest boot of the side.')
    print('On SLM-OS late replies are taken off for confirmed boots only (k1, k2, k4). No boot is discarded for its fast level.\n')
    for side, g in (('llama.cpp', a), ('SLM-OS', b)):
        for k, by in sorted(g['level'].items()):
            low = min(by.values())
            print(f'{side:9} {k} thread(s): ' + ', '.join(f'{n.split()[0]} {x:.1f} ({(x / low - 1) * 100:+.2f} %)' for n, x in by.items()))
elif what == 'fan':
    print(f'CALCULATED, not measured: J/token of the counted windows less {FAN} W of fan power (one pass on Pi OS: 0.97 to 1.02 W), for both sides.\n')
    print('| Threads | llama.cpp | SLM-OS | SLM-OS / llama.cpp | as measured |\n|---:|---:|---:|---:|---:|')
    j, r = a['COLS'].index('J/tok'), a['COLS'].index('all-in tok/s')
    for k in sorted(a['values']):
        x, y = ([v[j] - FAN / v[r] for v in g['values'][k]] for g in (a, b))
        m = s.mean(v[j] for v in b['values'][k]) / s.mean(v[j] for v in a['values'][k])
        print(f'| {k} | {s.mean(x):.4f} ± {s.stdev(x):.4f} (n = {len(x)}) | {s.mean(y):.4f} ± {s.stdev(y):.4f} (n = {len(y)}) | {s.mean(y) / s.mean(x):.3f} | {m:.3f} |')
else:
    welch = tool('compare.py', llama, slmos)['welch']
    x = [v[0] for v in a['values'][1]]
    rules.judge = lambda rows, cool=None: (None, None)
    every = [v[0] for v in tool('summarize.py', slmos)['values'][1]]
    print('CALCULATED, no counted figure changes: decode with 1 thread, with and without c5 (tok/s)\n')
    print('| SLM-OS windows | llama.cpp boots | llama.cpp | SLM-OS | difference | overlap | Welch p | shown by the rule |\n|---|---|---:|---:|---:|---|---:|---|')
    for name, y in (('counted (n = 4)', [v[0] for v in b['values'][1]]), ('every (n = 5)', every)):
        for boots, z in (('c1 to c5', x), ('c1 to c4', x[:4])):
            r, p = s.mean(y) / s.mean(z), welch(z, y)
            over = min(z) <= max(y) and min(y) <= max(z)
            print(f'| {name} | {boots} | {s.mean(z):.2f} | {s.mean(y):.2f} | {(r - 1) * 100:+.2f} % | {"yes" if over else "no"} | {p:.1e} | '
                  f'{"yes" if not over and p < .01 and abs(r - 1) >= .03 else "no"} |')
