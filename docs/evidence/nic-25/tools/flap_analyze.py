#!/usr/bin/env python3
"""Link-flap axis for the #25 bundles (OS-neutral, duration-only).

Inputs:
  ping log   : server-side `ping -D -O -i 0.1 -W 1 <dut>` output
               ("[epoch] 64 bytes ... icmp_seq=N" / "no answer yet for icmp_seq=N")
  carrier log: DUT-side lines "[<seconds>] ... link down" / "... link up"
               (any monotonic DUT clock; only differences are used)
  skip       : number of leading carrier down/up pairs to ignore (discarded flaps)

For each flap k (pairs in order, matched to ping outages in order):
  carrier_down_s     = up_k - down_k                 (DUT clock)
  outage_s           = first reply after - last reply before the gap (server clock)
  replug_to_ping_s   = outage_s - carrier_down_s     (recovery after carrier returns)
Writes JSON lines to stdout.
"""
import json
import re
import sys


def outages(ping_path, min_gap=1.0):
    t_prev = None
    gaps = []
    for line in open(ping_path):
        if "discarded" in line:
            gaps.append("SKIP")
            continue
        m = re.match(r"\[(\d+\.\d+)\] \d+ bytes from", line)
        if not m:
            continue
        t = float(m.group(1))
        if t_prev is not None and t - t_prev > min_gap:
            gaps.append((t_prev, t))
        t_prev = t
    return gaps


def carriers(path):
    downs, pairs = None, []
    for line in open(path):
        if "discarded" in line:
            pairs.append("SKIP")
            continue
        m = re.match(r"\[\s*(\d+\.\d+)\].*\blink (down|up)\b", line, re.I)
        if not m:
            continue
        t, ev = float(m.group(1)), m.group(2).lower()
        if ev == "down":
            downs = t
        elif downs is not None:
            pairs.append((downs, t))
            downs = None
    return pairs


def strip_skipped(items):
    # drop everything up to and including the last SKIP marker
    if "SKIP" in items:
        last = len(items) - 1 - items[::-1].index("SKIP")
        items = items[last + 1:]
    return items


def main():
    ping_path, car_path = sys.argv[1], sys.argv[2]
    gaps = strip_skipped(outages(ping_path))
    pairs = strip_skipped(carriers(car_path))
    for k, ((d, u), (a, b)) in enumerate(zip(pairs, gaps), 1):
        car = u - d
        out = b - a
        print(json.dumps({"flap": k, "carrier_down_s": round(car, 3), "outage_s": round(out, 3),
                          "replug_to_ping_s": round(out - car, 3)}))
    if len(pairs) != len(gaps):
        print("WARN: %d carrier pairs vs %d ping outages" % (len(pairs), len(gaps)), file=sys.stderr)


if __name__ == "__main__":
    main()
