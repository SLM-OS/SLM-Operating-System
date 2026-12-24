#!/usr/bin/env python3
"""Replay a recorded trace offline and compare with the board (#1534 step 0).

usage: replay.py <trace.sat[.xz]> <blocks>[,<blocks>...] [--board <arms.jsonl> [--fault-ms <ms>]]

Reads the weight accesses with scripts/slm-trace-to-evt.py and counts the faults of an
empty pool of <blocks> 2 MB blocks: lru, lfu, arc_published and opt (Belady) with
eviction-review-1's refsim.py, which shares no code with SLM-OS, and first_candidate
(evict the lowest-numbered pool slot; a new block takes the lowest free one) here.
arc_published is ARC as published, not the `arc` SLM-OS ships (#1528); for the shipped one see
arc_shipped.py and results/arc-timed.csv.
With --board, compares lru, lfu and first_candidate with every arm of the same pool size:
its first pass runs the traced requests on an empty pool, so the counts must be equal.
Exits 1 if one is not. lru and lfu are checked by independent code; first_candidate by the
model in this file. The check covers the cutting into blocks, the counting and the policy;
that the right bytes were read is shown by the text and by the pager's own comparison."""
import importlib.util
import json
import lzma
import os
import sys
import tempfile
from collections import OrderedDict

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../..'))


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


conv = module('conv', f'{REPO}/scripts/slm-trace-to-evt.py')
refsim = module('refsim', f'{REPO}/docs/evidence/eviction-review-1/reference/refsim.py')


def first_candidate(trace, cap):
    slots, where, faults = [None] * cap, {}, 0
    used = 0
    for b in trace:
        if b in where:
            continue
        faults += 1
        if used < cap:
            s, used = used, used + 1
        else:
            s = 0
            del where[slots[0]]
        slots[s], where[b] = b, s
    return faults


def model_aware(trace, cap, keep=2):
    """A rule that is not in SLM-OS, as a yardstick (LOG.md, 11): evict the least recently
    used block of the models that are not running; if there is none, the running model's
    most recently used block but `keep`. `trace` holds (model, block)."""
    pool, faults = OrderedDict(), 0
    for b in trace:
        if b in pool:
            pool.move_to_end(b)
            continue
        faults += 1
        if len(pool) >= cap:
            victim = next((x for x in pool if x[0] != b[0]), None)
            if victim is None:
                recent = reversed(pool)
                for _ in range(keep + 1):
                    victim = next(recent)
            del pool[victim]
        pool[b] = True
    return faults


def records(path):
    if path.endswith('.xz'):
        with tempfile.NamedTemporaryFile(suffix='.sat') as f:
            f.write(lzma.open(path).read())
            f.flush()
            return records(f.name)
    _, recs, dropped = conv.read_sat(path)
    if dropped:
        sys.exit(f'{path}: {dropped} records dropped')
    return recs


def accesses(path):
    return [(m, b) for m, pool, _, b in conv.convert(records(path), weights_only=True)]


def main():
    path, sizes = sys.argv[1], [int(x) for x in sys.argv[2].split(',')]
    t = accesses(path)
    # refsim.opt breaks ties on integer keys.
    ids = {b: i for i, b in enumerate(dict.fromkeys(t))}
    named, t = t, [ids[b] for b in t]
    print(f'{os.path.basename(path)}: {len(t)} accesses, {len(ids)} blocks')
    got = {}
    for cap in sizes:
        r = {'arc_published' if p == 'arc' else p: refsim.sim(t, cap, p) for p in ('lru', 'lfu', 'arc', 'opt')}
        r['first_candidate'] = first_candidate(t, cap)
        r['model_aware'] = model_aware(named, cap)
        got[cap] = r
        print(f'  {cap} blocks:', ' '.join(f'{k}={v}' for k, v in r.items()))
    if '--board' not in sys.argv:
        return 0
    bad = n = 0
    spent = {}      # (blocks, policy) -> seconds of the first pass, per boot
    for line in open(sys.argv[sys.argv.index('--board') + 1]):
        a = json.loads(line)
        policy = a['arm'].removesuffix('-sd').split('-', 1)[-1]
        # fit-lru on the Jetson and over-lru-sd run other requests.
        if policy not in ('lru', 'lfu', 'first_candidate') or not a['arm'].startswith(('switch-', 'over-')) \
                or a['arm'] == 'over-lru-sd' or a['pool_mb'] // 2 not in got:
            continue
        f, want = a['first_pass'], got[a['pool_mb'] // 2][policy]
        same = f['faults'] == want and f['accesses'] == len(t)
        n, bad = n + 1, bad + (not same)
        print(f'  cycle {a["cycle"]} {a["arm"]}: board {f["faults"]} faults of {f["accesses"]},'
              f' replay {want} of {len(t)}', '' if same else '  DIFFERENT')
        first = a['requests'][:len(a['requests']) // a['passes']]
        own = (f['fill_ns'] + f['decide_ns']) / f['faults'] / 1e6
        spent.setdefault((a['pool_mb'] // 2, want, policy, a['arm'].endswith('-sd')), []).append(
            (sum(q['total_ms'] for q in first) / 1000, own))
    print(f'{n - bad} of {n} arms equal')
    if '--fault-ms' in sys.argv:        # criterion 4; the SD arm uses its own fill time
        for (cap, faults, policy, sd), v in sorted(spent.items(), key=lambda e: (-e[0][0], e[0][3], e[0][1])):
            run, own = (sum(x) / len(v) for x in zip(*v))
            cost = own if sd else float(sys.argv[sys.argv.index('--fault-ms') + 1])
            save = (faults - got[cap]['opt']) * cost / 1000
            print(f'  {cap} blocks, {policy}{" from SD" if sd else ""}: {faults} faults, Belady {got[cap]["opt"]}, '
                  f'{cost:.3f} ms each; at most {save:.2f} s of {run:.2f} s to gain, {100 * save / run:.1f} %')
    return 1 if bad or not n else 0


if __name__ == '__main__':
    sys.exit(main())
