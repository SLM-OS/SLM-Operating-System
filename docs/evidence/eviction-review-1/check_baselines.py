#!/usr/bin/env python3
"""Cross-check the harness against the independent simulator (reference/refsim.py).

1. Every trace of the given sets, per pool: the replay gives each pool its own
   policy instance and evicts within the pool, so refsim runs on the pool's own
   subsequence with that pool's capacity (`weight_blocks` for pool 0,
   `workspace_blocks` for pool 1). refsim's lru, lfu, clock, arc, mru_load and opt
   must equal the harness's lru, lfu, clock, arc_ref, load_mru and belady exactly:
   pool 0 against the CSV's weight_faults, the sum of both pools against faults.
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
        wres = defaultdict(dict)
        for r in csv.DictReader(open(os.path.join(here, "results", f"{s}.csv"))):
            wres[(r["file"], r["scenario"])][r["policy"]] = int(r["weight_faults"])
        for f, e in idx.items():
            _seed, scen = evt1.read(os.path.join(tdir, f))
            for name, recs in scen:
                caps = {0: e["weight_blocks"], 1: e["workspace_blocks"]}
                per_pool = {pool: [(r[0], r[3]) for r in recs if r[1] == pool] for pool in (0, 1)}
                for rp, hp in PAIRS:
                    w = refsim.sim(per_pool[0], caps[0], rp) if per_pool[0] else 0
                    ws = refsim.sim(per_pool[1], caps[1], rp) if per_pool[1] else 0
                    for label, want, table in (("total", w + ws, res), ("weight", w, wres)):
                        row = table.get((f, name)) or table.get((f, name[:15]), {})
                        got = row.get(hp)
                        checked += 1
                        if got != want:
                            mism += 1
                            print(f"MISMATCH {s} {f}/{name} {hp} {label}: harness {got}, refsim {rp} {want}")
        print(f"{s}: {len(res)} traces; below-OPT {below}; refsim comparisons {checked}, mismatches {mism}")
        bad += below + mism
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
