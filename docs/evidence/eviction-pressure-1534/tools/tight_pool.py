#!/usr/bin/env python3
"""Two questions about the tight pool of #1534's step 0, answered from committed data.

usage: tight_pool.py why <board dir> <blocks>      where each policy's faults come from
       tight_pool.py speed <board dir> <blocks> <ms per fault> <arc-timed.csv>
                                                  request speed by fault count

why: every fault that is not a block's first load reloads a block that was evicted. It is
counted by how soon the block was needed again: in the same forward pass, in the model's next
pass, or later. Also the pool's average share of blocks of idle models at a fault, and faults
per forward pass of the model that has the most passes.

speed: request time = compute time + faults x cost. The compute time is what is left of each
measured arm of that pool size when its own faults are taken out, so one arm's estimate can be
tested on the others. Prints that test, then the estimate for the schedule-aware rule and for
Belady, and for the shipped arc at its modelled counts (arc_shipped.py). Energy: a line through the arms' energy per run of the 12 requests, by faults."""
import json
import os
import sys
from collections import Counter, OrderedDict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import schedule_aware as s  # noqa: E402

r = s.r


def pass_ids(ps):
    out = []
    for n, (m, emb, rest) in enumerate(ps):
        for read in [emb] + rest:
            for b in s.blocks(read):
                if not out or out[-1][0] != (m, b):
                    out.append(((m, b), n))
    return out


def faults_of(acc, where, cycle, cap, policy):
    """[(access index, victim or None)] of every fault, and idle share of the pool at each."""
    log, idle = [], []
    if policy == 'schedule':
        pool = {}

        def pick(t, b, pos):
            i = [x for x in pool if x[0] != b[0]]
            if i:
                return min(i, key=pool.get)

            def far(x):
                p = where[b[0]].get(x[1])
                if p is None:
                    return float('inf')
                k = s.bisect.bisect_right(p, pos)
                return p[k] - pos if k < len(p) else p[0] + cycle[b[0]] - pos
            return max(pool, key=lambda x: (far(x), -pool[x]))
    elif policy == 'idle first':
        pool = OrderedDict()

        def pick(t, b, pos):
            v = next((x for x in pool if x[0] != b[0]), None)
            return v or list(pool)[-3]
    else:                                   # first_candidate: slot 0
        pool, slot0 = {}, [None]

        def pick(t, b, pos):
            return slot0[0]
    for t, (b, pos) in enumerate(acc):
        if b in pool:
            pool[b] = t
            if policy == 'idle first':
                pool.move_to_end(b)
            continue
        v = None
        if len(pool) >= cap:
            idle.append(sum(x[0] != b[0] for x in pool) / cap)
            v = pick(t, b, pos)
            del pool[v]
        if policy == 'first_candidate' and (v is not None or not log):
            slot0[0] = b
        pool[b] = t
        log.append((t, v))
    return log, idle


def why(d, cap):
    import glob
    print(f'{cap} blocks. Reloads by when the block was needed again:\n')
    print('| Trace | Policy | Faults | First loads | Same pass | Next pass of the model | Later | '
          'Idle models\' share of the pool at a fault | Median faults per pass, most-run model |')
    print('|---' * 9 + '|')
    for p in sorted(glob.glob(f'{d}/traces/*.sat.xz')):
        ps = s.passes(p)
        acc, where, cycle = s.annotated(ps)
        pid = [n for _, n in pass_ids(ps)]
        nth, count = [], Counter()          # n-th pass of its model
        for m, _, _ in ps:
            nth.append(count[m])
            count[m] += 1
        top = count.most_common(1)[0][0]
        for pol in ('first_candidate', 'idle first', 'schedule'):
            log, idle = faults_of(acc, where, cycle, cap, pol)
            gone, last, c, per = {}, {}, Counter(), Counter()
            started = 0                     # passes begun so far, with or without a fault
            for t, v in log:
                b = acc[t][0]
                while started <= pid[t]:
                    last[ps[started][0]] = nth[started]
                    started += 1
                if b[0] == top:
                    per[pid[t]] += 1
                if b in gone:
                    k = nth[pid[t]] - gone[b]
                    c['same' if k == 0 else 'next' if k == 1 else 'later'] += 1
                else:
                    c['first'] += 1
                if v:
                    # the model's pass during which the block left (or its last one, if idle)
                    gone[v] = last[v[0]]
            runs = sorted(per[n] for n, (m, _, _) in enumerate(ps) if m == top)
            print(f'| {os.path.basename(p)[:-7]} | {pol} | {len(log)} | {c["first"]} | {c["same"]} | '
                  f'{c["next"]} | {c["later"]} | {sum(idle) / len(idle):.0%} | {runs[len(runs) // 2]} |')


def speed(d, cap, ms, csv):
    import glob
    arms = {}
    for line in open(f'{d}/arms.jsonl'):
        x = json.loads(line)
        reqs = x['requests']
        n = len(reqs) // x['passes']
        tok = sum(q['tokens'] for q in reqs) / x['passes']
        t = sum(q['total_ms'] for q in reqs) / 1e3 / x['passes']
        e = json.load(open(f'{d}/power/{x["cycle"]}-{x["arm"]}.json'))
        joules = e['energy_joules'] / x['passes']
        arms.setdefault(x['arm'], []).append((n, tok, t, joules, x.get('end')))
    mean = {a: [sum(v[i] for v in vs) / len(vs) for i in (1, 2, 3)] for a, vs in arms.items()}
    p = sorted(glob.glob(f'{d}/traces/*-seed1.sat.xz'))[0]
    ps = s.passes(p)
    acc, where, cycle = s.annotated(ps)
    named = [b for b, _ in acc]
    ids = {b: i for i, b in enumerate(dict.fromkeys(named))}
    t = [ids[b] for b in named]
    f = {'over-lru': r.refsim.sim(t, cap, 'lru'), 'over-lfu': r.refsim.sim(t, cap, 'lfu'),
         'over-first_candidate': r.first_candidate(t, cap)}
    base = {a: mean[a][1] - n * ms / 1e3 for a, n in f.items()}
    tok = mean['resident'][0]
    print('Compute time of the 12 requests (s), from each measured arm without its faults: '
          + ', '.join(f'{a} {b:.2f}' for a, b in base.items())
          + f'; resident (no pager) {mean["resident"][1]:.2f}')
    print('\n| Arm | Estimated from | Request tok/s, estimated | Measured | Error |\n|---|---|---|---|---|')
    for a in f:
        for o in f:
            if o != a:
                est = tok / (base[o] + f[a] * ms / 1e3)
                got = tok / mean[a][1]
                print(f'| {a} | {o} | {est:.3f} | {got:.3f} | {est / got - 1:+.1%} |')
    xs, ys = [f[a] for a in f], [mean[a][2] for a in f]
    mx, my = sum(xs) / 3, sum(ys) / 3
    k = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sum((x - mx) ** 2 for x in xs)
    e0 = my - k * mx
    name = os.path.basename(p)[:-7]
    arc = next(x.split(',')[4:] for x in open(csv) if x.startswith(f'{name},{cap},{ms},'))
    for label, n in zip(('nominal', 'lowest', 'highest'), map(int, arc)):
        if label == 'nominal' or n != int(arc[0]):
            f[f'shipped arc, modelled, {label}'] = n
    f['idle first'] = r.model_aware(named, cap)
    f['schedule-aware'] = s.schedule_aware(acc, where, cycle, cap)
    f['Belady'] = r.refsim.sim(t, cap, 'opt')
    res = tok / mean['resident'][1]
    print(f'\nEnergy per fault {k * 1e3:.1f} mJ, energy of the 12 requests without faults {e0:.0f} J '
          f'(resident {mean["resident"][2]:.0f} J); fit errors '
          + ', '.join(f'{(e0 + k * f[a]) / mean[a][2] - 1:+.1%}' for a in list(f)[:3]))
    print('\n| Policy | Faults | Request tok/s | Of no pager | J/token | |\n|---|---|---|---|---|---|')
    print(f'| resident (no pager) | - | {res:.2f} | 100 % | {mean["resident"][2] / tok:.3f} | measured |')
    lo, hi = min(base.values()), max(base.values())
    for a, n in f.items():
        if a in mean:
            print(f'| {a} | {n} | {tok / mean[a][1]:.2f} | {tok / mean[a][1] / res:.0%} | {mean[a][2] / tok:.3f} | measured |')
        else:
            v = [tok / (b + n * ms / 1e3) for b in (hi, lo)]
            print(f'| {a} | {n} | {v[0]:.2f} to {v[1]:.2f} | {v[0] / res:.0%} to {v[1] / res:.0%} | '
                  f'{(e0 + k * n) / tok:.3f} | estimate |')


if __name__ == '__main__':
    if sys.argv[1] == 'why':
        why(sys.argv[2], int(sys.argv[3]))
    else:
        speed(sys.argv[2], int(sys.argv[3]), float(sys.argv[4]), sys.argv[5])
