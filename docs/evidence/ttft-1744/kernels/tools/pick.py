#!/usr/bin/env python3
"""Apply METHOD.md: pick the best column per shape and row count from run 1 and
read its time from run 2.

  pick.py run1.csv run2.csv
"""
import csv
import statistics
import sys
from collections import defaultdict

# (q6, K, N): (name, launches per prompt step)
MODELS = {
    "Qwen2.5-1.5B": {
        (0, 1536, 8960): ("gate, up Q4", 56), (0, 1536, 1536): ("q, o Q4", 56),
        (0, 8960, 1536): ("down Q4", 14), (1, 8960, 1536): ("down Q6", 14),
        (0, 1536, 256): ("k, v Q4", 42), (1, 1536, 256): ("v Q6", 14)},
    "Llama-3.2-1B": {
        (0, 2048, 8192): ("gate, up Q4", 32), (0, 2048, 2048): ("q, o Q4", 32),
        (0, 8192, 2048): ("down Q4", 8), (1, 8192, 2048): ("down Q6", 8),
        (0, 2048, 512): ("k, v Q4", 24), (1, 2048, 512): ("v Q6", 8)},
}


def medians(path):
    t = defaultdict(list)
    for r in csv.DictReader(open(path)):
        t[(int(r["q6"]), int(r["K"]), int(r["N"])), int(r["B"]), r["col"]].append(float(r["us"]))
    return {k: statistics.median(v) for k, v in t.items()}


def main():
    m1, m2 = medians(sys.argv[1]), medians(sys.argv[2])
    rows = sorted({k[1] for k in m1})
    for model, shapes in MODELS.items():
        print(f"\n{model}: us per launch per 64 rows, now -> chosen (column)")
        total = {b: [0.0, 0.0] for b in rows}
        for shape, (name, count) in shapes.items():
            for b in rows:
                cols = [k[2] for k in m1 if k[0] == shape and k[1] == b and k[2] != "now"]
                if not cols:
                    sys.exit(f"{name} at {b} rows has no candidate that passed its checks")
                best = min(cols, key=lambda c: m1[shape, b, c])
                now, new = (m2[shape, b, c] * 64 / b for c in ("now", best))
                total[b][0] += now * count / 1e3
                total[b][1] += new * count / 1e3
                slow = "  SLOWER" if b == 64 and new > 1.01 * now else ""
                print(f"  {name:12} B={b:<4} {now:7.1f} -> {new:7.1f}  x{new / now:.3f} {best}{slow}")
        print("  sum, ms per 64 rows:")
        for b in rows:
            print(f"    B={b:<4} {total[b][0]:6.2f} -> {total[b][1]:6.2f}")


if __name__ == "__main__":
    main()
