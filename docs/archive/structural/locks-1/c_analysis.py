#!/usr/bin/env python3
"""C-side reachability for the lock audit.

usage: c_analysis.py <worktree> <export_locks.txt> <mode> <sections.txt> <build dir>
  mode = isr      : what each IRQs-off root group (c_analysis_lib.groups:
                    ISRs, EL0 syscalls, kernel faults, schedule(), the
                    net_poll lwIP core-lock section and its callbacks) reaches
  mode = sections : for every lock row in sections.txt, what the calls made
                    inside the section reach (blocking calls, Rust exports)

The call graph is gcc -fcallgraph-info of one build dir, plus the indirect
edges in c_analysis_lib.INDIRECT."""
import sys, re, os
sys.path.insert(0, os.path.dirname(__file__))
import cg
import c_analysis_lib as ca

root, export_file, mode, secfile, d = sys.argv[1:6]
g, defs, dup, allkeys = cg.load([d])
ca.add_indirect(g, allkeys)

exports = {}
for line in open(export_file):
    if '|' in line and not line.startswith('#'):
        e, locks = [x.strip() for x in line.split('|', 1)]
        exports[e] = locks
BLOCKING = {'schedule', 'yield', 'task_sleep_ms', 'sleep_ms', 'task_yield', 'sched_yield',
            'msg_recv', 'pi_mutex_lock'}


def base(k):
    return k.split('::')[-1]


def report(label, roots):
    seen = cg.reach(g, roots, stop=set(exports))
    rust = sorted({base(n) for n in seen if base(n) in exports})
    blk = sorted({base(n) for n in seen if base(n) in BLOCKING})
    print('==', label)
    print('   roots:', ' '.join(sorted({base(r) for r in roots})) or '-')
    for e in rust:
        n = [k for k in seen if base(k) == e][0]
        print('   rust:', e, '[', exports[e], ']  via', cg.path(seen, n))
    for b in blk:
        n = [k for k in seen if base(k) == b][0]
        print('   blocking:', b, ' via', cg.path(seen, n))


if mode == 'isr':
    for label, names in ca.groups(root).items():
        roots = [k for n in names for k in ca.keys_for(n, allkeys) if k in allkeys or k in g]
        report(label, roots)
else:
    for line in open(secfile):
        m = re.match(r'(\S+) \[(\S+)\] lock=(.*?) end=\S+ calls=(.*)$', line.strip())
        if not m:
            continue
        site, fn, lock, calls = m.groups()
        f = site.split(':')[0]
        roots = []
        inlined = []
        for c in [c for c in calls.split(',') if c]:
            ks = [k for k in ca.keys_for(c, allkeys) if (k.startswith(f + '::') or '::' not in k)]
            ks = [k for k in ks if k in g or k in allkeys]
            if ks:
                roots += ks
            elif c[0].islower() and not c.startswith('__'):
                inlined.append(c)
        label = '%s %s %s' % (site, fn, lock)
        if inlined:
            # A callee with no node of its own was inlined (or is a word in a
            # comment): fall back to the whole enclosing function, an
            # over-approximation that the record checks by reading.
            label += '  [no node for: %s -> enclosing %s used]' % (','.join(inlined), fn)
            roots += [k for k in ca.keys_for(fn, allkeys) if k.startswith(f + '::') or '::' not in k]
        report(label, roots)
