#!/bin/bash
# slmos_cold_boot.sh - one timed SLM-OS cold boot for the #25 final run.
# Run right after labctl power_cycle returns (same convention as the Linux
# reference's cold_boots.jsonl): wait_first_ping.sh on the RJ45 address
# gives poweron_to_ping_s; then the TCP shell gives the kernel-side times
# (boot clock minus kernel_entry, as in the Linux keys which count from
# kernel start): C8 L0 (`c8 status` timeline), eth0 link up (`net linklog`),
# DHCP bound (`net status`), link speed (`rtl status`).
#
# Usage: slmos_cold_boot.sh <boot#> <log-dir> >> cold_boots.jsonl
set -u
T=$(cd "$(dirname "$0")" && pwd)
N=$1; L=$2; ETH=192.168.4.93
mkdir -p "$L"
P=$("$T/wait_first_ping.sh" $ETH 240)
sleep 2
python3 -I "$T/c2_tsh.py" $ETH "c8 status" "net linklog 8 eth0" "net status" "rtl status" > "$L/boot$N.txt" 2>&1
python3 -I - "$N" "$P" "$L/boot$N.txt" <<'PY'
import json, re, sys
n, p, f = int(sys.argv[1]), sys.argv[2], sys.argv[3]
t = open(f).read()
ke = float(re.search(r"kernel_entry=([\d.]+)", t).group(1))
l0 = float(re.search(r"timeline s:.*?\bl0=([\d.]+)", t).group(1))
eth = float(re.search(r"\[\s*([\d.]+)\] eth0: link up", t).group(1))
m = re.search(r"Interface: eth0.*?DHCP bound at: ([\d.]+) s", t, re.S)
dh = float(m.group(1))
sp = re.search(r"link:\s+up (\d+) Mb/s", t)
print(json.dumps({"boot": n, "poweron_to_ping_s": float(p) if re.match(r"^[\d.]+$", p) else p,
                  "kernel": {"pcie_c8_link_up_s": round(l0 - ke, 6), "eth_link_up_s": round(eth - ke, 6),
                             "dhcp_bound_s": round(dh - ke, 6),
                             "speed": (sp.group(1) + "Mb/s") if sp else None}}))
PY
