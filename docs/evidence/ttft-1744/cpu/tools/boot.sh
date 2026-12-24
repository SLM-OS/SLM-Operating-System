#!/bin/bash
# usage: boot.sh <ip> <sha9> <outdir>     the shell half of one cold boot (#1744)
# CHECKS=1 adds slm outcheck on both models and the inject-hang prompts.
set -u
W=$(cd "$(dirname "$0")/../../../../.." && pwd)
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts; O=$3
[ -e "$O/start.txt" ] && { echo "$O was already measured"; exit 2; }
mkdir -p "$O"
for _ in $(seq 1 30); do nc -z -w2 "$1" 2323 && break; sleep 2; done; sleep 2
$SH "$O/start.txt" 60 "kernel status" "clocks fixed" "@sleep:1" "clocks"
grep -q "sha $2)" "$O/start.txt" || { echo "NOT IMAGE $2: stop"; exit 1; }
grep -q 'mode *fixed, 0 clock changes' "$O/start.txt" || { echo "CLOCKS NOT FIXED: stop"; exit 1; }
L="slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on"
for m in qwen llama; do
  [ $m = qwen ] && g=qwen2.5-1.5b-instruct-q4_k_m.gguf d=$P || { g=llama-3.2-1b-instruct-q4_k_m.gguf d=$P/llama32; }
  $SH "$O/$m-load.txt" 120 "slm load /boot/models/$g"
  $SH "$O/$m-bench.txt" 120 "$L" \
     "@prompt:$d/p1.txt:256" "slm reset 0" "@prompt:$d/p1.txt:256" "slm stats 0 --gpu" "slm reset 0" \
     "@prompt:$d/L512.txt:256" "slm reset 0" "@prompt:$d/L512.txt:256" "slm stats 0 --gpu" "slm reset 0" \
     "@prompt:$d/L2048.txt:256" "slm reset 0" "@prompt:$d/L2048.txt:256" "slm stats 0 --gpu" "slm close 0"
  if [ -n "${CHECKS:-}" ]; then
    $SH "$O/$m-outcheck.txt" 300 "slm outcheck 0"
    $SH "$O/$m-hang.txt" 120 "slm gpu inject hang" "$L" "@prompt:$d/L512.txt:256" "slm stats 0 --gpu" \
       "slm reset 0" "@prompt:$d/L512.txt:256" "slm stats 0 --gpu" "slm close 0"
  fi
  $SH "$O/$m-unload.txt" 600 "slm unload 0"
done
$SH "$O/end.txt" 60 "clocks" "thermal"
grep -h 'ttft=\|\[ttft\]\|0 clock changes' "$O"/*-bench.txt "$O/end.txt"
