#!/bin/bash
# Same-boot A/B: old sender (SO_SNDBUF 4 MiB, sha 20b98a5f...) vs fixed sender, interleaved old,fixed x3
set -u
R=${1:?raw dir}
ETH=192.168.4.93; SRV=root@192.168.4.136; P=/root/nic25-bfix
O=(-o BatchMode=yes -o ConnectTimeout=5)
d93() { ssh "${O[@]}" root@$ETH "$@"; }
srv() { ssh "${O[@]}" "$SRV" "$@"; }
log() { echo "[linux $(date -u +%T)] $*" >&2; }
: > "$R/bulk_to_dut_ab_old_vs_fixed.txt"
for k in 1 2 3; do
  for tool in bulk_xfer_old.py bulk_xfer.py; do
    d93 "nohup python3 $P/bulk_xfer.py dut-serve >/dev/null 2>&1 &"
    sleep 2
    log "A/B run $k $tool"
    echo "$tool $(srv "python3 $P/$tool send $ETH $P/nic25_1g.bin")" | tee -a "$R/bulk_to_dut_ab_old_vs_fixed.txt"
    sleep 3
  done
done
log done
