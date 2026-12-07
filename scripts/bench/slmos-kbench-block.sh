#!/usr/bin/env bash
# slmos-kbench-block.sh - one boot's kernel micro-benchmarks (#1417 verbs) on
# SLM-OS over the TCP shell: bench context, ipc same, ipc cross, irq, shared,
# each 3 times (the analysis drops the first of each per boot), bracketed by
# kernel status and cpu (clock) readings.
# usage: slmos-kbench-block.sh <board-ip> <out-file>
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IP=$1; OUT=$2
CMDS=(--)
CMDS=("kernel status" "cpu")
for r in 1 2 3; do
  CMDS+=("bench context" "bench ipc same" "bench ipc cross" "bench irq" "bench shared")
done
CMDS+=("cpu")
python3 -I "$HERE/slmos_shell.py" "$IP" "$OUT" 300 "${CMDS[@]}"
