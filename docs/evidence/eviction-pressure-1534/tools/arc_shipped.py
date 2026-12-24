#!/usr/bin/env python3
"""Faults of the `arc` SLM-OS ships on the recorded traces, with time passing (#1534 step 0).

usage: arc_shipped.py <traces dir> <blocks>,<blocks> <ms per fault> <shipped-policies.csv> [<ms per fault of another fill>]

The shipped `arc` (runtime/src/mm/eviction/arc.rs) learns only when an evicted block is
faulted back within 200 ms of its eviction (EVICTION_FEEDBACK_WINDOW_NS, tracker.rs). Its
fault count therefore depends on real time, which the traces do not hold. The runtime host
test's clock stands still, so there every evicted block counts as recent.

A separate implementation, which shares no code with the runtime. First check: with a clock
that stands still, every count must equal the csv from the host test, or the tool stops. Then
time passes: the traced run's seconds without its faults are spread over the bytes read, and
every fault takes the given time (column nominal). No idle time between requests is counted.
The compute time per byte is only a mean, and the count jumps with the timing. So lowest and
highest are over 33 timings: compute time x 0.5 to 2 in 11 steps, each with a fault's time
x 0.8, 1 and 1.2. That is a sample, not a bound. A model, not a board result."""
import json
import os
import sys
from collections import deque
from concurrent.futures import ProcessPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import replay as r  # noqa: E402

BLOCK = 2 * 1024 * 1024
GHOSTS = TRACKED = 256          # ARC_DEFAULT_GHOST_SIZE, EVICTION_TRACKER_CAPACITY
WINDOW = 0.2                    # s
SCALES = (0.5, 0.6, 0.7, 0.8, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2)


def reads(path):
    """[((model, block), bytes)], consecutive reads of one block joined."""
    out = []
    for kind, model, _, length, offset in r.records(path):
        at, end = offset, offset + length
        while kind == 0 and at < end:
            stop = min(end, (at // BLOCK + 1) * BLOCK)
            key = (model, at // BLOCK)
            if out and out[-1][0] == key:
                out[-1][1] += stop - at
            else:
                out.append([key, stop - at])
            at = stop
    return out


def arc(trace, cap, per_byte, fault):
    """Faults; per_byte and fault in seconds."""
    slot_of, key_in, used = {}, [None] * cap, [0] * cap
    t1, t2, b1, b2 = deque(), deque(), deque(), deque()     # slots, oldest first
    p, faults, now = 0.0, 0, 0.0
    evicted = deque()                                       # (key, slot, time)
    for t, (key, size) in enumerate(trace):
        if key in slot_of:
            used[slot_of[key]] = t
            now += size * per_byte
            continue
        if faults < cap:
            slot = faults                                   # the lowest free slot
        else:
            while evicted and now - evicted[0][2] > WINDOW:
                evicted.popleft()
            if t1 and len(t1) > p:
                among = t1
            else:
                among = t2 or t1 or range(cap)              # nothing learned yet: LRU
            slot = min(among, key=used.__getitem__)
            if len(evicted) == TRACKED:
                evicted.popleft()
            evicted.append((key_in[slot], slot, now))
            del slot_of[key_in[slot]]
            for live, ghost in ((t1, b1), (t2, b2)):
                if slot in live:
                    live.remove(slot)
                    ghost.append(slot)
                    break
            for ghost in (b1, b2):
                while len(ghost) > GHOSTS:
                    ghost.popleft()
        faults += 1
        slot_of[key], key_in[slot], used[slot] = slot, key, t
        # The content is looked up before the block is filled.
        hit = next((e for e in reversed(evicted) if e[0] == key), None)
        if hit:
            evicted.remove(hit)
            old = hit[1]
            if old in t1:
                t1.remove(old)
                t2.append(old)
            elif old in t2:
                t2.remove(old)
                t2.append(old)
            elif old in b1:
                p = min(p + max(1, len(b2) // len(b1)), GHOSTS)
                b1.remove(old)
                t2.append(old)
            elif old in b2:
                p = max(p - max(1, len(b1) // len(b2)), 0)
                b2.remove(old)
                t2.append(old)
            else:
                t1.append(old)
        now += fault + size * per_byte
    return faults


def one(job):
    path, caps, compute, fill, frozen = job
    trace = reads(path)
    rate = compute / sum(size for _, size in trace)
    out = []
    for cap, want in zip(caps, frozen):
        still = arc(trace, cap, 0, 0)
        if still != want:
            return f'{os.path.basename(path)}, {cap} blocks: {still} faults, the host test has {want}'
        swept = [arc(trace, cap, rate * k, fill * f) for k in SCALES for f in (0.8, 1, 1.2)]
        out.append((still, arc(trace, cap, rate, fill), min(swept), max(swept)))
    return out


def main():
    d, caps, ms = sys.argv[1], [int(c) for c in sys.argv[2].split(',')], float(sys.argv[3])
    fill = float(sys.argv[5]) if len(sys.argv) > 5 else ms
    host = {}
    for line in open(sys.argv[4]).read().splitlines()[1:]:
        trace, blocks, policy, faults = line.split(',')
        host[trace, int(blocks), policy] = int(faults)
    jobs, names = [], []
    for line in open(f'{d}/traces.jsonl'):
        x = json.loads(line)
        name = f'{x["board"]}-seed{x["seed"]}'
        compute = x['seconds'] - x['pager']['faults'] * ms / 1e3
        jobs.append((f'{d}/{name}.sat.xz', caps, compute, fill / 1e3, [host[name, c, 'arc'] for c in caps]))
        names.append(name)
    with ProcessPoolExecutor(5) as ex:
        res = list(ex.map(one, jobs))
    for x in res:
        if isinstance(x, str):
            sys.exit(x)
    print('trace,blocks,ms_per_fault,clock_stands_still,nominal,lowest,highest')
    for name, out in zip(names, res):
        for cap, counts in zip(caps, out):
            print(name, cap, f'{fill:g}', *counts, sep=',')


if __name__ == '__main__':
    main()
