#!/usr/bin/env python3
"""The schedule-aware rule of #1534's training gate, replayed offline.

usage: schedule_aware.py <board dir> <blocks>[,<blocks>...] <kernel-policies.csv>
                         <arc-timed.csv> <ms per fault>

kernel-policies.csv (trace,blocks,policy,faults) holds the shipped policies' own counts, from
the runtime host test eviction_review_eval; lru and first_candidate there must equal the counts
computed here. The shipped arc depends on real time, which that test does not have, so its
counts are modelled ones from arc-timed.csv (arc_shipped.py), for the rows with this cost of a
fault: the nominal count, and the lowest and highest over other timings.

Part 1: is the order in which a model's blocks are read the same in every forward pass?
A pass is one embedding row (kind of read: one row, which depends on the token), then every
layer, then the output matrix. All reads but the embedding row are compared, as (layer,
length, file offset), over all passes of all traces in the directory.

Part 2: per trace and pool size, the faults of lru, first_candidate, idle-models-first
(`model_aware` in replay.py), the schedule-aware rule, and Belady. The rule:
  1. evict the least recently used block of the models that are not running;
  2. if there is none, the running model's block whose next use is furthest away in its
     static order, from the current position in the pass.
It is given the static order and the position, nothing of the future: no later request, no
generation length, no later token. A block that is in no static position (it holds only
embedding rows) has no computable next use; it counts as furthest, oldest use first.

"Closes" = the share of the gap between the best shipped policy and Belady; the range is over
arc's timings. "90 % from": the rule closes 90 % or more as long as the best shipped policy
has at least this many faults, whatever that policy is and however its count was obtained."""
import bisect
import glob
import lzma
import os
import sys
import tempfile
from collections import Counter
from concurrent.futures import ProcessPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import replay as r  # noqa: E402

BLOCK = 2 * 1024 * 1024


def passes(path):
    """[(model, embedding read, [other reads])], a read being (layer, length, offset)."""
    with tempfile.NamedTemporaryFile(suffix='.sat') as f:
        f.write(lzma.open(path).read())
        f.flush()
        _, recs, dropped = r.conv.read_sat(f.name)
    assert not dropped
    w = [x[1:] for x in recs if x[0] == 0]
    out = []
    for (m, layer, ln, off), after in zip(w, w[1:] + [(None, None, 0, 0)]):
        # The final norm, the output matrix and the embedding row all have layer -1; the
        # embedding row is the one followed by layer 0.
        if layer < 0 and after[1] == 0:
            out.append((m, (layer, ln, off), []))
        else:
            assert m == out[-1][0], 'a pass mixes two models'
            out[-1][2].append((layer, ln, off))
    return out


def blocks(read):
    _, ln, off = read
    return range(off // BLOCK, (off + ln - 1) // BLOCK + 1)


def annotated(ps):
    """[((model, block), position)] with repeats of a block joined as the pager does;
    position = index in the pass, 0 = embedding row. And {model: {block: [positions]}},
    {model: cycle length}, from each model's first pass."""
    acc, where, cycle = [], {}, {}
    for m, emb, rest in ps:
        pos = 0
        for i, read in enumerate([emb] + rest):
            for b in blocks(read):
                if i:
                    pos += 1
                    if m not in cycle:
                        where.setdefault(m, {}).setdefault(b, []).append(pos)
                if not acc or acc[-1][0] != (m, b):
                    acc.append(((m, b), pos))
        cycle.setdefault(m, pos + 1)
    return acc, where, cycle


def schedule_aware(acc, where, cycle, cap, log=None):
    pool, faults = {}, 0       # block -> time of last use
    for t, (b, pos) in enumerate(acc):
        if b in pool:
            pool[b] = t
            continue
        faults += 1
        if log is not None:
            log.append((t, b, pos))
        if len(pool) >= cap:
            m = b[0]
            idle = [x for x in pool if x[0] != m]
            if idle:
                victim = min(idle, key=pool.get)
            else:
                def distance(x):
                    p = where[m].get(x[1])
                    if p is None:
                        return float('inf')
                    i = bisect.bisect_right(p, pos)
                    return p[i] - pos if i < len(p) else p[0] + cycle[m] - pos
                victim = max(pool, key=lambda x: (distance(x), -pool[x]))
            del pool[victim]
        pool[b] = t
    return faults


def one(job):
    path, caps = job
    ps = passes(path)
    acc, where, cycle = annotated(ps)
    named = [b for b, _ in acc]
    assert named == r.accesses(path), 'the accesses differ from the converter\'s'
    ids = {b: i for i, b in enumerate(dict.fromkeys(named))}
    t = [ids[b] for b in named]
    return [{'lru': r.refsim.sim(t, c, 'lru'), 'lfu': r.refsim.sim(t, c, 'lfu'),
             'first_candidate': r.first_candidate(t, c), 'idle first': r.model_aware(named, c),
             'schedule': schedule_aware(acc, where, cycle, c),
             'Belady': r.refsim.sim(t, c, 'opt')} for c in caps]


def main():
    d, caps = sys.argv[1], [int(x) for x in sys.argv[2].split(',')]
    kernel = {}
    for line in open(sys.argv[3]).read().splitlines()[1:]:
        t, c, pol, n = line.split(',')
        kernel.setdefault((t, int(c)), {})[pol] = int(n)
    arc = {}
    for line in open(sys.argv[4]).read().splitlines()[1:]:
        t, c, cost, _, *counts = line.split(',')
        if float(cost) == float(sys.argv[5]):
            arc[t, int(c)] = [int(x) for x in counts]       # nominal, lowest, highest
    paths = sorted(glob.glob(f'{d}/traces/*.sat.xz'))
    print('Read order per model, over all passes of all traces:\n')
    print('| Model slot | Traces | Passes | Reads per pass without the embedding row | '
          'Distinct orders | Distinct embedding blocks |\n|---|---|---|---|---|---|')
    order, emb, n, seen = {}, {}, Counter(), {}
    for p in paths:
        for m, e, rest in passes(p):
            order.setdefault(m, set()).add(tuple(rest))
            emb.setdefault(m, set()).update(blocks(e))
            n[m] += 1
            seen.setdefault(m, set()).add(p)
    for m in sorted(order):
        print(f'| {m} | {len(seen[m])} | {n[m]} | '
              f'{"/".join(str(len(o)) for o in sorted(order[m], key=len)[:4])} | '
              f'{len(order[m])} | {len(emb[m])} |')
    with ProcessPoolExecutor(5) as ex:
        res = list(ex.map(one, [(p, caps) for p in paths]))
    for i, c in enumerate(caps):
        print(f'\n{c} blocks, faults:\n\n| Trace | lru | lfu | first_candidate | arc | '
              'best learned | idle first | schedule | Belady | best in the kernel | '
              'idle first closes | schedule closes | range | 90 % from |')
        print('|---' * 14 + '|')
        for p, out in zip(paths, res):
            f, name = out[i], os.path.basename(p)[:-7]
            k = kernel[name, c]
            assert all(k[x] == f[x] for x in ('lru', 'first_candidate')), name
            assert f['schedule'] >= f['Belady']
            learned = [x for x in ('xgboost', 'mlp', 'cacheus', 'cacheus_all5') if x in k]
            top = min(learned, key=k.get)
            assert 'arc' not in k
            k = {**k, 'lfu': f['lfu']}
            others, low = min(k.values()), f['Belady']
            k['arc'], *sweep = arc[name, c]
            best = min(k, key=k.get)

            def share(top, x):
                return f'{(top - f[x]) / (top - low):.1%}'
            closes = [share(k[best], x) for x in ('idle first', 'schedule')]
            closes.append(' to '.join(dict.fromkeys(share(min(others, a), 'schedule') for a in sweep)))
            closes.append(low + 10 * (f['schedule'] - low))
            missing = '' if len(learned) == 4 else f' ({len(learned)} of 4 run)'
            print('| ' + ' | '.join(str(x) for x in (
                name, f['lru'], f['lfu'], f['first_candidate'], k['arc'], f'{k[top]} {top}{missing}',
                f['idle first'], f['schedule'], f['Belady'], best, *closes)) + ' |')


if __name__ == '__main__':
    main()
