#!/usr/bin/env python3
"""Summarise the #25 final integration bench (3 runs per OS).

Reads final/{linux,slmos}/run{1,2,3}/ (bundle.json from make_bundle.py and
raw/ files) and prints a markdown summary: per axis median and range over
the runs for each OS, counter deltas (before/after), whole-system CPU
(% of one CPU) per iperf3 test, server-side CPU from the iperf3 JSON, DHCP
on the wire, and the floor checks.

Counter parsing is format-generic: `ip -s -s link` header/value row pairs,
`name: N` (ethtool -S layout) and `name N` pairs (rtl stats lines).

usage: final_summary.py <final-dir> [runs]
"""
import json
import os
import re
import statistics
import sys

ERR = re.compile(r"err|drop|miss|crc|abort|underrun|fifo|overrun|timeout|stall|fail|collsn|carrier|"
                 r"length|frame|align|heartbt|window|transns|desc_unavail|no_carrier|reset")


def parse_counters(path):
    """Return {name: int} from a counters snapshot (Linux or SLM-OS)."""
    out = {}
    lines = open(path).read().splitlines()
    i = 0
    section = ""
    while i < len(lines):
        s = lines[i].strip()
        m = re.match(r"^(RX|TX)( errors)?:\s+(.*)$", s)
        if m and i + 1 < len(lines):
            heads = m.group(3).split()
            vals = lines[i + 1].split()
            pre = (m.group(1) + ("_err" if m.group(2) else "")).lower()
            for h, v in zip(heads, vals):
                if v.isdigit():
                    out["link.%s.%s" % (pre, h)] = int(v)
            i += 2
            continue
        m = re.match(r"^([A-Za-z_][\w]*):\s+(\d+)$", s)
        if m:
            out["stat." + m.group(1)] = int(m.group(2))
            i += 1
            continue
        toks = s.split()
        if len(toks) >= 2 and len(toks) % 2 == 0 and all(re.match(r"^[a-z_]\w*$", toks[k]) and
                                                          toks[k + 1].isdigit()
                                                          for k in range(0, len(toks), 2)):
            for k in range(0, len(toks), 2):
                out["drv." + toks[k]] = int(toks[k + 1])
        i += 1
    return out


def med_range(xs):
    xs = [x for x in xs if isinstance(x, (int, float))]
    if not xs:
        return "n/a"
    return "%s [%s .. %s]" % (fmt(statistics.median(xs)), fmt(min(xs)), fmt(max(xs)))


def fmt(x):
    if isinstance(x, float):
        return ("%.3f" % x).rstrip("0").rstrip(".") if abs(x) < 10 else "%.1f" % x
    return str(x)


def load_run(d):
    r = {"dir": d}
    raw = os.path.join(d, "raw")
    b = json.load(open(os.path.join(d, "bundle.json")))
    r["b"] = b
    r["cpu"] = {}
    r["srv"] = {}
    for t in ("tcp_dut_rx", "tcp_dut_tx", "udp_dut_rx", "udp_dut_tx"):
        p = os.path.join(raw, "cpu_%s.txt" % t)
        if os.path.exists(p):
            m = re.search(r"^busy_pct_of_one_cpu ([\d.]+)", open(p).read(), re.M)
            r["cpu"][t] = float(m.group(1)) if m else None
        j = json.load(open(os.path.join(raw, "iperf3_%s.json" % t)))
        c = j["end"].get("cpu_utilization_percent", {})
        r["srv"][t] = (c.get("host_total"), c.get("host_user"), c.get("host_system"))
    # from-DUT sha check: the server's hash of what came back against the
    # source file's hash (SRC_SHA256), which the to-DUT reply also carries
    src = os.environ.get("SRC_SHA256")
    fb = json.load(open(os.path.join(raw, "bulk_from_dut.json")))
    if src and "bulk_from_dut_1GiB" in b and b["bulk_from_dut_1GiB"].get("value") is not None:
        b["bulk_from_dut_1GiB"]["sha_match"] = fb.get("sha256") == src
    p = os.path.join(raw, "dhcp_10_wire.jsonl")
    if os.path.exists(p):
        rows = [json.loads(x) for x in open(p) if x.strip().startswith("{")]
        r["dhcp"] = [x.get("dhcp_s") for x in rows]
    else:
        r["dhcp"] = []
    a = parse_counters(os.path.join(raw, "counters_before.txt"))
    z = parse_counters(os.path.join(raw, "counters_after.txt"))
    r["delta"] = {k: z[k] - a.get(k, 0) for k in z}
    return r


def main():
    root = sys.argv[1]
    runs = int(sys.argv[2]) if len(sys.argv) > 2 else 3
    data = {}
    for os_ in ("slmos", "linux"):
        data[os_] = [load_run(os.path.join(root, os_, "run%d" % k)) for k in range(1, runs + 1)
                     if os.path.exists(os.path.join(root, os_, "run%d" % k, "bundle.json"))]

    def col(os_, f):
        return [f(r) for r in data[os_]]

    def bv(key, field="value"):
        return lambda r: r["b"].get(key, {}).get(field)

    print("| Axis | SLM-OS median [min .. max] | Linux median [min .. max] |")
    print("|---|---|---|")
    rows = [
        ("iperf3 TCP DUT-RX, Mbit/s", bv("iperf3_tcp_dut_rx")),
        ("iperf3 TCP DUT-TX, Mbit/s", bv("iperf3_tcp_dut_tx")),
        ("TCP DUT-RX retransmits", bv("iperf3_tcp_dut_rx", "retransmits")),
        ("TCP DUT-TX retransmits", bv("iperf3_tcp_dut_tx", "retransmits")),
        ("iperf3 UDP DUT-RX, Mbit/s", bv("iperf3_udp_dut_rx")),
        ("iperf3 UDP DUT-TX, Mbit/s", bv("iperf3_udp_dut_tx")),
        ("UDP DUT-RX loss, %", bv("iperf3_udp_dut_rx", "lost_percent")),
        ("UDP DUT-TX loss, %", bv("iperf3_udp_dut_tx", "lost_percent")),
        ("UDP DUT-RX omitted-interval lost datagrams", bv("iperf3_udp_dut_rx", "omitted_interval_lost_packets")),
        ("UDP DUT-TX omitted-interval lost datagrams", bv("iperf3_udp_dut_tx", "omitted_interval_lost_packets")),
        ("UDP DUT-RX jitter, ms", bv("iperf3_udp_dut_rx", "jitter_ms")),
        ("UDP DUT-TX jitter, ms", bv("iperf3_udp_dut_tx", "jitter_ms")),
        ("ping loss (1000 at 20/s), %", bv("ping_loss")),
        ("ping RTT p50, ms", bv("ping_rtt_p50")),
        ("ping RTT p99, ms", bv("ping_rtt_p99")),
        ("ping RTT max, ms", bv("ping_rtt_max")),
        ("1 GiB to DUT, s", bv("bulk_to_dut_1GiB")),
        ("1 GiB from DUT, s", bv("bulk_from_dut_1GiB")),
        ("1 GiB to DUT, Mbit/s", bv("bulk_to_dut_1GiB", "mbit_s")),
        ("1 GiB from DUT, Mbit/s", bv("bulk_from_dut_1GiB", "mbit_s")),
        ("DHCP on the wire, median of 10, s", lambda r: statistics.median([x for x in r["dhcp"] if x is not None])
         if r["dhcp"] else None),
        ("DHCP on the wire, max of 10, s", lambda r: max([x for x in r["dhcp"] if x is not None])
         if r["dhcp"] else None),
    ]
    for t in ("tcp_dut_rx", "tcp_dut_tx", "udp_dut_rx", "udp_dut_tx"):
        rows.append(("DUT whole-system CPU during %s, %% of one CPU" % t,
                     (lambda t: lambda r: r["cpu"].get(t))(t)))
    for t in ("tcp_dut_rx", "tcp_dut_tx", "udp_dut_rx", "udp_dut_tx"):
        rows.append(("server (test-pc) iperf3 host_system during %s, %%" % t,
                     (lambda t: lambda r: r["srv"][t][2])(t)))
    for name, f in rows:
        print("| %s | %s | %s |" % (name, med_range(col("slmos", f)), med_range(col("linux", f))))

    print()
    print("Per-run values:")
    print()
    for name, f in rows:
        print("- %s: SLM-OS %s; Linux %s" % (name, [fmt(x) if x is not None else None for x in col("slmos", f)],
                                            [fmt(x) if x is not None else None for x in col("linux", f)]))

    print()
    print("1 GiB sha match per run: SLM-OS to %s from %s; Linux to %s from %s" % (
        col("slmos", bv("bulk_to_dut_1GiB", "sha_match")), col("slmos", bv("bulk_from_dut_1GiB", "sha_match")),
        col("linux", bv("bulk_to_dut_1GiB", "sha_match")), col("linux", bv("bulk_from_dut_1GiB", "sha_match"))))
    print()
    print("Counter deltas (after - before), error-type counters that moved:")
    print()
    for os_ in ("slmos", "linux"):
        for k, r in enumerate(data[os_], 1):
            moved = {n: v for n, v in sorted(r["delta"].items()) if ERR.search(n) and v}
            pk = {n: r["delta"].get(n) for n in ("stat.rx_packets", "stat.tx_packets")}
            print("- %s run%d: packets %s; moved error-type counters: %s" % (os_, k, pk, moved or "none"))


if __name__ == "__main__":
    main()
