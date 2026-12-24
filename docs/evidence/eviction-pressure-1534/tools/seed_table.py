#!/usr/bin/env python3
"""Room for a better policy on every recorded trace (#1534 step 0).

usage: seed_table.py <traces dir> <switch blocks>,<over blocks> <ms per fault> <shipped-policies.csv> [<ms per fault of another fill>]

The last argument gives the share of the run for a slower fill, such as the SD card's; the
traced runs filled from RAM, so <ms per fault> stays the RAM cost.

`arc` is the policy SLM-OS ships, which is not published ARC (#1528). Its counts come from
the csv, written by the runtime host test eviction_review_eval. That test also counts lru,
lfu and first_candidate; they must equal the counts made here. (Until 2026-12-24 the arc
column was refsim.py's published ARC: README.md, "Correction".)

For each <board>-seed<n>.sat.xz: the best simple policy (lru, lfu, arc, first_candidate) of
each trace, Belady, the offline rule `model_aware` of replay.py, and what Belady would save as
a share of the run. The run time is modelled: the traced run's seconds with its own faults
taken out, plus the replayed faults x the fitted cost. Seed 1 was also measured on the
board; the other seeds' shares are estimates. They are a little low: recording slows a
run down (Pi seed 1: 22.1 s against 15.5 s; Jetson: 57.8 s against 53.7 s).

"5 % from" is the cost of a fault from which Belady would save 5 % of the run (criterion 4),
with the same base, so it is a little high."""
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
    return [({'lru': r.refsim.sim(t, c, 'lru'), 'lfu': r.refsim.sim(t, c, 'lfu'),
              'first_candidate': r.first_candidate(t, c)},
             r.refsim.sim(t, c, 'opt'), r.model_aware(trace, c)) for c in caps]


def main():
    d, caps, ms = sys.argv[1], [int(c) for c in sys.argv[2].split(',')], float(sys.argv[3])
    fill = float(sys.argv[5]) if len(sys.argv) > 5 else ms
    shipped = {}
    for line in open(sys.argv[4]).read().splitlines()[1:]:
        trace, blocks, policy, faults = line.split(',')
        shipped.setdefault((trace, int(blocks)), {})[policy] = int(faults)
    runs = [json.loads(line) for line in open(f'{d}/traces.jsonl')]
    paths = [f'{d}/{x["board"]}-seed{x["seed"]}.sat.xz' for x in runs]
    with ProcessPoolExecutor(5) as ex:
        res = list(ex.map(one, [(p, caps) for p in paths]))
    for i, c in enumerate(caps):
        print(f'\n{c} blocks:\n\n| Seed | lru | lfu | arc | first_candidate | best simple | Belady | '
              'to gain, share of the run | 5 % from, ms per fault | model_aware | its share of the gain |')
        print('|---|---|---|---|---|---|---|---|---|---|---|')
        for x, out in zip(runs, res):
            here, opt, aware = out[i]
            name = f'{x["board"]}-seed{x["seed"]}'
            simple = shipped[name, c]
            differ = [n for n in here if here[n] != simple[n]]
            if differ:
                sys.exit(f'{name}, {c} blocks: the csv differs from the replay for {differ}')
            best = min(SIMPLE, key=simple.get)
            base = x['seconds'] - x['pager']['faults'] * ms / 1e3
            gap = simple[best] - opt
            need = gap - 0.05 * simple[best]
            even = f'{0.05 * base * 1e3 / need:.1f}' if need > 0 else 'never'
            share = gap * fill / 1e3 / (base + simple[best] * fill / 1e3)
            print(f'| {x["seed"]} | ' + ' | '.join(str(simple[n]) for n in SIMPLE)
                  + f' | {best} | {opt} | {share:.1%} | {even} | {aware} | '
                  + (f'{(simple[best] - aware) / gap:.0%} |' if gap else '- |'))


if __name__ == '__main__':
    main()
