#!/usr/bin/env python3
"""For each C lock row, which IRQs-off root groups reach the function that
contains the acquisition (union over the given build dirs, each loaded as
its own graph), and what the section's own calls reach.

usage: c_contexts.py <worktree> <export_locks.txt> <sections.txt> <build dir>...
Output: one line per row:
  site | fn | lock | ctx=<groups reaching fn> | sec=<blocking / rust reached from section calls>
"""
import sys, os, re, collections
sys.path.insert(0, os.path.dirname(__file__))
import cg
import c_analysis_lib as ca

root, export_file, secfile, dirs = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]

exports = {}
for line in open(export_file):
    if '|' in line and not line.startswith('#'):
        e, locks = [x.strip() for x in line.split('|', 1)]
        exports[e] = locks

rows = []
for line in open(secfile):
    m = re.match(r'(\S+) \[(\S+)\] lock=(.*?) end=\S+ calls=(.*)$', line.strip())
    if m:
        rows.append(m.groups())

ctx = collections.defaultdict(set)      # site -> groups
hasnode = collections.defaultdict(bool)
ca.ROOT = root
for d in dirs:
    g, defs, dup, allkeys = cg.load([d])
    ca.add_indirect(g, allkeys)
    groups = ca.groups(root)
    reach = {}
    for label, names in groups.items():
        rts = [k for n in names for k in ca.keys_for(n, allkeys) if k in allkeys or k in g]
        reach[label] = cg.reach(g, rts, stop=set(exports))
    for site, fn, lock, calls in rows:
        f = site.split(':')[0]
        keys = [k for one in fn.split('+') for k in ca.keys_for(one, allkeys) if k.startswith(f + '::') or '::' not in k]
        if any(k in allkeys for k in keys):
            hasnode[site] = True
        for label, seen in reach.items():
            if any(k in seen for k in keys):
                ctx[site].add(label)
for site, fn, lock, calls in rows:
    c = ','.join(sorted(ctx[site])) or ('task-only' if hasnode[site] else 'no-node(inlined/macro/unbuilt)')
    print('%s | %s | %s | ctx=%s' % (site, fn, lock, c))
