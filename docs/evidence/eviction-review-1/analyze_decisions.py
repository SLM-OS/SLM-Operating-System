#!/usr/bin/env python3
"""Summarises results/learned-decisions.csv (written by the ignored test
`weight_cache::tests::audit_learned_decisions`): for each learned policy and trace
group, the share of its eviction decisions that took the most recently loaded block,
the least recently used block, candidate index 0, that had more than one candidate at
the top score, and where the newest block alone had the top score. Prints Markdown."""
import csv, os
from collections import defaultdict
here = os.path.dirname(os.path.abspath(__file__))
A = defaultdict(lambda: defaultdict(lambda: [0] * 6))
K = ["decisions", "pick_newest_load", "pick_lru", "pick_index0", "top_tied", "newest_unique_top"]
for r in csv.DictReader(open(os.path.join(here, "results", "learned-decisions.csv"))):
    f = r["file"]
    g = ("train-exact" if f.startswith("embedded") else
         "real" if f.startswith(("qwen", "llama")) else
         "page-sim" if "_s20" in f else "family " + f.split("-")[0])
    a = A[r["policy"]][g]
    for i, k in enumerate(K):
        a[i] += int(r[k])
print("| policy | traces | decisions | newest load | LRU block | index 0 | top score tied | newest alone at top |")
print("|---|---|---|---|---|---|---|---|")
order = ["train-exact", "page-sim", "family loop", "family scan", "family zipf", "family phase", "family mixed", "real"]
for p in sorted(A):
    for g in order:
        if g not in A[p]:
            continue
        a = A[p][g]; d = a[0]
        print(f"| {p} | {g} | {d:,} | " + " | ".join(f"{100*a[i]/d:.1f} %" for i in range(1, 6)) + " |")
print("\nShares of eviction decisions, both pools. Traces: the 8 train-exact scenarios, the 80 "
      "page-sim instances of the first evaluation (`traces-pagesim-r0`, the control's set), seed 1001 "
      "of every family point, and the 8 real traces.")
