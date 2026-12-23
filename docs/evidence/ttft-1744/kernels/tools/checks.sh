#!/bin/bash
# usage: checks.sh <ip> <outdir>: Llama is loaded as handle 0. outcheck on both, race, hang
W=/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Qwen-time-to-first-token
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts; O=$2; cd $O
L="slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on"
$SH llama-outcheck.txt 300 "slm outcheck 0" "slm unload 0" "slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf"
$SH qwen-outcheck.txt 300 "slm outcheck 0"
$SH race.txt 120 "$L" "nvgpu cold race 400" "@prompt:$P/L2048.txt:1" "slm reset 0" "@prompt:$P/L2048.txt:1" "slm reset 0" \
   "@prompt:$P/L2048.txt:1" "slm reset 0" "@prompt:$P/L2048.txt:64" "@sleep:6" "nvgpu cold race status" "nvgpu cold race stop" "slm close 0"
$SH hang.txt 120 "slm gpu inject hang" "$L" "@prompt:$P/L2048.txt:256" "slm stats 0 --gpu" "slm reset 0" \
   "@prompt:$P/L2048.txt:256" "slm reset 0" "@prompt:$P/L512.txt:256" "slm close 0" "clocks"
grep -a 'outcheck.*\(PASS\|FAIL\|identical\|tie\)\|race: \|slowest\|ttft=\|mode  ' llama-outcheck.txt qwen-outcheck.txt race.txt hang.txt | cut -c1-230
