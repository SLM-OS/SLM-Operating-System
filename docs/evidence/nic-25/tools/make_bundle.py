#!/usr/bin/env python3
"""Build bundle.json for a #25 evidence directory from its raw/ files.

Usage: make_bundle.py <bundle_dir>
Same code for the Linux reference and SLM-OS bundles: every axis is computed
from OS-neutral raw files (server-side ping/iperf3/bulk output, boot timing
jsonl, register dumps). Missing inputs give {"value": null, "status": "missing"}.
"""
import json
import os
import re
import statistics
import sys


def pct(xs, p):
    xs = sorted(xs)
    if not xs:
        return None
    k = (len(xs) - 1) * p / 100.0
    lo, hi = int(k), min(int(k) + 1, len(xs) - 1)
    return round(xs[lo] + (xs[hi] - xs[lo]) * (k - lo), 3)


def axis(value, unit, samples=None, **extra):
    d = {"value": value, "unit": unit}
    if samples is not None:
        d["samples"] = samples
    d.update(extra)
    return d


MISSING = {"value": None, "status": "missing"}


def load_jsonl(p):
    with open(p) as f:
        return [json.loads(line) for line in f if line.strip().startswith("{")]


def main():
    root = sys.argv[1]
    raw = os.path.join(root, "raw")
    R = lambda n: os.path.join(raw, n)
    b = {}

    # ping
    if os.path.exists(R("ping_1000.txt")):
        txt = open(R("ping_1000.txt")).read()
        rtts = [float(x) for x in re.findall(r"time=([\d.]+) ms", txt)]
        m = re.search(r"(\d+) packets transmitted, (\d+) received", txt)
        sent, recv = int(m.group(1)), int(m.group(2))
        b["ping_loss"] = axis(round(100.0 * (sent - recv) / sent, 3), "%", sent=sent, received=recv)
        b["ping_rtt_p50"] = axis(pct(rtts, 50), "ms")
        b["ping_rtt_p99"] = axis(pct(rtts, 99), "ms")
        b["ping_rtt_max"] = axis(max(rtts) if rtts else None, "ms")
        b["ping_rtt_samples"] = axis(len(rtts), "count", rtts)
    else:
        for k in ("ping_loss", "ping_rtt_p50", "ping_rtt_p99", "ping_rtt_max"):
            b[k] = MISSING

    # iperf3
    for name in ("tcp_dut_rx", "tcp_dut_tx", "udp_dut_rx", "udp_dut_tx"):
        p = R("iperf3_%s.json" % name)
        if not os.path.exists(p):
            b["iperf3_" + name] = MISSING
            continue
        d = json.load(open(p))
        if d.get("error"):
            b["iperf3_" + name] = axis(None, "Mbit/s", error=d["error"])
            continue
        e = d["end"]
        ivs = d.get("intervals", [])
        # keep only full 1 s measured intervals; malformed ones (seconds != ~1)
        # and omitted (warm-up) ones are excluded from the samples
        per_s = [round(iv["sum"]["bits_per_second"] / 1e6, 1) for iv in ivs
                 if not iv["sum"].get("omitted") and abs(iv["sum"].get("seconds", 1) - 1) < 0.1]
        malformed = sum(1 for iv in ivs if not iv["sum"].get("omitted")
                        and abs(iv["sum"].get("seconds", 1) - 1) >= 0.1)
        omit_lost = sum(iv["sum"].get("lost_packets", 0) for iv in ivs if iv["sum"].get("omitted"))
        start = d.get("start", {})
        mss = start.get("tcp_mss_default") or start.get("test_start", {}).get("tcp_mss")
        if name.startswith("tcp"):
            s = e["sum_received"]
            b["iperf3_" + name] = axis(round(s["bits_per_second"] / 1e6, 1), "Mbit/s", per_s,
                                       retransmits=e.get("sum_sent", {}).get("retransmits"),
                                       tcp_mss=mss, malformed_intervals=malformed)
        else:
            s = e["sum"]
            b["iperf3_" + name] = axis(round(s["bits_per_second"] / 1e6, 1), "Mbit/s", per_s,
                                       lost_percent=s.get("lost_percent"),
                                       jitter_ms=s.get("jitter_ms"),
                                       omitted_interval_lost_packets=omit_lost,
                                       malformed_intervals=malformed)

    # bulk
    for name in ("bulk_to_dut", "bulk_from_dut"):
        p = R(name + ".json")
        if os.path.exists(p):
            d = json.load(open(p))
            extra = {"bytes": d["bytes"], "mbit_s": d["mbit_s"]}
            if "sha_match" in d:
                extra["sha_match"] = d["sha_match"]
            b[name + "_1GiB"] = axis(d["seconds"], "s", **extra)
        else:
            b[name + "_1GiB"] = MISSING

    # DHCP
    if os.path.exists(R("dhcp_10.jsonl")):
        xs = [r["dhcp_s"] for r in load_jsonl(R("dhcp_10.jsonl"))]
        b["dhcp_lease_s"] = axis(round(statistics.median(xs), 3), "s (median)", [round(x, 3) for x in xs],
                                 p90=pct(xs, 90), max=round(max(xs), 3))
    else:
        b["dhcp_lease_s"] = MISSING

    # cold boots (OS-neutral axis: power-on to first ping on the RJ45 address)
    if os.path.exists(R("cold_boots.jsonl")):
        rows = load_jsonl(R("cold_boots.jsonl"))
        xs = [r["poweron_to_ping_s"] for r in rows if isinstance(r.get("poweron_to_ping_s"), (int, float))]
        b["cold_boot_link_ok"] = axis("%d/%d" % (len(xs), len(rows)), "boots")
        b["cold_boot_poweron_to_ping_s"] = axis(round(statistics.median(xs), 2) if xs else None,
                                                "s (median)", xs, min=min(xs, default=None),
                                                max=max(xs, default=None))
    else:
        b["cold_boot_link_ok"] = MISSING
        b["cold_boot_poweron_to_ping_s"] = MISSING

    # link flap
    if os.path.exists(R("link_flap.jsonl")):
        rows = load_jsonl(R("link_flap.jsonl"))
        rec = [r.get("replug_to_ping_s") for r in rows]
        ok = [x for x in rec if isinstance(x, (int, float))]
        b["link_flap_recovered"] = axis("%d/%d" % (len(ok), len(rows)), "flaps")
        b["link_flap_replug_to_ping_s"] = axis(round(statistics.median(ok), 2) if ok else None,
                                               "s (median)", rec)
    else:
        b["link_flap_recovered"] = MISSING
        b["link_flap_replug_to_ping_s"] = MISSING

    # link parameters from ethtool-format text
    if os.path.exists(R("ethtool.txt")):
        t = open(R("ethtool.txt")).read()
        g = lambda k: (re.search(r"^\s*%s:\s*(.+)$" % k, t, re.M) or [None, None])[1]
        b["link_speed"] = axis(g("Speed"), "")
        b["link_duplex"] = axis(g("Duplex"), "")
        b["link_autoneg"] = axis(g("Auto-negotiation"), "")
    # error counters after bench
    if os.path.exists(R("ip_link_after_bench.txt")):
        t = open(R("ip_link_after_bench.txt")).read()
        errs = {k: int(v) for k, v in re.findall(r"^\s*(\w*(?:err\w*|missed|underrun|drop\w*)):\s*(\d+)\s*$",
                                                  t, re.M)}
        b["nic_error_counters_after_bench"] = axis(sum(errs.values()), "count", errs)

    json.dump(b, open(os.path.join(root, "bundle.json"), "w"), indent=1, sort_keys=True)
    for k in sorted(b):
        v = b[k]
        print("%-32s %s %s" % (k, v.get("value"), v.get("unit", "")))


if __name__ == "__main__":
    main()
