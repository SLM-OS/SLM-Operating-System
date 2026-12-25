#!/usr/bin/env python3
"""The results under the rule for late replies as it was before the series: one tag, limit for decodes 12 ms + 1.2 %.

usage: original_rule.py <llama dir> <slmos dir>
Written after the data had been seen, for comparison only; no counted figure changes. summarize.py and compare.py run unchanged with the
constants of rules.py set back. First the late replies by both rules, then the summary and the comparison by the original one."""
import contextlib
import glob
import io
import os
import re
import runpy
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rules  # noqa: E402

llama, slmos = sys.argv[1:3]
AMENDED = rules.TAGS, rules.WARM_DECODE, rules.MOST
ORIGINAL = ('0x00030046',), rules.WARM, float('inf')


def use(values):
    rules.TAGS, rules.WARM_DECODE, rules.MOST = values


def run(tool, *args):
    sys.argv = [tool, *args]
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        runpy.run_path(f'{HERE}/{tool}')
    return out.getvalue()


def verdicts(text):
    rows = [[x.strip() for x in line.split('|')[1:-1]] for line in text.splitlines() if re.match(r'\| \d', line)]
    return {(r[0], r[1]): (r[5], r[7], r[8]) if len(r) == 9 else ('-', '-', r[-1]) for r in rows if 'without delays' not in r[1]}


print('Late replies by the times (times that fit no number) / on the console\n')
print('| Boot | rule before the series | tags amended only | limit amended only | both, as counted |\n|---|---|---|---|---|')
boots = sorted(f for f in glob.glob(f'{slmos}/k*-telnet.txt') if re.search(r'/k\d-telnet', f))
times = {f: rules.prompt_times(open(f).read()) for f in boots}
bases = rules.smallest(times.values())
for f in boots:
    cells = []
    for values in (ORIGINAL, (AMENDED[0], *ORIGINAL[1:]), (ORIGINAL[0], *AMENDED[1:]), AMENDED):
        use(values)
        n, odd = rules.boot_late(times[f], bases)
        lines, _, gap = rules.console_late(open(f.replace('-telnet', '-console'), errors='replace').read())
        cells.append(f'{n} ({len(odd)}) / {lines} {"confirmed" if n == lines and not odd and not gap else "no"}')
    print(f'| {os.path.basename(f)[:2]} | ' + ' | '.join(cells) + ' |')
use(AMENDED)
amended = verdicts(run('compare.py', llama, slmos))
use(ORIGINAL)
print('\nSLM-OS by the rule before the series\n')
print(run('summarize.py', slmos).split('\nfast level')[0])
text = run('compare.py', llama, slmos)
print('\nSLM-OS against llama.cpp by the rule before the series\n\n' + text)
before = verdicts(text)
print('Verdicts that differ from comparison.txt (difference, Welch p, shown), before -> as counted:')
for key in amended:
    if before[key][2] != amended[key][2]:
        print(f'  {key[0]} thread(s), {key[1]}: {before[key]} -> {amended[key]}')
