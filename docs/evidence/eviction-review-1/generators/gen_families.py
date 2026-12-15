#!/usr/bin/env python3
"""Workload families from the caching literature, for a 64-block cache.

Every trace is generated from a fixed seed with Python's `random.Random(f"{family}/{param}/{seed}")` only
(stdlib; the bytes depend only on the seed and this file). One EVT1 file per
(family, parameter point, seed), one scenario per file. All accesses go to the weight
pool (pool 0) with access_pattern 0 (SEQUENTIAL): no production code in SLM-OS sets
`access_pattern`, so 0 is what the policies would see on a real allocation
(`model_mem::set_access_pattern` has no caller outside the replay harness).

Families (C = cache size in blocks = 64, L = trace length = 12,000 accesses):
  loop   - cyclic access over N = r*C blocks in a seed-permuted order (LRU's worst case
           for r > 1); 3% of accesses go to a uniformly chosen block from a separate
           cold set of 4C blocks.          r in {1.1, 1.5, 3.0}
  scan   - a hot set of 0.75C blocks accessed uniformly at random, interrupted every
           512 hot accesses by a sequential scan of S never-reused blocks (scan
           pollution).                     S in {32, 64, 128}
  zipf   - i.i.d. Zipf(alpha) over 8C blocks, rank-to-block mapping seed-permuted.
                                           alpha in {0.7, 1.0, 1.3}
  phase  - alternating phases of P accesses: a recency phase (uniform over a 48-block
           window that slides forward by one new block every 4 accesses) and a
           frequency phase (half the accesses Zipf(1.0) over a fixed 256-block set, half
           one-shot cold blocks).          P in {1000, 3000, 6000}
  mixed  - three tenants interleaved at random: a 40-block loop, Zipf(0.9) over 200
           blocks, and one-shot sequential cold blocks; the tenant shares are the
           parameter.                      (loop, zipf, cold) in {(.5,.3,.2), (.3,.5,.2), (.4,.3,.3)}

Usage: gen_families.py <out_dir> [--seeds 1001-1010]
"""
import argparse, bisect, itertools, json, os, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import evt1  # noqa: E402

C = 64
L = 12000


def zipf_sampler(rng, n, alpha):
    w = [1.0 / (k ** alpha) for k in range(1, n + 1)]
    cdf = list(itertools.accumulate(w))
    tot = cdf[-1]
    perm = list(range(n))
    rng.shuffle(perm)
    return lambda: perm[min(bisect.bisect_left(cdf, rng.random() * tot), n - 1)]


def gen_loop(rng, r):
    n = int(round(r * C))
    order = list(range(n))
    rng.shuffle(order)
    cold_base = 100000
    out, i = [], 0
    while len(out) < L:
        if rng.random() < 0.03:
            out.append(cold_base + rng.randrange(4 * C))
        else:
            out.append(order[i % n])
            i += 1
    return out


def gen_scan(rng, s):
    hot = list(range(int(0.75 * C)))
    nxt = 100000
    out = []
    while len(out) < L:
        for _ in range(512):
            out.append(rng.choice(hot))
        for _ in range(s):
            out.append(nxt)
            nxt += 1
    return out[:L]


def gen_zipf(rng, alpha):
    z = zipf_sampler(rng, 8 * C, alpha)
    return [z() for _ in range(L)]


def gen_phase(rng, p):
    z = zipf_sampler(rng, 256, 1.0)
    freq_base, win_base, cold = 10000, 50000, 200000
    win_lo = 0
    out, phase = [], 0
    while len(out) < L:
        for k in range(p):
            if phase == 0:
                out.append(win_base + win_lo + rng.randrange(48))
                if k % 4 == 3:
                    win_lo += 1
            else:
                if rng.random() < 0.5:
                    out.append(freq_base + z())
                else:
                    out.append(cold)
                    cold += 1
        phase ^= 1
    return out[:L]


def gen_mixed(rng, shares):
    z = zipf_sampler(rng, 200, 0.9)
    loop_n, li, cold = 40, 0, 300000
    out = []
    a, b, _c = shares
    for _ in range(L):
        u = rng.random()
        if u < a:
            out.append(li % loop_n)
            li += 1
        elif u < a + b:
            out.append(1000 + z())
        else:
            out.append(cold)
            cold += 1
    return out


FAMILIES = {
    "loop": (gen_loop, [1.1, 1.5, 3.0]),
    "scan": (gen_scan, [32, 64, 128]),
    "zipf": (gen_zipf, [0.7, 1.0, 1.3]),
    "phase": (gen_phase, [1000, 3000, 6000]),
    "mixed": (gen_mixed, [(0.5, 0.3, 0.2), (0.3, 0.5, 0.2), (0.4, 0.3, 0.3)]),
}


def point_name(fam, param):
    if isinstance(param, tuple):
        return f"{fam}-" + "-".join(f"{int(x*100)}" for x in param)
    return f"{fam}-{param}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--seeds", default="1001-1010")
    a = ap.parse_args()
    lo, hi = map(int, a.seeds.split("-"))
    os.makedirs(a.out, exist_ok=True)
    index = []
    for fam, (fn, params) in FAMILIES.items():
        for param in params:
            for seed in range(lo, hi + 1):
                rng = random.Random(f"{fam}/{param}/{seed}")
                blocks = fn(rng, param)
                recs = [(*evt1.block_key(b)[:1], 0, 0, evt1.block_key(b)[1]) for b in blocks]
                name = point_name(fam, param)
                path = os.path.join(a.out, f"{name}_s{seed}.evt")
                evt1.write(path, seed, [(name[:15], recs)])
                index.append({"file": os.path.basename(path), "family": fam, "point": name,
                              "param": param, "seed": seed, "accesses": len(recs),
                              "distinct_blocks": len(set(blocks)), "weight_blocks": C,
                              "workspace_blocks": 1, "split": "ood-literature"})
    json.dump(index, open(os.path.join(a.out, "index.json"), "w"), indent=1)
    print(f"wrote {len(index)} traces to {a.out}")


if __name__ == "__main__":
    main()
