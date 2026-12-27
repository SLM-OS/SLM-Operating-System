#!/usr/bin/env python3
"""refs.py <objdump -d output> <symbol>...

For each symbol: the functions, other than the symbol itself, whose
instructions name it (as <sym> or <sym+0x..>). Instructions only: a pointer
kept in a data table is not seen.
"""
import re
import sys

func = re.compile(r'^[0-9a-f]+ <([^>]+)>:')
ref = re.compile(r'<([A-Za-z_.$][\w.$]*)(?:\+0x[0-9a-f]+)?>')
want = set(sys.argv[2:])
callers = {s: set() for s in want}
defined = set()
cur = None
for line in open(sys.argv[1], errors='replace'):
    m = func.match(line)
    if m:
        cur = m.group(1)
        if cur in want:
            defined.add(cur)
        continue
    for s in ref.findall(line):
        if s in want and s != cur:
            callers[s].add(cur)
for s in sys.argv[2:]:
    state = 'defined' if s in defined else 'NOT in the image'
    who = ', '.join(sorted(callers[s])) if callers[s] else 'no function'
    print(f'  {s} ({state}): named by {who}')
