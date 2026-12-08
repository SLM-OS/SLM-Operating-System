#!/bin/bash
# linux-kbench.sh - run linux-kbench.c (the Linux counterparts of SLM-OS bench
# context / ipc same / ipc cross / shared) on a board's Linux, 6 runs each
# (the analysis drops run 1), with the CPU clock state recorded.
# Run ON THE BOARD as root from a directory holding linux-kbench.c.
# usage: linux-kbench.sh <out-file>
set -u
OUT=$1
HERE="$(cd "$(dirname "$0")" && pwd)"
gcc -O2 -pthread -o "$HERE/linux-kbench" "$HERE/linux-kbench.c" || exit 1
{
  echo "### $(date -u +%Y-%m-%dT%H:%M:%SZ) $(hostname) $(uname -r)"
  cat /proc/device-tree/model 2>/dev/null | tr -d '\0'; echo
  command -v nvpmodel >/dev/null && nvpmodel -q 2>&1 | head -1
  for c in /sys/devices/system/cpu/cpu[0-9]*; do
    echo "$(basename $c) gov $(cat $c/cpufreq/scaling_governor 2>/dev/null) kHz $(cat $c/cpufreq/scaling_cur_freq 2>/dev/null)"; done
  echo "gcc: $(gcc --version | head -1)"
  for r in 1 2 3 4 5 6; do
    echo "--- run $r"
    "$HERE/linux-kbench" yield 1 1000
    "$HERE/linux-kbench" pipe 1 1 100
    "$HERE/linux-kbench" pipe 1 2 100
    "$HERE/linux-kbench" shared 4096 1000
  done
  for c in /sys/devices/system/cpu/cpu[0-9]*; do
    echo "end $(basename $c) kHz $(cat $c/cpufreq/scaling_cur_freq 2>/dev/null)"; done
} >> "$OUT" 2>&1
cat "$OUT"
