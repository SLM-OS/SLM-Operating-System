#!/bin/bash
# Network benchmark for the #25 bundles, OS-neutral: everything is driven
# from the lab server (test-pc) against the DUT's RJ45 address, so the same
# commands measure Linux and SLM-OS. Runs on the dev host; needs passwordless
# ssh to the server.
#
# Usage: net_bench.sh <dut_ip> <out_raw_dir> <stage...>
# Stages: ping | iperf | bulk | bulk_back
#   ping  : 1000 echo requests at 20/s from the server, per-reply RTTs kept
#   iperf : iperf3 TCP and UDP, both directions, 60 s each; DUT runs the
#           iperf3 server on 5201 (Linux: iperf3 -s; SLM-OS: its iperf3 server)
#   bulk  : 1 GiB random file server->DUT (port 5002, DUT stores it in RAM and
#           reports sha256) and DUT->server (port 5003), wall time on server.
#           The DUT side must already be listening/ready (see bulk_dut_* hooks).
set -u
DUT=$1; OUT=$2; shift 2
SRV=${SRV:-root@192.168.4.136}
mkdir -p "$OUT"
for stage in "$@"; do
case $stage in
ping)
  ssh "$SRV" "ping -c 1000 -i 0.05 -W 1 $DUT" > "$OUT/ping_1000.txt"
  ;;
iperf)
  # REPEAT=N (default 1): run N passes; pass 1 keeps the canonical file
  # names, later passes are saved as iperf3_<name>.runK.json
  for k in $(seq 1 "${REPEAT:-1}"); do
    for t in "tcp_dut_rx:" "tcp_dut_tx:-R" "udp_dut_rx:-u -b 950M" "udp_dut_tx:-u -b 950M -R"; do
      name=${t%%:*}; opts=${t#*:}
      f="$OUT/iperf3_$name.json"; [ "$k" -gt 1 ] && f="$OUT/iperf3_$name.run$k.json"
      ssh "$SRV" "iperf3 -c $DUT -t 60 -O 2 -J $opts" > "$f"
      sleep 3
    done
  done
  ;;
bulk)
  # needs: DUT side listening on 5002 (Linux: bulk_xfer.py dut-serve)
  scp -q "$(dirname "$0")/bulk_xfer.py" "$SRV":/tmp/
  ssh "$SRV" '[ -s /tmp/nic25_1g.bin ] || head -c 1073741824 /dev/urandom > /tmp/nic25_1g.bin'
  ssh "$SRV" "python3 /tmp/bulk_xfer.py send $DUT /tmp/nic25_1g.bin" > "$OUT/bulk_to_dut.json"
  ;;
bulk_back)
  # server listens on 5003; caller then triggers the DUT to send
  ssh "$SRV" "python3 /tmp/bulk_xfer.py recv 300" > "$OUT/bulk_from_dut.json"
  ;;
*) echo "unknown stage $stage" >&2; exit 2;;
esac
done
