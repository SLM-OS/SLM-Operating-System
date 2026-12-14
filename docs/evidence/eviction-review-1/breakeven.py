#!/usr/bin/env python3
"""Break-even fault reduction for each learned policy against a simple one.

Every eviction decision serves one fault, so a replay with F faults costs
F * (fill + d) ns, where fill is the cost of loading the faulted block and d the
policy's decision cost. A learned policy l beats a simple policy s only if
F_l * (fill + d_l) < F_s * (fill + d_s), i.e. its fault count must be lower by at
least 1 - (fill + d_s) / (fill + d_l). Inputs: the p50 values in decide/*.txt
(bench eviction-decide on the board). Prints Markdown."""
D = {  # board -> candidates -> policy -> p50 ns
 "jetson-nano-1": {8: dict(first_candidate=32, lru=32, lfu=32, arc=288, slm=352, xgboost=2688, mlp=2752, cacheus=5888),
                   64: dict(first_candidate=32, lru=96, lfu=96, arc=1504, slm=1888, xgboost=18080, mlp=18144, cacheus=37344),
                   256: dict(first_candidate=32, lru=352, lfu=384, arc=5632, slm=6144, xgboost=95360, mlp=95424, cacheus=193888)},
 "pi-5-2": {8: dict(first_candidate=19, lru=37, lfu=55, arc=592, slm=667, xgboost=4462, mlp=4593, cacheus=9833),
            64: dict(first_candidate=19, lru=148, lfu=204, arc=2889, slm=3555, xgboost=31592, mlp=31685, cacheus=65000),
            256: dict(first_candidate=19, lru=481, lfu=723, arc=10574, slm=11926, xgboost=157630, mlp=157556, cacheus=320445)},
}
FILL = {"jetson-nano-1": [("2 MB RAM copy", 1215744)],
        "pi-5-2": [("2 MB RAM copy", 2796241), ("2 MB littlefs-over-RAM read", 5232556)]}
print("| board | fill | candidates | slm | xgboost | mlp | cacheus |")
print("|---|---|---|---|---|---|---|")
for b, byc in D.items():
    for fname, fill in FILL[b]:
        for c, d in byc.items():
            s = min(d["first_candidate"], d["lru"], d["lfu"])
            cells = [f"{100*(1-(fill+s)/(fill+d[p])):.2f} %" for p in ("slm", "xgboost", "mlp", "cacheus")]
            print(f"| {b} | {fname} ({fill/1e6:.2f} ms) | {c} | " + " | ".join(cells) + " |")
print("\nCell: the fault reduction against the cheapest simple policy (first_candidate, lru or lfu"
      " at that size) needed before the learned policy's own decision time is paid back.")
