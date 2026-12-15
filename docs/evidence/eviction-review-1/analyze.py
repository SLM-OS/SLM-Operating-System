#!/usr/bin/env python3
"""eviction-review-1 analysis: fault rates per policy, paired differences
against the best simple policy, with t confidence intervals.

usage: analyze.py <set> [<set> ...]   reads results/<set>.csv + results/<set>.index.json,
                                      prints Markdown to stdout.

Method
- Unit: one trace (one seed of one scenario point). Fault rate = faults / accesses
  (all pools). A "point" is a family parameter value (e.g. zipf alpha 1.0); its
  traces differ only in seed.
- Simple policies: SIMPLE below. The best simple policy of a point is the one
  with the lowest mean fault rate over that point's seeds. Picking it on the
  same traces it is compared on favours the simple side slightly; the report
  says so.
- For each other policy p: d_i = rate(p, seed i) - rate(best simple, seed i).
  Mean, sample SD, 95 % t interval (df = n - 1). p is "better" only if the
  whole interval is below 0, "worse" only if above 0, else "no difference
  shown". The Bonferroni column repeats the test at alpha = 0.05 / m, m = the
  number of (point, policy) comparisons in the set.
- Points with a single trace (n = 1) get no interval.
"""
import csv, json, math, os, sys
from collections import defaultdict

SIMPLE = ["lru", "lfu", "arc", "arc_ref", "clock", "random", "first_candidate", "load_mru"]
OTHER = ["slm", "xgboost", "mlp", "cacheus"]
ORACLE = "belady"
here = os.path.dirname(os.path.abspath(__file__))


def betacf(a, b, x):
    m, qab, qap, qam = 1, a + b, a + 1, a - 1
    c, d = 1.0, 1.0 - qab * x / qap
    d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
    h = d
    for m in range(1, 300):
        m2 = 2 * m
        aa = m * (b - m) * x / ((qam + m2) * (a + m2))
        d = 1.0 + aa * d; d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
        c = 1.0 + aa / c if abs(c) > 1e-300 else 1e300
        h *= d * c
        aa = -(a + m) * (qab + m) * x / ((a + m2) * (qap + m2))
        d = 1.0 + aa * d; d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
        c = 1.0 + aa / c if abs(c) > 1e-300 else 1e300
        de = d * c
        h *= de
        if abs(de - 1.0) < 1e-14:
            break
    return h


def betai(a, b, x):
    if x <= 0: return 0.0
    if x >= 1: return 1.0
    bt = math.exp(math.lgamma(a + b) - math.lgamma(a) - math.lgamma(b) + a * math.log(x) + b * math.log(1 - x))
    return bt * betacf(a, b, x) / a if x < (a + 1) / (a + b + 2) else 1 - bt * betacf(b, a, 1 - x) / b


def t_cdf(t, df):
    x = df / (df + t * t)
    p = 0.5 * betai(df / 2, 0.5, x)
    return 1 - p if t > 0 else p


def t_quantile(q, df):
    lo, hi = 0.0, 1000.0
    for _ in range(200):
        mid = (lo + hi) / 2
        if t_cdf(mid, df) < q: lo = mid
        else: hi = mid
    return (lo + hi) / 2


def load(s):
    idx = {e["file"]: e for e in json.load(open(os.path.join(here, "results", f"{s}.index.json")))}
    rates = defaultdict(dict)  # trace (file, or file#scenario) -> policy -> rate
    scen = defaultdict(set)
    rows = list(csv.DictReader(open(os.path.join(here, "results", f"{s}.csv"))))
    for r in rows:
        scen[r["file"]].add(r["scenario"])
    for r in rows:
        key = r["file"] if len(scen[r["file"]]) == 1 else f'{r["file"]}#{r["scenario"]}'
        rates[key][r["policy"]] = int(r["faults"]) / int(r["accesses"])
    # A file holding several scenarios (the embedded training trace) gives
    # one trace per scenario, each its own point.
    for key in list(rates):
        if "#" in key:
            f, sc = key.split("#", 1)
            e = dict(idx[f]); e["point"] = sc; e["file"] = key
            idx[key] = e
    for f in [k for k in idx if "#" not in k and any(x.startswith(k + "#") for x in rates)]:
        del idx[f]
    return idx, rates


def point_of(e):
    return e.get("point") or e.get("param") or e["file"]


def analyze(s):
    idx, rates = load(s)
    groups = defaultdict(list)
    for f, e in idx.items():
        if f in rates:
            groups[(e.get("family", s), e.get("split", "?"), point_of(e))].append(f)
    m = sum(len(OTHER) for fs in groups.values() if len(fs) > 1)
    print(f"## Set `{s}`: {len(rates)} traces, {len(groups)} points, {m} comparisons\n")
    by_family = defaultdict(list)
    for k in sorted(groups): by_family[(k[0], k[1])].append(k)
    rows_out = []
    for (fam, split), keys in by_family.items():
        print(f"### {fam} (split: {split})\n")
        pols = [p for p in SIMPLE + OTHER + [ORACLE] if all(p in rates[f] for k in keys for f in groups[k])]
        print("| point | n | " + " | ".join(pols) + " |")
        print("|---|---|" + "---|" * len(pols))
        for k in keys:
            fs = groups[k]
            means = {p: sum(rates[f][p] for f in fs) / len(fs) for p in pols}
            best = min((p for p in pols if p in SIMPLE), key=lambda p: means[p])
            cells = []
            for p in pols:
                v = f"{means[p]:.4f}"
                cells.append(f"**{v}**" if p == best else v)
            print(f"| {k[2]} | {len(fs)} | " + " | ".join(cells) + " |")
        print()
        print("Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):\n")
        print("| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |")
        print("|---|---|---|---|---|---|---|---|")
        for k in keys:
            fs = sorted(groups[k])
            means = {p: sum(rates[f][p] for f in fs) / len(fs) for p in pols}
            best = min((p for p in pols if p in SIMPLE), key=lambda p: means[p])
            for p in [q for q in OTHER if q in pols]:
                d = [rates[f][p] - rates[f][best] for f in fs]
                n = len(d); mu = sum(d) / n
                if n < 2:
                    print(f"| {k[2]} | {best} | {p} | {mu:+.4f} | – | – | n = 1 | – |")
                    rows_out.append((s, fam, split, k[2], best, p, n, mu, None, None, None, "n=1", "n=1"))
                    continue
                sd = math.sqrt(sum((x - mu) ** 2 for x in d) / (n - 1))
                se = sd / math.sqrt(n)
                t = t_quantile(0.975, n - 1); tb = t_quantile(1 - 0.025 / max(m, 1), n - 1)
                lo, hi = mu - t * se, mu + t * se
                lob, hib = mu - tb * se, mu + tb * se
                v = "better" if hi < 0 else "worse" if lo > 0 else "no difference shown"
                vb = "better" if hib < 0 else "worse" if lob > 0 else "–"
                print(f"| {k[2]} | {best} | {p} | {mu:+.4f} | {sd:.4f} | [{lo:+.4f}, {hi:+.4f}] | {v} | {vb} |")
                rows_out.append((s, fam, split, k[2], best, p, n, mu, sd, lo, hi, v, vb))
        print()
    return rows_out


def print_headline(sets):
    """Pooled summary per split: every trace's fault rate minus its point's best
    simple policy (chosen per point as above), averaged over all traces of the
    split, with a 95 % t interval over traces; and the same for Belady. Splits with one
    trace per point (train-exact, ood-real) are left out: their traces are not replicates. Points
    contribute in proportion to their trace counts."""
    pooled = defaultdict(list)
    for s in sets:
        idx, rates = load(s)
        groups = defaultdict(list)
        for f, e in idx.items():
            if f in rates:
                groups[(e.get("split", "?"), point_of(e))].append(f)
        for (split, _pt), fs in groups.items():
            if split in ("train-exact", "ood-real"):
                continue  # one trace per point: traces are not independent replicates
            pols = set.intersection(*(set(rates[f]) for f in fs))
            best = min((p for p in SIMPLE if p in pols), key=lambda p: sum(rates[f][p] for f in fs))
            for f in fs:
                for p in OTHER + [ORACLE]:
                    if p in pols:
                        pooled[(s, split, p)].append(rates[f][p] - rates[f][best])
                pooled[(s, split, "best simple")].append(rates[f][best])
    print("## Headline: pooled over each split\n")
    print("| set | split | traces | mean best-simple fault rate | policy | mean diff vs best simple | 95 % CI |")
    print("|---|---|---|---|---|---|---|")
    for (s, split, p), d in sorted(pooled.items()):
        if p == "best simple":
            continue
        base = pooled[(s, split, "best simple")]
        n = len(d); mu = sum(d) / n
        if n > 1:
            sd = math.sqrt(sum((x - mu) ** 2 for x in d) / (n - 1)); h = t_quantile(0.975, n - 1) * sd / math.sqrt(n)
            ci = f"[{mu - h:+.4f}, {mu + h:+.4f}]"
        else:
            ci = "n = 1"
        print(f"| {s} | {split} | {n} | {sum(base)/len(base):.4f} | {p} | {mu:+.4f} | {ci} |")
    print()


if __name__ == "__main__":
    allrows = []
    for s in sys.argv[1:]:
        allrows += analyze(s)
    with open(os.path.join(here, "results", "differences.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["set", "family", "split", "point", "best_simple", "policy", "n", "mean_diff", "sd", "ci_lo", "ci_hi", "verdict", "bonferroni"])
        w.writerows(allrows)
    print_headline(sys.argv[1:])
    tally = defaultdict(lambda: defaultdict(int))
    for r in allrows:
        tally[(r[0], r[5])][r[11]] += 1
    print("## Tally (95 % CI verdicts)\n")
    print("| set | policy | better | no difference shown | worse | n = 1 |")
    print("|---|---|---|---|---|---|")
    for (s, p), c in sorted(tally.items()):
        print(f"| {s} | {p} | {c['better']} | {c['no difference shown']} | {c['worse']} | {c['n=1']} |")
