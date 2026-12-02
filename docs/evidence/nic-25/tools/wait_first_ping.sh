#!/bin/bash
# OS-neutral boot axis for #25: seconds from "power on" (the moment this script
# starts, run right after labctl power_cycle/power_on returns) to the first
# ICMP echo reply from the DUT's RJ45 address. Polls every 100 ms.
# Usage: wait_first_ping.sh <ip> [timeout_s]
ip=$1; to=${2:-240}
t0=$(date +%s.%N)
while :; do
  if ping -c1 -W1 -q "$ip" >/dev/null 2>&1; then
    printf '%.2f\n' "$(echo "$(date +%s.%N) - $t0" | bc)"; exit 0
  fi
  if (( $(echo "$(date +%s.%N) - $t0 > $to" | bc) )); then echo timeout; exit 1; fi
  sleep 0.1
done
