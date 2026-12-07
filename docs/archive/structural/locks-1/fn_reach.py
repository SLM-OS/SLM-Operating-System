#!/usr/bin/env python3
"""Rust exports and blocking calls reachable from named C functions (whole
function bodies, an over-approximation of a lock section inside them).

usage: fn_reach.py <export_locks.txt> <build dir> <fn> [fn...]"""
import sys, os
sys.path.insert(0, os.path.dirname(__file__))
import cg
exports_file, bdir, fns = sys.argv[1], sys.argv[2], sys.argv[3:]
g, defs, dup, allkeys = cg.load([bdir])
exports = {}
for line in open(exports_file):
    if '|' in line and not line.startswith('#'):
        e, locks = [x.strip() for x in line.split('|', 1)]
        exports[e] = locks
BLOCKING = {'schedule', 'yield', 'task_sleep_ms', 'sleep_ms', 'sched_yield', 'msg_recv', 'pi_mutex_lock'}
for fn in fns:
    roots = [k for k in allkeys if k == fn or k.endswith('::' + fn)]
    seen = cg.reach(g, roots, stop=set(exports))
    hits = sorted({k.split('::')[-1] for k in seen if k.split('::')[-1] in exports or k.split('::')[-1] in BLOCKING})
    print('==', fn, '(roots: %s)' % (' '.join(roots) or 'none'))
    for h in hits:
        n = [k for k in seen if k.split('::')[-1] == h][0]
        print('   ', h, '[%s]' % exports.get(h, 'blocking'), ' via', cg.path(seen, n))
