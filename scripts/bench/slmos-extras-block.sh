#!/usr/bin/env bash
# slmos-extras-block.sh - D1 rows the main blocks do not cover, on a Jetson
# booted UEFI-direct (run after slmos-jetson-boot.sh, which leaves Qwen loaded
# as handle 0):
#   Q6c  slm gpu opcheck 0 (per-op max error, GPU program vs CPU reference)
#   Q9   peak memory at --ctx 512 (the main block measures --ctx 4096)
#   K8   bench matmul 100, bench conv, bench quant, bench gpu
#   R3   nvgpu cold check (sched/eviction GPU pipelines vs the CPU reference)
#   B/N  bench smp (cross-CPU dispatch sanity)
# Ping RTT (N6) is measured from the host: ping -c 100 -i 0.2 <board-ip>.
#
# usage: slmos-extras-block.sh <board-ip> <out-file>
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IP=$1; OUT=$2
P="$HERE/prompts"
exec python3 -I "$HERE/slmos_shell.py" "$IP" "$OUT" 600 \
  "slm close 0" "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on" \
  "slm gpu opcheck 0" \
  "slm close 0" "slm launch 0 --ctx 512 --sampler greedy --seed 1 --gpu on" \
  "slm reset 0" "@prompt:$P/p1.txt:256" "slm stats 0 --verbose" "slm close 0" \
  "bench matmul 100" "bench conv" "bench quant" "bench gpu" "bench smp" \
  "nvgpu cold check" "cpu" "clocks" "thermal"
