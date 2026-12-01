#!/usr/bin/env python3
"""Whole-system CPU of the Linux DUT during one iperf3 test (#25 final run).

Input: a /proc/stat sample log written on the DUT by cpusamp.sh (lines:
'<epoch> cpu user nice system idle iowait irq softirq steal guest guest_nice')
and the server-side iperf3 client JSON of the test.

Window: [timesecs + 3.5, timesecs + 61.5], timesecs from the JSON (whole
seconds). The measured part of a `-t 60 -O 2` test is start+2 .. start+62
with start in [timesecs, timesecs+1), so the window lies inside it, with
0.5 s of margin for the server/DUT clock offset (both NTP-synchronised).

Busy = every jiffy except idle and iowait, summed over all CPUs. Reported
as % of one CPU = busy / (total / ncpu) * 100, the normalisation of
SLM-OS's iperf3 remote_system (scheduler running ticks over all CPUs,
relative to one CPU's wall time).

usage: cpu_window.py <samples.log> <iperf3.json> <ncpu>
"""
import json
import sys

NAMES = ["user", "nice", "system", "idle", "iowait", "irq", "softirq", "steal"]


def main():
    log, js, ncpu = sys.argv[1], sys.argv[2], int(sys.argv[3])
    t = json.load(open(js))["start"]["timestamp"]["timesecs"]
    lo, hi = t + 3.5, t + 61.5
    rows = []
    for line in open(log):
        p = line.split()
        if len(p) < 10 or p[1] != "cpu":
            continue
        rows.append((float(p[0]), [int(x) for x in p[2:10]]))
    a = next(r for r in rows if r[0] >= lo)
    b = [r for r in rows if r[0] <= hi][-1]
    d = [y - x for x, y in zip(a[1], b[1])]
    total = sum(d)
    busy = total - d[3] - d[4]
    print("window_start_epoch %.3f" % a[0])
    print("window_end_epoch %.3f" % b[0])
    print("window_s %.3f" % (b[0] - a[0]))
    print("ncpu %d" % ncpu)
    for n, v in zip(NAMES, d):
        print("jiffies_%s %d" % (n, v))
    print("busy_pct_of_one_cpu %.2f" % (100.0 * busy / (total / ncpu)))
    print("busy_pct_of_all_cpus %.2f" % (100.0 * busy / total))


if __name__ == "__main__":
    main()
