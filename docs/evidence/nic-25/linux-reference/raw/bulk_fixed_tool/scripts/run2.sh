#!/bin/bash
# Second set of 5 to-DUT runs (same setup, still RJ45 only), plus DUT CPU freq state
set -u
R=${1:?raw dir}
ETH=192.168.4.93; SRV=root@192.168.4.136; P=/root/nic25-bfix
O=(-o BatchMode=yes -o ConnectTimeout=5)
d93() { ssh "${O[@]}" root@$ETH "$@"; }
srv() { ssh "${O[@]}" "$SRV" "$@"; }
log() { echo "[linux $(date -u +%T)] $*" >&2; }
d93 "for p in /sys/devices/system/cpu/cpufreq/policy*; do echo \$p \$(cat \$p/scaling_governor \$p/scaling_cur_freq \$p/scaling_min_freq \$p/scaling_max_freq); done; cat /etc/nvpmodel.conf >/dev/null 2>&1; nvpmodel -q 2>/dev/null" > "$R/dut_cpufreq.txt"
: > "$R/bulk_to_dut_runs_set2.jsonl"
for k in 1 2 3 4 5; do
  d93 "nohup python3 $P/bulk_xfer.py dut-serve >/dev/null 2>&1 &"
  sleep 2
  log "to-DUT set2 run $k"
  srv "python3 $P/bulk_xfer.py send $ETH $P/nic25_1g.bin" | tee -a "$R/bulk_to_dut_runs_set2.jsonl"
  sleep 3
done
d93 "ip -s -s link show enP8p1s0" > "$R/counters_after_set2.txt"
log done
