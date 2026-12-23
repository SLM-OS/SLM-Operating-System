#!/bin/bash
# One boot of METHOD.md on the image of the pull request, as ../../kernels/tools/boot.sh.
# usage: boot.sh <ip> <sha9> <outdir>
set -u
W=$(cd "$(dirname "$0")/../../../../.." && pwd)
SH="python3 $W/scripts/bench/slmos_shell.py $1"; K=$W/docs/evidence/ttft-1744/kernels; P=$W/scripts/bench/prompts; O=$3; mkdir -p "$O"
for i in $(seq 1 30); do nc -z -w2 "$1" 2323 && break; sleep 2; done; sleep 2
$SH "$O/start.txt" 60 "kernel status" "clocks fixed" "@sleep:1" "clocks"
grep -q 'mode *fixed, 0 clock changes' "$O/start.txt" || { echo "CLOCKS NOT FIXED: stop"; exit 1; }
L="slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on"
for m in qwen llama; do
  [ $m = qwen ] && g=qwen2.5-1.5b-instruct-q4_k_m.gguf d=$P || { g=llama-3.2-1b-instruct-q4_k_m.gguf d=$P/llama32; }
  $SH "$O/$m-load.txt" 120 "slm load /boot/models/$g"
  python3 "$K/tools/sweep.py" time "$1" "$2" $m "$O/sweep.jsonl" 3 || echo SWEEP-FAIL
  python3 "$K/tools/sweep.py" texts "$1" "$2" $m "$O/sweep.jsonl" "$K/prompts" || echo TEXT-FAIL
  c=("$L"); for n in p1 L512 L2048; do for r in 1 2 3; do c+=("@prompt:$d/$n.txt:256" "slm stats 0 --gpu" "slm reset 0"); done; done
  $SH "$O/$m-bench.txt" 120 "${c[@]}" "slm close 0"
  [ $m = qwen ] && $SH "$O/$m-unload.txt" 600 "slm unload 0"
done
$SH "$O/end.txt" 60 "clocks" "thermal"
grep -ah 'ttft=\|0 clock changes' "$O"/*-bench.txt "$O/end.txt"
