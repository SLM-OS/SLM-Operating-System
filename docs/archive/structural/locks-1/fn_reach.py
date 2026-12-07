#!/usr/bin/env python3
"""Rust exports, blocking calls and unresolved indirect call sites reachable
from named C functions (whole function bodies, an over-approximation of a
lock section inside them).

usage: fn_reach.py <export_locks.txt> <build dir> <fn> [fn...]

Indirect call sites are resolved by c_analysis_lib (as in c_analysis.py).
A named function with no graph node (inlined static) is followed through
its written body (textdefs.py, worktree = this file's ../../../..)."""
import sys, os
sys.path.insert(0, os.path.dirname(__file__))
import cg
import c_analysis_lib as ca
import textdefs

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..'))
exports_file, bdir, fns = sys.argv[1], sys.argv[2], sys.argv[3:]
ca.ROOT = ROOT
g, defs, dup, allkeys = cg.load([bdir])
ca.add_indirect(g, allkeys)
exports = {}
for line in open(exports_file):
    if '|' in line and not line.startswith('#'):
        e, locks = [x.strip() for x in line.split('|', 1)]
        exports[e] = locks
BLOCKING = {'schedule', 'yield', 'task_sleep_ms', 'sleep_ms', 'sched_yield', 'msg_recv', 'pi_mutex_lock'}
SITES = {st for sts in cg.INDIRECT_SITES.values() for st in sts}


def keys(fn):
    return [k for k in allkeys if k == fn or k.endswith('::' + fn)]


for fn in fns:
    roots = keys(fn)
    note = ''
    if not roots:
        lk = textdefs.lookup(ROOT, fn, 'kernel/src/slm_ffi.c')
        if lk is not None:
            rel, a, b, calls = lk
            for c in calls:
                roots += keys(c)
            # indirect sites gcc charged to the caller that inlined fn
            for st in SITES:
                sf, _, sl = st.rpartition(':')
                if sf == rel and sl.isdigit() and a <= int(sl) <= b:
                    for t in (ca.resolve(st) or ()):
                        roots += keys(t)
            note = '  [no node: followed its body %s:%d-%d]' % (rel, a, b)
    seen = cg.reach(g, roots, stop=set(exports))
    hits = sorted({k.split('::')[-1] for k in seen if k.split('::')[-1] in exports or k.split('::')[-1] in BLOCKING})
    print('==', fn, '(roots: %s)%s' % (' '.join(sorted(set(roots))) or 'none', note))
    for h in hits:
        n = [k for k in seen if k.split('::')[-1] == h][0]
        print('   ', h, '[%s]' % exports.get(h, 'blocking'), ' via', cg.path(seen, n))
    for st in ca.unresolved(seen):
        print('    unresolved-indirect:', st)
