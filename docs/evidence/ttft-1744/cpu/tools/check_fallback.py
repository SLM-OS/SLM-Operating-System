#!/usr/bin/env python3
"""usage: check_fallback.py <dir with fallback.sh's files>
The fallback's rule (METHOD-proof.md): after the GPU's first token, the text of a session
that fell back to the CPU equals what the CPU alone gives after the same first token."""
import re
import sys


def replies(path):
    text = open(path, errors='replace').read().replace('\r', '')
    out = []
    for block in text.split('====='):
        m = re.search(r'\nslm prompt 0[^\n]*\n(.*?)\n\[slm\] ttft', block, re.S)
        if m:
            out.append(m[1])
    return out


d, bad = sys.argv[1], 0
for model, extra in (('qwen', None), ('llama', 'llama-cpu-after-I.txt')):
    fell, alone = replies(f'{d}/{model}-fallback.txt')
    if extra and fell != alone:
        # The CPU alone chose another first token: p1 + "I", 31 tokens.
        alone = 'I' + replies(f'{d}/{extra}')[0]
    ok = fell == alone
    bad += not ok
    print(f'{model}: {"ok  " if ok else "FAIL"} {len(fell)} characters, {fell[:40]!r}')
sys.exit(bad > 0)
