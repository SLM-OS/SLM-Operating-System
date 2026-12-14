#!/usr/bin/env python3
"""Independent reference cache simulator (stdlib only), used to cross-check the Rust
harness's baselines. It shares no code with SLM-OS or slm-os-page-sim.

One fully associative cache of `cap` blocks; every access to a block not in the cache is a
miss (cold misses included). Policies:
  lru      evict least recently used
  lfu      evict fewest accesses since the block was loaded (in-cache frequency, reset on
           reload), ties broken by least recent use: the semantics of SLM-OS's LfuPolicy
  fifo     evict the block loaded first
  mru_load evict the block loaded last ("LIFO")
  clock    second chance: one reference bit per frame, set on load and on every hit; the
           hand starts at frame 0, skips (and clears) frames with the bit set, evicts the
           first frame found clear, and the new block takes that frame; the hand then moves
           past it
  arc      Megiddo & Modha, FAST 2003, Fig. 4 (ghost lists B1/B2 of up to cap entries each)
  opt      Belady: evict the block whose next use is furthest away (never used again =
           infinitely far); ties broken by lowest block id
"""
import sys
from collections import OrderedDict


def sim(trace, cap, policy):
    if policy == "arc":
        return arc(trace, cap)
    if policy == "opt":
        return opt(trace, cap)
    if policy == "clock":
        return clock(trace, cap)
    cache = {}      # block -> [last_use, load_time, count]
    misses = 0
    for t, b in enumerate(trace):
        if b in cache:
            e = cache[b]
            e[0] = t
            e[2] += 1
            continue
        misses += 1
        if len(cache) >= cap:
            if policy == "lru":
                v = min(cache, key=lambda k: cache[k][0])
            elif policy == "lfu":
                v = min(cache, key=lambda k: (cache[k][2], cache[k][0]))
            elif policy == "fifo":
                v = min(cache, key=lambda k: cache[k][1])
            elif policy == "mru_load":
                v = max(cache, key=lambda k: cache[k][1])
            else:
                raise ValueError(policy)
            del cache[v]
        cache[b] = [t, t, 1]
    return misses


def clock(trace, cap):
    frames, ref, where = [None] * cap, [0] * cap, {}
    hand, misses, used = 0, 0, 0
    for b in trace:
        if b in where:
            ref[where[b]] = 1
            continue
        misses += 1
        if used < cap:
            f = used
            used += 1
        else:
            while ref[hand]:
                ref[hand] = 0
                hand = (hand + 1) % cap
            f = hand
            del where[frames[f]]
            hand = (hand + 1) % cap
        frames[f], ref[f], where[b] = b, 1, f
    return misses


def opt(trace, cap):
    nxt, last = [0] * len(trace), {}
    for i in range(len(trace) - 1, -1, -1):
        nxt[i] = last.get(trace[i], float("inf"))
        last[trace[i]] = i
    cache, misses = {}, 0     # block -> next use
    for i, b in enumerate(trace):
        if b in cache:
            cache[b] = nxt[i]
            continue
        misses += 1
        if len(cache) >= cap:
            v = max(cache, key=lambda k: (cache[k], -k if isinstance(k, int) else 0))
            del cache[v]
        cache[b] = nxt[i]
    return misses


def arc(trace, c):
    t1, t2, b1, b2 = OrderedDict(), OrderedDict(), OrderedDict(), OrderedDict()
    p, misses = 0.0, 0

    def replace(x):
        nonlocal p
        if t1 and (len(t1) > p or (x in b2 and len(t1) == p)):
            k, _ = t1.popitem(last=False)
            b1[k] = None
        else:
            k, _ = t2.popitem(last=False)
            b2[k] = None

    for x in trace:
        if x in t1:
            del t1[x]
            t2[x] = None
            continue
        if x in t2:
            t2.move_to_end(x)
            continue
        misses += 1
        if x in b1:
            p = min(c, p + max(len(b2) / len(b1), 1))
            replace(x)
            del b1[x]
            t2[x] = None
            continue
        if x in b2:
            p = max(0, p - max(len(b1) / len(b2), 1))
            replace(x)
            del b2[x]
            t2[x] = None
            continue
        if len(t1) + len(b1) == c:
            if len(t1) < c:
                b1.popitem(last=False)
                replace(x)
            else:
                t1.popitem(last=False)
        elif len(t1) + len(b1) < c and len(t1) + len(t2) + len(b1) + len(b2) >= c:
            if len(t1) + len(t2) + len(b1) + len(b2) == 2 * c:
                b2.popitem(last=False)
            replace(x)
        t1[x] = None
    return misses


POLICIES = ["lru", "lfu", "fifo", "mru_load", "clock", "arc", "opt"]

if __name__ == "__main__":
    # usage: refsim.py <cap> <comma-separated trace>
    cap, tr = int(sys.argv[1]), [x for x in sys.argv[2].split(",")]
    for pol in POLICIES:
        print(pol, sim(tr, cap, pol))
