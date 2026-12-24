#!/bin/bash
# usage: split.sh <ip> <outdir>   the prompts again on a booted diag image, while the
# serial console is captured: the image prints its [ttft] lines there, not on telnet.
W=$(cd "$(dirname "$0")/../../../../.." && pwd)
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts; O=$2
[ -e "$O/split-telnet.txt" ] && exit 2
$SH "$O/split-telnet.txt" 60 "clocks"
for m in qwen llama; do
  [ $m = qwen ] && g=qwen2.5-1.5b-instruct-q4_k_m.gguf d=$P || { g=llama-3.2-1b-instruct-q4_k_m.gguf d=$P/llama32; }
  a=(); for p in p1 p1 L512 L512 L2048 L2048; do a+=("@prompt:$d/$p.txt:8" "slm reset 0"); done
  $SH "$O/split-telnet.txt" 60 "slm load /boot/models/$g" "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on" "${a[@]}" "slm close 0" "slm unload 0"
done
$SH "$O/split-telnet.txt" 60 "clocks"
