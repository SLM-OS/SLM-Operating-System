#!/usr/bin/env python3
"""summarize_two_tags.py with the wider limit for decodes too: both amendments of METHOD.md, "Late replies".

usage: summarize_interim.py <dir>
Judges the boots while the series runs; rules.py, which the drivers import, gets both amendments after the last boot."""
import contextlib
import io
import os
import runpy
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rules  # noqa: E402

d = sys.argv[1]
sys.argv = ['late_limit_check.py']
with contextlib.redirect_stdout(io.StringIO()):
    rules.boot_late = runpy.run_path(f'{HERE}/late_limit_check.py')['candidate']
sys.argv = ['summarize_two_tags.py', d]
runpy.run_path(f'{HERE}/summarize_two_tags.py')
