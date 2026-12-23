#!/bin/bash
# usage: boot.sh <ip> <sha9> <outdir>
set -u
W=/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Qwen-time-to-first-token
SH="python3 $W/scripts/bench/slmos_shell.py $1"; T=$W/docs/evidence/ttft-1744/kernels/tools; P=$W/scripts/bench/prompts; O=$3; mkdir -p $O
for i in $(seq 1 30); do nc -z -w2 $1 2323 && break; sleep 2; done; sleep 2
$SH $O/start.txt 60 "kernel status" "clocks fixed" "@sleep:1" "clocks"
grep -q 'mode *fixed, 0 clock changes' $O/start.txt || { echo "CLOCKS NOT FIXED: stop"; exit 1; }
for m in qwen llama; do
  [ $m = qwen ] && g=qwen2.5-1.5b-instruct-q4_k_m.gguf d=$P || { g=llama-3.2-1b-instruct-q4_k_m.gguf d=$P/llama32; }
  $SH $O/$m-load.txt 120 "slm load /boot/models/$g"
  python3 $T/sweep.py time $1 $2 $m $O/sweep.jsonl 3 || echo SWEEP-FAIL
  python3 $T/sweep.py texts $1 $2 $m $O/sweep.jsonl $W/docs/evidence/ttft-1744/kernels/prompts || echo TEXT-FAIL
  $SH $O/$m-bench.txt 120 "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on" \
     "@prompt:$d/p1.txt:256" "slm reset 0" "@prompt:$d/p1.txt:256" "slm stats 0 --gpu" "slm reset 0" \
     "@prompt:$d/L512.txt:256" "slm reset 0" "@prompt:$d/L512.txt:256" "slm stats 0 --gpu" "slm reset 0" \
     "@prompt:$d/L2048.txt:256" "slm reset 0" "@prompt:$d/L2048.txt:256" "slm stats 0 --gpu" "slm close 0"
  [ -n "${EXTRA:-}" ] && $SH $O/$m-opcheck.txt 400 "slm gpu opcheck 0"
  [ $m = qwen ] && $SH $O/$m-unload.txt 600 "slm unload 0"
done
$SH $O/end.txt 60 "clocks" "thermal"
grep -h 'ttft=\|0 clock changes' $O/*-bench.txt $O/end.txt
