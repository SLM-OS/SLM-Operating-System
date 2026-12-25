#!/usr/bin/env python3
"""late_limit_check.py for the ten boots of ../cpu-par-1170/speed-pi-5-2 (two images, main and branch, each with its own bases)."""
import contextlib
import glob
import io
import os
import runpy
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rules  # noqa: E402

sys.argv = ['late_limit_check.py']
with contextlib.redirect_stdout(io.StringIO()):
    candidate = runpy.run_path(f'{HERE}/late_limit_check.py')['candidate']
D = f'{HERE}/../../cpu-par-1170/speed-pi-5-2'
for image in ('main', 'branch'):
    files = sorted(glob.glob(f'{D}/b*-{image}-telnet.txt'))
    times = {f: rules.prompt_times(open(f).read()) for f in files}
    bases = rules.smallest(times.values())
    for f in files:
        text = open(f.replace('-telnet', '-console'), errors='replace').read()
        tag, other, gap = rules.console_late(text)
        also = text.split('Debug Shell', 1)[-1].count('slow reply to tag 0x00030004, ')
        res = [rules.boot_late(times[f], bases), candidate(times[f], bases)]
        ok = ['confirmed' if n == c and not odd and not gap else 'NOT confirmed' for (n, odd), c in zip(res, (tag, tag + also))]
        print(f'{os.path.basename(f)[:3]} {image}: console {tag} + {also}, other tags {other - also}; in force {res[0][0]} {res[0][1]} {ok[0]}; '
              f'candidate {res[1][0]} {res[1][1]} {ok[1]}')
