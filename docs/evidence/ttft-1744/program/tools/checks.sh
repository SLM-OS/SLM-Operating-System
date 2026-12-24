#!/bin/bash
# Correctness checks after boot.sh, Llama loaded as handle 0. Needs a serial capture for
# opcheck and profile. usage: checks.sh <ip> <outdir>
W=$(cd "$(dirname "$0")/../../../../.." && pwd)
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts; cd "$2" || exit 1
L="slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on"
PROF=("slm gpu opts wfi lean profile" "$L"); END=("slm close 0" "slm gpu opts wfi lean")
$SH llama-checks.txt 400 "${PROF[@]}" "@prompt:$P/llama32/p1.txt:8" "slm gpu profile 0" "slm reset 0" "@prompt:$P/llama32/L512.txt:8" \
   "slm gpu profile 0" "${END[@]}" "slm outcheck 0" "slm gpu opcheck 0" "slm unload 0" "slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf"
$SH qwen-checks.txt 400 "${PROF[@]}" "@prompt:$P/L512.txt:8" "slm gpu profile 0" "${END[@]}" "slm outcheck 0" "slm gpu opcheck 0"
$SH hang.txt 120 "slm gpu inject hang" "$L" "@prompt:$P/L2048.txt:256" "slm stats 0 --gpu" "slm reset 0" \
   "@prompt:$P/L2048.txt:256" "slm reset 0" "@prompt:$P/L512.txt:256" "slm close 0" "clocks"
grep -a 'outcheck.*\(PASS\|FAIL\|identical\|tie\)\|failed\|ttft=\|mode  ' llama-checks.txt qwen-checks.txt hang.txt | cut -c1-230
