#!/usr/bin/env bash
# linux_cycle.sh <ip> <cycle> <first-stack> <second-stack> <next: slmos|linux>
# Start after SD Linux's login prompt. Checks BootNext/BootOrder, waits out the
# 90 s settle, runs the 25W and MAXN_SUPER windows, then shuts down for the next boot.
set -e
IP=$1; C=$2; A=$3; B=$4; NEXT=$5; H=$(dirname "$0"); R=$H/../raw
t0=$(date +%s); sleep 25
{ date -u +"%FT%TZ after SLM-OS boot, back in SD Linux (cycle $C)"
  ssh -o BatchMode=yes "root@$IP" 'efibootmgr | grep -E "^Boot(Current|Next|Order)|SLM-OS" | sed "s/\t.*//"'
} 2>&1 | tee -a "$R/cold-boots.log" | tee /tmp/d1p-check.$$
! grep -q '^BootNext' /tmp/d1p-check.$$ || { echo "STOP: BootNext still set"; exit 1; }
grep -q '^BootOrder: 0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C$' /tmp/d1p-check.$$ || { echo "STOP: BootOrder changed"; exit 1; }
rm /tmp/d1p-check.$$
sleep $((t0 + 70 - $(date +%s)))
python3 "$H/power_run.py" jlinux "$IP" "$R" "$C" 25w:idle 25w:$A 25w:$B maxn:idle maxn:$A maxn:$B
bash "$H/cold_bootnext.sh" "$IP" "$NEXT" 2>&1 | tee -a "$R/cold-boots.log"
