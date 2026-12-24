#!/usr/bin/env python3
"""Room for a better policy on every recorded trace (#1534 step 0).

usage: seed_table.py <traces dir> <switch blocks>,<over blocks> <ms per fault>

For each <board>-seed<n>.sat.xz: the best simple policy (lru, lfu, arc, first_candidate) of
each trace, Belady, the offline rule `model_aware` of replay.py, and what Belady would save as
a share of the run. The run time is modelled: the traced run's seconds with its own faults
taken out, plus the replayed faults x the fitted cost. Seed 1 was also measured on the
board; the other seeds' shares are estimates."""
import json
import os
import sys
from concurrent.futures import ProcessPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import replay as r  # noqa: E402

SIMPLE = ('lru', 'lfu', 'arc', 'first_candidate')


def one(job):
    path, caps = job
    trace = r.accesses(path)
    ids = {b: i for i, b in enumerate(dict.fromkeys(trace))}  # refsim.opt needs integer keys
    t = [ids[b] for b in trace]
    return [({**{n: r.refsim.sim(t, c, n) for n in SIMPLE[:3]},
              'first_candidate': r.first_candidate(t, c)},
             r.refsim.sim(t, c, 'opt'), r.model_aware(trace, c)) for c in caps]


def main():
    d, caps, ms = sys.argv[1], [int(c) for c in sys.argv[2].split(',')], float(sys.argv[3])
    runs = [json.loads(line) for line in open(f'{d}/traces.jsonl')]
    paths = [f'{d}/{x["board"]}-seed{x["seed"]}.sat.xz' for x in runs]
    with ProcessPoolExecutor(5) as ex:
        res = list(ex.map(one, [(p, caps) for p in paths]))
    for i, c in enumerate(caps):
        print(f'\n{c} blocks:\n\n| Seed | lru | lfu | arc | first_candidate | best simple | Belady | '
              'to gain, share of the run | model_aware | its share of the gain |')
        print('|---|---|---|---|---|---|---|---|---|---|')
        for x, out in zip(runs, res):
            simple, opt, aware = out[i]
            best = min(simple, key=simple.get)
            base = x['seconds'] - x['pager']['faults'] * ms / 1e3
            gap = simple[best] - opt
            share = gap * ms / 1e3 / (base + simple[best] * ms / 1e3)
            print(f'| {x["seed"]} | ' + ' | '.join(str(simple[n]) for n in SIMPLE)
                  + f' | {best} | {opt} | {share:.1%} | {aware} | '
                  + (f'{(simple[best] - aware) / gap:.0%} |' if gap else '- |'))


if __name__ == '__main__':
    main()
