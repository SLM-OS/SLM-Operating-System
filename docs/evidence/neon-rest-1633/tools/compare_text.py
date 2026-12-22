#!/usr/bin/env python3
"""Compare the first p1 answer in two console captures of pi_run.py (#1633).

usage: compare_text.py <a.txt> <b.txt>

Prints whether the generated text is the same and, if not, where it splits."""
import re
import sys


def answer(path):
    text = open(path).read()
    part = re.search(r'##### \S+ @prompt:[^\n]*\n(.*?)\[slm\] ttft', text, re.S)
    return part[1]


a, b = answer(sys.argv[1]), answer(sys.argv[2])
if a == b:
    print(f'same text, {len(a)} characters')
else:
    i = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
    print(f'the texts split at character {i} of {len(a)} / {len(b)}')
    print('common end:', repr(a[max(0, i - 80):i]))
    print('a:', repr(a[i:i + 80]))
    print('b:', repr(b[i:i + 80]))
