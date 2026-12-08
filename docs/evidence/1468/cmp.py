#!/usr/bin/env python3
"""Extract each `slm prompt` block's generated text from slmos_shell logs and compare.

usage: cmp.py <log> [<log> ...]
Prints, per log, the sha256 of each prompt block's body with the [slm] stat
lines removed (the generated text, as the shell echoes it), then whether the
Qwen blocks (1-3) and Llama blocks (4-5) are byte-identical across logs.
"""
import hashlib
import re
import sys

def blocks(path):
    out = []
    cur = None
    for line in open(path, encoding='utf-8', errors='replace').read().split('\n'):
        if line.startswith('===== ') and 'cmd: slm prompt' in line:
            cur = []
            continue
        if line.startswith('===== end'):
            if cur is not None:
                out.append('\n'.join(cur))
            cur = None
            continue
        if cur is not None:
            if re.match(r'\s*\[slm\] (ttft|prefill|decode|stats)', line):
                continue
            cur.append(line)
    return out

res = {}
for p in sys.argv[1:]:
    b = blocks(p)
    res[p] = [hashlib.sha256(x.encode()).hexdigest()[:16] for x in b]
    print(p, len(b), 'blocks', ' '.join(res[p]))
vals = list(res.values())
qwen = {tuple(v[:3]) for v in vals} | set()
allq = {h for v in vals for h in v[:3]}
alll = {h for v in vals for h in v[3:5]}
print('qwen p1 blocks: distinct hashes', len(allq), sorted(allq))
print('llama p1 blocks: distinct hashes', len(alll), sorted(alll))
