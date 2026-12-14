#!/usr/bin/env python3
"""Candidate-order control (results/perm.csv): each policy against itself with the
candidate list reversed (@rev) or shuffled (@shuf). An order-free policy gives the
same faults; a policy that reads the slot order does not. Prints Markdown."""
import csv, os
from collections import defaultdict
here = os.path.dirname(os.path.abspath(__file__))
r = defaultdict(dict)
acc = {}
rows = list(csv.DictReader(open(os.path.join(here, "results", "perm.csv"))))
rows += list(csv.DictReader(open(os.path.join(here, "results", "perm-order-free.csv"))))
for row in rows:
    acc[(row["file"], row["scenario"])] = int(row["accesses"])
    fam = "train" if row["file"].startswith("embedded") else ("pagesim" if "_s20" in row["file"] else row["file"].split("_s")[0].split("-")[0])
    r[(fam, row["file"], row["scenario"])][row["policy"]] = int(row["faults"])
    r[(fam, row["file"], row["scenario"])]["_acc"] = int(row["accesses"])
groups = defaultdict(list)
for k, v in r.items():
    groups[k[0]].append(v)
pairs = [("lru", "@rev"), ("lru", "@shuf"), ("belady", "@rev"), ("belady", "@shuf"),
         ("first_candidate", "@rev"), ("first_candidate", "@shuf"),
         ("mlp", "@rev"), ("mlp", "@shuf"), ("xgboost", "@shuf"), ("cacheus", "@shuf")]
print("| group | traces | " + " | ".join(f"{p}{s}" for p, s in pairs) + " |")
print("|---|---|" + "---|" * len(pairs))
tot = defaultdict(lambda: [0, 0, 0, 0])
for g in ["train", "pagesim", "loop", "scan", "zipf", "phase", "mixed"]:
    vs = groups.get(g, [])
    if not vs: continue
    cells = []
    for p, s in pairs:
        base = sum(v[p] for v in vs); alt = sum(v[p + s] for v in vs)
        same = sum(1 for v in vs if v[p] == v[p + s])
        big = max(abs(v[p + s] - v[p]) / v["_acc"] for v in vs)
        t = tot[(p, s)]; t[0] += base; t[1] += alt; t[2] += same; t[3] += len(vs)
        cells.append(f"{100*(alt-base)/base:+.1f} %; {same}/{len(vs)} equal; max {100*big:.2f}")
    print(f"| {g} | {len(vs)} | " + " | ".join(cells) + " |")
print("| all | " + str(sum(len(v) for v in groups.values())) + " | " + " | ".join(
    f"{100*(tot[(p,s)][1]-tot[(p,s)][0])/tot[(p,s)][0]:+.1f} % ({tot[(p,s)][2]}/{tot[(p,s)][3]} equal)" for p, s in pairs) + " |")
print("\nCell: change in total faults when the candidate list is permuted (permuted minus original, "
      "relative to original); the number of traces whose fault count did not change; and the "
      "largest change on one trace, in points of fault rate (faults per 100 accesses).")
