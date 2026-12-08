#!/usr/bin/env python3
"""Union the per-build S-check outputs (c_analysis.py sections) into one
line per lock row: the Rust exports (with their locks), blocking calls and
unresolved indirect sites any build reaches from the section.

usage: sec_summary.py <sections-reach file>...
Output: site | rust=<export[locks];...> | blocking=<a,b> | unresolved=<sites> | fallback=<yes|no>"""
import collections
import re
import sys

rust = collections.defaultdict(set)
blk = collections.defaultdict(set)
unr = collections.defaultdict(set)
fb = collections.defaultdict(bool)
order = []
for fn in sys.argv[1:]:
    cur = None
    for line in open(fn):
        if line.startswith('== '):
            cur = line[3:].split()[0]
            if cur not in order:
                order.append(cur)
            if '[no node for:' in line:
                fb[cur] = True
        elif cur and line.startswith('   rust: '):
            m = re.match(r'   rust: (\S+) \[ (.*?) \]', line)
            rust[cur].add('%s[%s]' % (m.group(1), m.group(2).replace(' ', '')))
        elif cur and line.startswith('   blocking: '):
            blk[cur].add(line.split()[1])
        elif cur and line.startswith('   unresolved-indirect: '):
            unr[cur].add(line.split()[1])
for s in order:
    print('%s | rust=%s | blocking=%s | unresolved=%s | fallback=%s' % (
        s, ';'.join(sorted(rust[s])) or '-', ','.join(sorted(blk[s])) or '-',
        ','.join(sorted(unr[s])) or '-', 'yes' if fb[s] else 'no'))
