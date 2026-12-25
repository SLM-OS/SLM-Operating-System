#!/usr/bin/env python3
"""Every completed window as measured, nothing dropped, and the comparison made from it.

usage: all_windows.py <llama dir> <slmos dir>
summarize.py and compare.py with rules (b) to (f) switched off. All other steps are the same, and late replies stay in every figure.
The rows "without delays" are left out: they need a confirmed boot."""
import contextlib
import io
import os
import runpy
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rules  # noqa: E402

rules.judge = lambda rows, cool=None: (None, None)


def run(tool, *args):
    sys.argv = [tool, *args]
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        runpy.run_path(f'{HERE}/{tool}')
    return out.getvalue()


llama, slmos = sys.argv[1:3]
text = run('summarize.py', slmos)
assert 'NOT COUNTED' not in text
print('SLM-OS, every completed window, as measured\n')
print('\n'.join(x for x in text.split('\nfast level')[0].splitlines() if 'without delays' not in x or x.startswith('| Boot')))
print('\nSLM-OS against llama.cpp from these windows (compare.py)\n')
print('\n'.join(x for x in run('compare.py', llama, slmos).splitlines() if 'without delays' not in x))
