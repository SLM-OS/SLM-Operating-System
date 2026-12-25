#!/usr/bin/env python3
"""Why idle-models-first loses to first_candidate on one trace (#1534), one change at a time.

usage: why_idle_first.py <trace.sat.xz> <blocks>

Replays the most-run model's passes alone, so that no block belongs to an idle model and
only the second half of each rule is left: on the recorded reads; with every block kept only
at its first read of the pass (no re-reads); without the embedding rows; without both. Also
how many blocks that hold only embedding rows sit in the pool at the end. Then the whole trace, with idle-models-first's second half replaced by "the block loaded last"."""
import os
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import schedule_aware as s  # noqa: E402


def idle_then(acc, cap, kind, keep=2, end=None):
    """Idle models' blocks first (LRU); then by last use (all but `keep`) or by last load."""
    pool, load, faults, n = {}, {}, 0, 0
    for t, (b, _) in enumerate(acc):
        if b not in pool:
            faults += 1
            if len(pool) >= cap:
                idle = [x for x in pool if x[0] != b[0]]
                if idle:
                    v = min(idle, key=pool.get)
                elif kind == 'load':
                    v = max(pool, key=load.get)
                else:
                    v = sorted(pool, key=pool.get)[-1 - keep]
                del pool[v]
            load[b] = t
        pool[b] = t
    if end is not None:
        end.append(pool)
    return faults


def main():
    ps, cap = s.passes(sys.argv[1]), int(sys.argv[2])
    acc, where, cycle = s.annotated(ps)
    n = Counter(m for m, _, _ in ps)
    top = n.most_common(1)[0][0]
    reads = [b for rd in next(rest for m, _, rest in ps if m == top) for b in s.blocks(rd)]
    joined = [b for i, b in enumerate(reads) if i == 0 or reads[i - 1] != b]
    print(f'{os.path.basename(sys.argv[1])}, {cap} blocks. Passes by model: {dict(n)}; '
          f'changes of model: {sum(a[0] != b[0] for a, b in zip(ps, ps[1:]))}')
    print(f'Model {top}: {len(set(reads))} blocks in {len(joined)} block reads per pass; '
          f'{sum(joined.count(b) > 1 for b in set(joined))} blocks are read, left and read again '
          f'in the same pass')
    alone = [p for p in ps if p[0] == top]
    a, w, c = s.annotated(alone)
    def first_reads(x):
        out, seen, last = [], set(), None
        for b, pos in x:
            if last is not None and pos <= last:
                seen = set()
            last = pos
            if b not in seen:
                seen.add(b)
                out.append((b, pos))
        return out

    noemb = [x for x in a if x[1] > 0]
    wo = {top: {b: [p[0]] for b, p in w[top].items()}}
    static = {(top, b) for b in w[top]}
    cols = [(a, w), (first_reads(a), wo), (noemb, w), (first_reads(noemb), wo)]
    print(f'\nModel {top} alone, faults per pass:\n\n| Second half of the rule | Recorded reads | '
          'No re-reads | No embedding rows | Neither | Embedding-only blocks in the pool at the '
          'end |\n|---|---|---|---|---|---|')
    rows = [('used last, but the last 2 (idle-models-first)', 'use', 2), ('used last', 'use', 0),
            ('loaded last (what first_candidate does)', 'load', 0)]
    for name, kind, keep in rows:
        end = []
        v = [idle_then(x, cap, kind, keep, end) / len(alone) for x, _ in cols]
        print(f'| {name} | ' + ' | '.join(f'{x:.1f}' for x in v)
              + f' | {len(set(end[0]) - static)} |')
    v = [s.schedule_aware(x, q, c, cap) / len(alone) for x, q in cols]
    print('| next use furthest away (schedule-aware) | ' + ' | '.join(f'{x:.1f}' for x in v) + ' | |')
    print('\nWhole trace, faults: ' + ', '.join(f'{k} {v}' for k, v in {
        'first_candidate': s.r.first_candidate([b for b, _ in acc], cap),
        'idle models first, then used last but 2': idle_then(acc, cap, 'use'),
        'idle models first, then loaded last': idle_then(acc, cap, 'load'),
        'schedule-aware': s.schedule_aware(acc, where, cycle, cap)}.items()))


if __name__ == '__main__':
    main()
