#!/usr/bin/env python3
"""C-side reachability for the lock audit.

usage: c_analysis.py <worktree> <export_locks.txt> <mode> <sections.txt> <build dir>
  mode = isr      : what each IRQs-off root group (c_analysis_lib.groups:
                    ISRs, EL0 syscalls, kernel faults, schedule(), the
                    net_poll lwIP core-lock section and its callbacks) reaches
  mode = sections : for every lock row in sections.txt, what the calls made
                    inside the section reach (blocking calls, Rust exports, and
                    indirect call sites that c_analysis_lib does not resolve)

The call graph is gcc -fcallgraph-info of one build dir, plus the indirect
call sites resolved in c_analysis_lib. A callee with no graph node (inlined
static function, static inline, or function-like macro) is followed through
its written body (textdefs.py); only when no definition is found does the
analysis fall back to the whole enclosing function."""
import sys, re, os
sys.path.insert(0, os.path.dirname(__file__))
import cg
import c_analysis_lib as ca
import textdefs

root, export_file, mode, secfile, d = sys.argv[1:6]
ca.ROOT = root
g, defs, dup, allkeys = cg.load([d])
ca.add_indirect(g, allkeys)
SITE_INDEX = {st for sts in cg.INDIRECT_SITES.values() for st in sts}
# Names defined in some sibling build dir (compiled out of this one) and names
# in no build at all (a library compiled without -fcallgraph-info).
_here = set(defs)
_any = set(_here)
_parent = os.path.dirname(os.path.abspath(d))
for _sib in sorted(os.listdir(_parent)):
    _p = os.path.join(_parent, _sib)
    if _p != os.path.abspath(d) and os.path.isdir(_p):
        _any |= set(cg.load([_p])[1])
cg.load([d])        # restore this build's INDIRECT_SITES / GLOBAL_KEYS
ca.add_indirect(g, allkeys)
elsewhere = _any - _here
print('# INDIRECT targets not defined in this build:', ' '.join(sorted(ca.MISSING)) or '-')

exports = {}
for line in open(export_file):
    if '|' in line and not line.startswith('#'):
        e, locks = [x.strip() for x in line.split('|', 1)]
        exports[e] = locks
# Out-of-class functions whose reach the record names (IRQs-off latency):
WATCH = {'persistent_lfs_flush_image': '#1450'}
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
    for w in sorted(WATCH):
        n = [k for k in seen if base(k) == w]
        if n:
            print('   watch:', w, WATCH[w], ' via', cg.path(seen, n[0]))
    for site in ca.unresolved(seen):
        fns = sorted(base(k) for k in seen if site in cg.INDIRECT_SITES.get(k, ()))
        print('   unresolved-indirect:', site, ' in', ','.join(fns))


if mode == 'isr':
    for label, names in ca.groups(root).items():
        roots = [k for n in names for k in ca.keys_for(n, allkeys) if k in allkeys or k in g]
        report(label, roots)
else:
    for line in open(secfile):
        m = re.match(r'(\S+) \[(\S+)\] lock=(.*?) end=(\S+) calls=(.*)$', line.strip())
        if not m:
            continue
        site, fn, lock, end, calls = m.groups()
        f = site.split(':')[0]
        roots = []
        # Line ranges of the section (one per macro use site, or one per
        # call site of an acquire wrapper; '^N' marks a return holding it).
        ranges = []
        if end.startswith(('macro:', 'wrap:')):
            for r in end.split(':', 1)[1].split(','):
                a, _, b = r.split('^')[0].partition('-')
                if a.isdigit() and b.isdigit():
                    ranges.append((int(a), int(b)))
        elif end.isdigit():
            ranges.append((int(site.split(':')[1]), int(end)))
        sec_unres = []
        inlined = []
        textual = []
        external = []
        ranges_by_file = {f: list(ranges)}
        seen_names = set()
        todo = [(c, 0) for c in calls.split(',') if c]
        while todo:
            c, depth = todo.pop()
            if c in seen_names:
                continue
            seen_names.add(c)
            ks = [k for k in ca.keys_for(c, allkeys)
                  if k.startswith(f + '::') or '::' not in k or k in cg.GLOBAL_KEYS]
            ks = [k for k in ks if k in g or k in allkeys]
            if ks:
                roots += ks
                continue
            if c in exports or c in BLOCKING:
                roots.append(c)
                continue
            if c.startswith('__') or c in ('volatile', 'asm') or \
                    re.match(r'^(spin_|irq_save|irq_restore)', c):
                continue
            if c in ('export_fn', 'g_test_create_hook', 'cleanup', 'fn', 'alloc_fn'):
                continue   # a call through a pointer variable: resolved by its indirect call site
            if c in elsewhere:
                continue   # compiled out of this build; another build covers it
            lk = textdefs.lookup(root, c, f) if depth < 6 else None
            if lk is not None:
                # No node (inlined function or macro): follow its written body.
                textual.append(c)
                ranges_by_file.setdefault(lk[0], []).append((lk[1], lk[2]))
                todo += [(b, depth + 1) for b in lk[3]]
            elif c not in _any and c[0].islower():
                # In no build's graph and no definition near the caller: a
                # library compiled without -fcallgraph-info. Listed, read by hand.
                external.append(c)
            elif c[0].islower():
                inlined.append(c)
        # Every indirect call site the build records inside the section, or
        # inside a followed (inlined) body, whichever function gcc charged it to.
        for st in sorted(SITE_INDEX):
            sf, _, sl = st.rpartition(':')
            if not sl.isdigit() or sf not in ranges_by_file:
                continue
            if not any(a <= int(sl) <= b for a, b in ranges_by_file[sf]):
                continue
            tg = ca.resolve(st)
            if tg is None:
                sec_unres.append(st)
            else:
                for t in tg:
                    roots += [x for x in ca.keys_for(t, allkeys) if x in allkeys or x in g]
        label = '%s %s %s' % (site, fn, lock)
        if external:
            label += '  [external, no graph: %s]' % ','.join(sorted(set(external)))
        if textual:
            label += '  [followed by text: %s]' % ','.join(sorted(textual))
        if inlined:
            # A lowercase callee with no node and no definition found (a word
            # in a comment, a compiler builtin): fall back to the whole
            # enclosing function, an over-approximation checked by reading.
            label += '  [no node for: %s -> enclosing %s used]' % (','.join(sorted(inlined)), fn)
            for one in fn.split('+'):
                roots += [k for k in ca.keys_for(one, allkeys) if k.startswith(f + '::') or '::' not in k]
        report(label, roots)
        for st in sec_unres:
            print('   unresolved-indirect:', st, ' (written in the section)')
