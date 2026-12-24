#!/bin/bash
# usage: pi5_boot.sh <ip> <outdir>   one cold boot on the Pi 5 (METHOD-pi5.md), at slmos>
# Uploads the model into RAM (the card isn't touched), then runs the 64-token prompt.
set -eu -o pipefail
T=$(cd "$(dirname "$0")" && pwd); W=$(cd "$T/../../../../.." && pwd); O=$2; mkdir -p "$O"
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts/p1.txt
python3 -B "$T/pi5_upload.py" "$1" | tee "$O/upload.txt"
$SH "$O/start.txt" 30 "kernel status" "cpu" "thermal" "mboxclk 3"
$SH "$O/bench.txt" 120 "slm launch 0 --ctx 2048 --sampler greedy --seed 1 --gpu cpu" \
   "slm reset 0" "@prompt:$P:128" "slm reset 0" "@prompt:$P:128" "slm reset 0" "@prompt:$P:128" "slm stats 0"
$SH "$O/end.txt" 30 "cpu" "thermal" "mboxclk 3"
grep 'slm\] ttft' "$O/bench.txt"
