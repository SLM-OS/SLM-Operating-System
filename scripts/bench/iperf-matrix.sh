#!/bin/bash
# iperf-matrix.sh - D1 network figures (item N1), run ON test-pc against a
# board that already runs an iperf3 server (SLM-OS `iperf3 -s`, Linux
# `iperf3 -s -D`) on port 5201.
#
# usage: iperf-matrix.sh <dut-ip> <out-dir> [runs=6] [secs=20]
# Per run: iperf3 -c <dut> -t <secs> -O 2 -J, in four modes:
#   tcp-rx  (test-pc sends, DUT receives)      tcp-tx  (-R)
#   udp-rx  (-u -b 950M)                       udp-tx  (-u -b 950M -R)
# Before every run it records any other iperf3 process on test-pc (other
# sessions share this host); a run that overlapped one is marked in
# runs.tsv and must be discarded by the analysis. Run 1 per mode is the
# warm-up and is dropped by the analysis.
# Output: <mode>-<n>.json, runs.tsv (mode run start_utc foreign_iperf).
set -u
DUT=$1; OUT=$2; RUNS=${3:-6}; SECS=${4:-20}
mkdir -p "$OUT"
{
  echo "host: $(hostname) $(uname -r); $(iperf3 --version | head -1)"
  echo "link: $(ethtool enp3s0 2>/dev/null | grep -E 'Speed|Duplex' | tr -d '\t' | tr '\n' ' ')"
  echo "dut: $DUT; runs $RUNS; secs $SECS; omit 2; date $(date -u +%FT%TZ)"
} > "$OUT/env.txt"
printf 'mode\trun\tstart_utc\tforeign_iperf\n' > "$OUT/runs.tsv"
foreign() { pgrep -a iperf3 | grep -v "$$" | grep -v -- "-c $DUT " | tr '\n' ';'; }
for mode in tcp-rx tcp-tx udp-rx udp-tx; do
  case $mode in
    tcp-rx) a="";; tcp-tx) a="-R";;
    udp-rx) a="-u -b 950M";; udp-tx) a="-u -b 950M -R";;
  esac
  for n in $(seq 1 "$RUNS"); do
    f=$(foreign)
    printf '%s\t%s\t%s\t%s\n' "$mode" "$n" "$(date -u +%FT%TZ)" "${f:-none}" >> "$OUT/runs.tsv"
    timeout $((SECS + 30)) iperf3 -c "$DUT" -t "$SECS" -O 2 -J $a > "$OUT/$mode-$n.json" 2>&1
    sleep 2
  done
done
echo "done"
