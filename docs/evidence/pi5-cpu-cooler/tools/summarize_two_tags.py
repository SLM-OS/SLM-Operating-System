#!/usr/bin/env python3
"""summarize.py with late replies counted for both tags of METHOD.md, "Late replies" (amended 2026-12-25).

usage: summarize_two_tags.py <dir>
Only for judging boots while the series runs: rules.py, which the drivers import, stays as it was tested until the
last boot. After that rules.py itself counts both tags and summarize.py gives the final figures."""
import os
import runpy
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rules  # noqa: E402

if hasattr(rules, 'TAGS'):
    sys.exit('rules.py has both amendments now and this script would count the second tag twice; use summarize.py')
ALSO = '0x00030004'  # the question for the highest allowed clock, asked when a prompt raises it
one_tag = rules.console_late


def both_tags(text):
    n, other, gap = one_tag(text)
    extra = text.split('Debug Shell', 1)[-1].count(f'slow reply to tag {ALSO}, ') if gap != 'no shell banner' else 0
    return n + extra, other - extra, gap


rules.console_late = both_tags
sys.argv = ['summarize.py', sys.argv[1]]
runpy.run_path(f'{HERE}/summarize.py')
