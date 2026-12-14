#!/usr/bin/env python3
"""Cross-check the harness against the independent simulator (reference/refsim.py).

1. Every single-pool trace of the given sets (all records in pool 0, so the
   cache is one pool of `weight_blocks`): refsim's lru, lfu, clock, arc,
   mru_load and opt must equal the harness's lru, lfu, clock, arc_ref,
   load_mru and belady fault counts exactly.
2. Every trace of every set: no policy has fewer faults than belady.

usage: check_baselines.py <traces dir of set>:<set> ...
       (traces dir as written by run_eval.sh, e.g. <work>/traces-families:families)
"""
import csv, json, os, sys
from collections import defaultdict

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "reference"))
sys.path.insert(0, os.path.join(here, "generators"))
import refsim  # noqa: E402
import evt1  # noqa: E402

PAIRS = [("lru", "lru"), ("lfu", "lfu"), ("clock", "clock"), ("arc", "arc_ref"),
         ("mru_load", "load_mru"), ("opt", "belady")]


def main(args):
    bad = 0
    for arg in args:
        tdir, s = arg.rsplit(":", 1)
        idx = {e["file"]: e for e in json.load(open(os.path.join(tdir, "index.json")))}
        res = defaultdict(dict)
        for r in csv.DictReader(open(os.path.join(here, "results", f"{s}.csv"))):
            res[(r["file"], r["scenario"])][r["policy"]] = int(r["faults"])
        below = 0
        for k, v in res.items():
            for p, f in v.items():
                if f < v["belady"]:
                    print(f"BELOW OPT: {s} {k} {p} {f} < {v['belady']}"); below += 1
        checked = mism = 0
        for f, e in idx.items():
            _seed, scen = evt1.read(os.path.join(tdir, f))
            for name, recs in scen:
                if any(r[1] != 0 for r in recs):
                    continue
                trace = [(r[0], r[3]) for r in recs]
                for rp, hp in PAIRS:
                    want = refsim.sim(trace, e["weight_blocks"], rp)
                    got = res[(f, name[:15])].get(hp)
                    checked += 1
                    if got != want:
                        mism += 1
                        print(f"MISMATCH {s} {f}/{name} {hp}: harness {got}, refsim {rp} {want}")
        print(f"{s}: {len(res)} traces; below-OPT {below}; refsim comparisons {checked}, mismatches {mism}")
        bad += below + mism
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
