#!/usr/bin/env bash
# slmos-qwen-block.sh - one boot's worth of SLM-OS Qwen2.5-1.5B measurements on
# a Jetson booted UEFI-direct, driven over the TCP shell (slmos_shell.py).
#
# usage: slmos-qwen-block.sh <board-ip> <out-file> [parts]
#   parts (default: env load gpu stats longw check cpu env):
#     env    kernel status, cpu (NDIV/MHz per core), clocks (EMC + drops),
#            slm gpu (GPC clock), thermal
#     load   slm load /boot/models/<MODEL> (wall time in the end line)
#     gpu    slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on;
#            6 x (slm reset 0; p1, 256 tokens), then p2, then p3
#     stats  slm stats 0 --gpu (decode DRAM bandwidth), --verbose (memory), slm status
#     longw  6 x L512 and 6 x L2048 sent whole (one shell line), 256 tokens:
#            TTFT over the full prompt and decode at that depth, as the Linux
#            server/Ollama runs measure them
#     long   chunked fallback: slm reset 0, then each chunk with --max 1, the
#            last chunk with --max 128 (TTFT is the sum over chunks)
#     check  slm outcheck 0, slm gpu golden, slm gpu profile 0
#     outcheck  slm outcheck 0 only (models without a golden: Llama-3.2)
#     cpu    slm close 0; slm launch 0 --ctx 4096 --sampler greedy --gpu cpu;
#            3 x (slm reset 0; p1 with --max 16)
#     cpu256 slm launch 0 ... --gpu cpu; 6 x p1, p2, p3 at 256 tokens (small
#            models, Pi 5); model already registered (slm xload / slm load)
# Prompts: scripts/bench/prompts/ (p1-p3 = bench/475, L512/L2048 built by
# bench_prompts.py). Env MODEL (default qwen2.5-1.5b-instruct-q4_k_m.gguf);
# env PROMPT_DIR (default scripts/bench/prompts; scripts/bench/prompts/llama32
# for Llama-3.2, whose p1-p3/L512/L2048 carry its chat template and BOS).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IP=$1; OUT=$2; shift 2
PARTS="${*:-env load gpu stats longw check cpu env}"
MODEL=${MODEL:-qwen2.5-1.5b-instruct-q4_k_m.gguf}
P="${PROMPT_DIR:-$HERE/prompts}"
CMDS=$(mktemp)
trap 'rm -f "$CMDS"' EXIT

for part in $PARTS; do
  case $part in
    env)   printf '%s\n' "kernel status" "cpu" "clocks" "slm gpu" "thermal" ;;
    load)  echo "slm load /boot/models/$MODEL" ;;
    gpu)   echo "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on"
           for p in p1 p2 p3; do for r in 1 2 3 4 5 6; do
             echo "slm reset 0"; echo "@prompt:$P/$p.txt:256"; done; done ;;
    stats) echo "slm reset 0"; echo "@prompt:$P/p1.txt:256"
           printf '%s\n' "slm stats 0 --gpu" "slm stats 0 --verbose" "slm status" ;;
    longw) for L in L512 L2048; do for r in 1 2 3 4 5 6; do
             echo "slm reset 0"; echo "@prompt:$P/$L.txt:256"; done; done
           echo "slm stats 0" ;;
    long)  for L in L512 L2048; do
             chunks=("$P/$L.chunks/"*.txt); n=${#chunks[@]}
             for r in 1 2 3 4 5 6; do
               echo "slm reset 0"
               for i in "${!chunks[@]}"; do
                 if [ "$i" -lt $((n - 1)) ]; then echo "@prompt:${chunks[$i]}:1"
                 else echo "@prompt:${chunks[$i]}:128"; fi
               done
               echo "slm stats 0"
             done
           done ;;
    check) printf '%s\n' "slm outcheck 0" "slm gpu golden" "slm reset 0" "@prompt:$P/p1.txt:256" "slm gpu profile 0" ;;
    outcheck) echo "slm outcheck 0" ;;
    cpu256) # small models (SmolLM2) and Pi 5: the CPU path at full length
           echo "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu"
           for p in p1 p2 p3; do for r in 1 2 3 4 5 6; do
             echo "slm reset 0"; echo "@prompt:$P/$p.txt:256"; done; done
           echo "slm stats 0 --verbose" ;;
    cpu)   echo "slm close 0"
           echo "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu"
           for r in 1 2 3; do echo "slm reset 0"; echo "@prompt:$P/p1.txt:16"; done ;;
    *) echo "unknown part $part" >&2; exit 2 ;;
  esac
done > "$CMDS"

python3 -I "$HERE/slmos_shell.py" "$IP" "$OUT" 600 -f "$CMDS"
