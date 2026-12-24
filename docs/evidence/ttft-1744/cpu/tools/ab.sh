#!/bin/bash
# usage: ab.sh <ip> <sha9> <outdir>   6 runs of each prompt on each model on one cold
# boot, to compare the decode of two images. FALLBACK=1 first makes each model's
# session fall back to the CPU; capture the serial console meanwhile.
set -u
W=$(cd "$(dirname "$0")/../../../../.." && pwd)
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts; O=$3
[ -e "$O/start.txt" ] && { echo "$O was already measured"; exit 2; }
mkdir -p "$O"
for _ in $(seq 1 30); do nc -z -w2 "$1" 2323 && break; sleep 2; done; sleep 2
$SH "$O/start.txt" 60 "kernel status" "clocks fixed" "@sleep:1" "clocks"
grep -q "sha $2)" "$O/start.txt" || { echo "NOT IMAGE $2: stop"; exit 1; }
grep -q 'mode *fixed, 0 clock changes' "$O/start.txt" || { echo "CLOCKS NOT FIXED: stop"; exit 1; }
for m in qwen llama; do
  [ $m = qwen ] && g=qwen2.5-1.5b-instruct-q4_k_m.gguf d=$P || { g=llama-3.2-1b-instruct-q4_k_m.gguf d=$P/llama32; }
  $SH "$O/$m-load.txt" 120 "slm load /boot/models/$g"
  a=(); for p in p1 L512 L2048; do for _ in 1 2 3 4 5 6; do a+=("@prompt:$d/$p.txt:256" "slm reset 0"); done; done
  $SH "$O/$m-bench.txt" 120 "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on" "${a[@]}" "slm close 0"
  $SH "$O/$m-unload.txt" 60 "slm unload 0"
done
$SH "$O/end.txt" 60 "clocks" "thermal"
