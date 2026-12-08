#!/usr/bin/env bash
# slmos-small-block.sh - SmolLM2-135M / Llama-3.2-1B on SLM-OS (Jetson,
# UEFI-direct, models on the ESP under \slmos\models), over the TCP shell.
#
# usage: slmos-small-block.sh <board-ip> <out-file> <model.gguf> <handle> <prompt-dir>
#   Closes session 0 (the previous model's), loads /boot/models/<model.gguf>
#   (it becomes <handle>: handles count up from 0 in load order), then:
#     GPU: slm launch <handle> --ctx 4096 --sampler greedy --seed 1 --gpu on;
#          6 x (slm reset 0; p1/p2/p3, 256 tokens); slm stats 0 --gpu
#     check: slm outcheck <handle>
#     CPU: slm close 0; launch --gpu cpu; 6 x (slm reset 0; p1, 16 tokens)
#          (the CPU forward is single-threaded: 256-token runs take hours);
#          skipped with NOCPU=1
#   GPUMODE (default on) picks the first launch's --gpu: SmolLM2's hidden
#   size 576 is not a multiple of 256, so it has no GPU program and needs
#   GPUMODE=auto (the per-op hybrid path); NOGPU=1 runs the CPU part only.
#   The session is always 0 (one open at a time). <prompt-dir> holds
#   p1.txt..p3.txt: prompts/ for SmolLM2 (ChatML), prompts/llama32/ for
#   Llama 3.2 (begins with the literal <|begin_of_text|>: SLM-OS adds no BOS).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IP=$1; OUT=$2; MODEL=$3; H=$4; P=$5
CMDS=$(mktemp); trap 'rm -f "$CMDS"' EXIT
{
  echo "slm close 0"; echo "slm load /boot/models/$MODEL"; echo "slm list"
  G=${GPUMODE:-on}; MODES="$G cpu"
  [ "${NOCPU:-0}" = 1 ] && MODES=$G
  [ "${NOGPU:-0}" = 1 ] && MODES=cpu
  for mode in $MODES; do
    echo "slm launch $H --ctx 4096 --sampler greedy --seed 1 --gpu $mode"
    if [ $mode != cpu ]; then PS="p1 p2 p3"; MX=256; else PS=p1; MX=16; fi
    for p in $PS; do for r in 1 2 3 4 5 6; do
      echo "slm reset 0"; echo "@prompt:$P/$p.txt:$MX"; done; done
    echo "slm stats 0 --gpu"; echo "slm stats 0 --verbose"
    if [ $mode != cpu ]; then echo "slm outcheck $H"; fi
    echo "slm close 0"
  done
} > "$CMDS"
mapfile -t C < "$CMDS"
exec python3 -I "$HERE/slmos_shell.py" "$IP" "$OUT" 900 "${C[@]}"
