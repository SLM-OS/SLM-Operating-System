#!/bin/bash
# Linux reference rerun of the 1 GiB bulk axis with the fixed bulk_xfer.py
set -u
R=${1:?raw dir}; mkdir -p "$R"
ETH=192.168.4.93; MAC=3c:6d:66:b5:49:08; SRV=root@192.168.4.136
UIF=enxa0cec80e9a21; NIC=enP8p1s0; P=/root/nic25-bfix
O=(-o BatchMode=yes -o ConnectTimeout=5)
d93() { ssh "${O[@]}" root@$ETH "$@"; }
srv() { ssh "${O[@]}" "$SRV" "$@"; }
log() { echo "[linux $(date -u +%T)] $*" >&2; }
log "RJ45 only"
d93 "nohup sh -c 'nmcli radio wifi off; nmcli device set $UIF managed no; ip link set $UIF down' >/dev/null 2>&1 &"
sleep 6
{ echo "### dut interfaces @$(date -u +%FT%TZ)"; d93 "nmcli -t device; ip -br addr"; } > "$R/setup.txt"
srv "ip neigh flush $ETH; ip neigh flush 192.168.4.5; ping -c 3 -W 1 $ETH >/dev/null; ping -c 1 -W 1 192.168.4.5 >/dev/null; ip neigh show $ETH; ip neigh show 192.168.4.5" > "$R/neigh.txt"
grep -q "^$ETH .*lladdr $MAC" "$R/neigh.txt" || { log "ARP not RJ45"; cat "$R/neigh.txt" >&2; exit 1; }
d93 "ethtool $NIC" > "$R/ethtool.txt"
d93 "ip -s -s link show $NIC" > "$R/counters_before.txt"
: > "$R/bulk_to_dut_runs.jsonl"
for k in 1 2 3 4 5; do
  d93 "nohup python3 $P/bulk_xfer.py dut-serve >/dev/null 2>&1 &"
  sleep 2
  log "to-DUT run $k"
  srv "python3 $P/bulk_xfer.py send $ETH $P/nic25_1g.bin" | tee -a "$R/bulk_to_dut_runs.jsonl"
  sleep 3
done
: > "$R/bulk_from_dut_runs.jsonl"
for k in 1 2 3; do
  log "from-DUT run $k"
  srv "python3 $P/bulk_xfer.py recv 300" >> "$R/bulk_from_dut_runs.jsonl" &
  sleep 3
  d93 "python3 $P/bulk_xfer.py dut-send ${SRV#*@}"
  wait
  tail -1 "$R/bulk_from_dut_runs.jsonl"
  sleep 3
done
d93 "ip -s -s link show $NIC" > "$R/counters_after.txt"
log done
