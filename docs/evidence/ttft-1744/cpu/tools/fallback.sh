#!/bin/bash
# usage: fallback.sh <ip> <outdir>   a GPU failure that ends on the CPU (#1744).
# `slm gpu inject hang` arms the next build of a program. Armed once for the launch and
# again before the prompt, the program that the recovery builds hangs as well, so the
# session goes on on the CPU, whose scratch is made there. Then the same prompt from
# the CPU alone. Capture the serial console: the reason is printed only there.
set -u
W=$(cd "$(dirname "$0")/../../../../.." && pwd)
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts; O=$2
L="slm launch 0 --ctx 4096 --sampler greedy --seed 1"
for m in qwen llama; do
  [ $m = qwen ] && g=qwen2.5-1.5b-instruct-q4_k_m.gguf d=$P || { g=llama-3.2-1b-instruct-q4_k_m.gguf d=$P/llama32; }
  $SH "$O/$m-fallback.txt" 300 "slm load /boot/models/$g" "slm gpu inject hang" "$L --gpu on" "slm gpu inject hang" \
     "@prompt:$d/p1.txt:32" "slm stats 0 --gpu" "slm close 0" "slm gpu inject off" \
     "$L --gpu cpu" "@prompt:$d/p1.txt:32" "slm stats 0" "slm close 0" "slm unload 0"
done
# The CPU alone after the GPU's first token on Llama, "I" (METHOD-proof.md, the rule).
$SH "$O/llama-cpu-after-I.txt" 120 "slm load /boot/models/llama-3.2-1b-instruct-q4_k_m.gguf" "$L --gpu cpu" \
   "@prompt:$(dirname "$0")/p1-llama-I.txt:31" "slm stats 0" "slm close 0" "slm unload 0"
python3 "$(dirname "$0")/check_fallback.py" "$O" | tee "$O/fallback-check.txt"
$SH "$O/fallback-clocks.txt" 60 "clocks"
