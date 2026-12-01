#!/bin/bash
# final_slmos_run.sh - one SLM-OS bench run of the #25 final integration
# session (jetson-nano-2 booted UEFI-direct). Driven from the dev host over
# the RJ45 TCP shell (port 2323, c2_tsh.py, one session per step because
# each session close leaks a pbuf until #1107 is fixed).
#
# Usage: final_slmos_run.sh <run-dir>     e.g. .../final/slmos/run1
#
# 1. RJ45 only: `ifconfig usb0 down`; server ARP for the DUT address must
#    resolve to the RJ45 MAC, else abort.
# 2. Counters before: rtl counters + rtl stats (raw/counters_before.txt).
# 3. DUT side: iperf3 -s, bulk listen 1024.
# 4. net_bench.sh ping iperf bulk, then bulk_back with `bulk send`.
# 5. Counters after (raw/counters_after.txt, also ip_link_after_bench.txt),
#    rtl ethtool (raw/ethtool.txt), CPU per iperf3 test from the JSON's
#    remote_system (raw/cpu_<test>.txt).
# DHCP x10 (`net dhcpbench eth0 10`) and `ifconfig usb0 up` follow on the
# serial console (labctl), outside this script.
set -u
T=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?usage: $0 <run-dir>}
R="$OUT/raw"
mkdir -p "$R"
ETH=192.168.4.93; USB=192.168.4.5; MAC=3c:6d:66:b5:49:08
SRV=${SRV:-root@192.168.4.136}
O=(-o BatchMode=yes -o ConnectTimeout=5)
srv() { ssh "${O[@]}" "$SRV" "$@"; }
log() { echo "[slmos $(date -u +%T)] $*" >&2; }
# Run shell commands over one TCP session; with -c, print only the command
# output (no '###' markers, command echo or prompt lines).
dsh() { python3 -I "$T/c2_tsh.py" $ETH "$@"; }
dshc() {
    dsh "$@" | python3 -I -c '
import sys
skip_echo = False
for line in sys.stdin:
    s = line.rstrip("\n")
    if s.startswith("### "):
        skip_echo = True
        continue
    if skip_echo:
        skip_echo = False
        continue
    if s.strip() in ("slmos>", "") or s.startswith("slmos> "):
        continue
    print(s)
'
}

log "RJ45 only"
dsh "ifconfig usb0 down" "net status" > "$OUT/setup.txt"
sleep 2
srv "ip neigh flush $ETH; ip neigh flush $USB; ping -c 3 -W 1 $ETH >/dev/null; ping -c 1 -W 1 $USB >/dev/null; ip neigh show $ETH; ip neigh show $USB" > "$R/neigh.txt"
if ! grep -q "^$ETH .*lladdr $MAC" "$R/neigh.txt"; then
    log "server ARP for $ETH is not the RJ45 MAC:"; cat "$R/neigh.txt" >&2; exit 1
fi

log "counters before"
dshc "rtl counters" "rtl stats" > "$R/counters_before.txt"
dshc "rtl ethtool" > "$R/ethtool.txt"

log "DUT servers"
dsh "iperf3 -s" "bulk listen 1024" >> "$OUT/setup.txt"
sleep 1

log "net_bench ping iperf bulk"
"$T/net_bench.sh" $ETH "$R" ping iperf bulk
log "bulk_back"
"$T/net_bench.sh" $ETH "$R" bulk_back &
sleep 3
dsh "bulk send ${SRV#*@}" >> "$OUT/setup.txt"
wait
dsh "bulk status" "iperf3d status" "bulk free" >> "$OUT/setup.txt"

log "counters after"
dshc "rtl counters" "rtl stats" > "$R/counters_after.txt"
cp "$R/counters_after.txt" "$R/ip_link_after_bench.txt"
for t in tcp_dut_rx tcp_dut_tx udp_dut_rx udp_dut_tx; do
    python3 -I - "$R/iperf3_$t.json" > "$R/cpu_$t.txt" <<'PY'
import json, sys
c = json.load(open(sys.argv[1]))["end"]["cpu_utilization_percent"]
print("source iperf3 remote_system (scheduler running ticks over all CPUs / one CPU's wall ticks)")
print("busy_pct_of_one_cpu %.2f" % c["remote_system"])
print("remote_total %.2f" % c["remote_total"])
print("remote_user %.2f" % c["remote_user"])
PY
done
log "done"
