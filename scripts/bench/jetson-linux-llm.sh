#!/bin/bash
# jetson-linux-llm.sh - D1 Linux baselines for Qwen2.5-1.5B on a Jetson's SD
# Linux (JetPack 6): llama.cpp CUDA and CPU (llama-bench), llama-server raw
# completions (TTFT, decode, greedy text) and Ollama (raw mode) on the same
# GGUF and prompts. Run ON THE BOARD as root, from a directory holding this
# script, llm_http_bench.py and prompts/ (p1-p3, L512, L2048).
#
# usage: jetson-linux-llm.sh <out-dir> <label> <nvpmodel-id> <jetson_clocks:on|off> [parts]
#   parts (default: env bench-gpu bench-cpu server ollama), any subset of:
#     bench-gpu  llama-bench -ngl 99: pp64/pp512/pp2048, tg256, tg128 at depth 512/2048
#     bench-cpu  llama-bench -ngl 0 -t 1 and -t 6: pp64, tg128
#     server     llama-server -ngl 99 -c 4096: 6 runs x {p1,p2,p3,L512,L2048}, 256 tokens
#                (ignore_eos), plus one top-2 probability run per 64-token prompt
#     ollama     the same through Ollama /api/generate raw:true, num_ctx 4096
# Every llama-bench figure uses -r 6; the analysis drops the first sample.
#
# Env: LLAMA_BIN (default /root/d1/llama.cpp/build/bin), MODEL_FILE (default
# /root/d1/qwen2.5-1.5b-instruct-q4_k_m.gguf), OLLAMA_MODEL (default qwen2.5-1.5b-d1; exported to llm_http_bench.py as MODEL),
# PROMPTS / PROBE (space-separated prompt files for the timed and top-2 runs).
set -u
OUT=$1; LABEL=$2; PM=$3; JC=$4; shift 4
PARTS="${*:-env bench-gpu bench-cpu server ollama}"
HERE="$(cd "$(dirname "$0")" && pwd)"
B=${LLAMA_BIN:-/root/d1/llama.cpp/build/bin}
M=${MODEL_FILE:-/root/d1/qwen2.5-1.5b-instruct-q4_k_m.gguf}
P="$HERE/prompts"
# PROMPTS: the files the server/ollama parts run (default p1-p3, L512, L2048)
PROMPTS=${PROMPTS:-"$P/p1.txt $P/p2.txt $P/p3.txt $P/L512.txt $P/L2048.txt"}
PROBE=${PROBE:-"$P/p1.txt $P/p2.txt $P/p3.txt"}
# llm_http_bench.py reads the Ollama model name from MODEL
export MODEL=${OLLAMA_MODEL:-qwen2.5-1.5b-d1}
mkdir -p "$OUT"; D="$OUT/$LABEL"; mkdir -p "$D"
GF=$(ls -d /sys/devices/platform/bus@0/17000000.gpu/devfreq/*/)

snap() {  # snap <tag>: clocks, power mode, temperatures
  {
    echo "### $1 $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    nvpmodel -q 2>&1 | head -2
    echo "gpu cur/min/max Hz: $(cat $GF/cur_freq) $(cat $GF/min_freq) $(cat $GF/max_freq)"
    echo "emc Hz: $(cat /sys/kernel/debug/bpmp/debug/clk/emc/rate 2>/dev/null)"
    for c in /sys/devices/system/cpu/cpu[0-9]*; do
      echo "$(basename $c) kHz: $(cat $c/cpufreq/scaling_cur_freq 2>/dev/null)"; done
    jetson_clocks --show 2>/dev/null | grep -E 'GPU|EMC|CPU Cluster|FAN' | head -8
    for z in /sys/class/thermal/thermal_zone*; do echo "$(cat $z/type) $(cat $z/temp)"; done
  } >> "$D/env.txt" 2>&1
}

set_mode() {
  [ "$(nvpmodel -q | sed -n 's/NV Power Mode: //p')" ] || true
  nvpmodel -m "$PM" >> "$D/env.txt" 2>&1 < /dev/null
  if [ "$JC" = on ]; then jetson_clocks >> "$D/env.txt" 2>&1
  else jetson_clocks --restore >/dev/null 2>&1 || true; fi
  sleep 5
}

if [[ " $PARTS " == *" env "* ]]; then
  {
    echo "label: $LABEL"; echo "board: $(hostname) $(cat /proc/device-tree/model | tr -d '\0')"
    echo "l4t: $(head -1 /etc/nv_tegra_release)"; echo "kernel: $(uname -r)"
    echo "model sha256: $(sha256sum "$M" | cut -c1-64)"
    echo "llama.cpp: $(git -C "$B/../.." rev-parse HEAD 2>/dev/null) $(git -C "$B/../.." describe --tags 2>/dev/null)"
    echo "cuda: $(/usr/local/cuda/bin/nvcc --version | tail -1)"
    echo "ollama: $(ollama --version 2>&1 | tail -1)"
    echo "requested: nvpmodel $PM, jetson_clocks $JC"
    for f in $PROMPTS; do
      echo "prompt sha256 $(basename $f): $(sha256sum $f | cut -c1-64)"; done
  } > "$D/env.txt"
fi
set_mode
snap start
tegrastats --interval 1000 --logfile "$D/tegrastats.log" & TS=$!

if [[ " $PARTS " == *" server "* || " $PARTS " == *" bench-gpu "* || " $PARTS " == *" bench-cpu "* ]]; then
  systemctl stop ollama 2>/dev/null; pkill -f llama-server; sleep 2
fi

if [[ " $PARTS " == *" bench-gpu "* ]]; then
  snap bench-gpu
  "$B/llama-bench" -m "$M" -ngl 99 -t 4 -r 6 -p 64,512,2048 -n 0 -o jsonl > "$D/bench-gpu-pp.jsonl" 2> "$D/bench-gpu-pp.err"
  "$B/llama-bench" -m "$M" -ngl 99 -t 4 -r 6 -p 0 -n 256 -o jsonl > "$D/bench-gpu-tg.jsonl" 2> "$D/bench-gpu-tg.err"
  "$B/llama-bench" -m "$M" -ngl 99 -t 4 -r 6 -p 0 -n 128 -d 512,2048 -o jsonl > "$D/bench-gpu-tgdepth.jsonl" 2> "$D/bench-gpu-tgdepth.err"
fi

if [[ " $PARTS " == *" bench-cpu "* ]]; then
  for t in 1 6; do
    snap bench-cpu-t$t
    "$B/llama-bench" -m "$M" -ngl 0 -t $t -r 6 -p 64 -n 128 -o jsonl > "$D/bench-cpu-t$t.jsonl" 2> "$D/bench-cpu-t$t.err"
  done
fi

if [[ " $PARTS " == *" server "* ]]; then
  snap server
  "$B/llama-server" -m "$M" -ngl 99 -c 4096 -t 4 --host 127.0.0.1 --port 8080 > "$D/server.log" 2>&1 & SV=$!
  for i in $(seq 1 60); do curl -sf 127.0.0.1:8080/health >/dev/null && break; sleep 1; done
  python3 -I "$HERE/llm_http_bench.py" llama http://127.0.0.1:8080 "$D/server.jsonl" 6 256 \
      $PROMPTS > "$D/server.out" 2>&1
  N_PROBS=2 python3 -I "$HERE/llm_http_bench.py" llama http://127.0.0.1:8080 "$D/server-probs.jsonl" 1 256 \
      $PROBE >> "$D/server.out" 2>&1
  grep -E "VmHWM|VmRSS" /proc/$SV/status > "$D/server-mem.txt"
  kill $SV; wait $SV 2>/dev/null
fi

if [[ " $PARTS " == *" ollama "* ]]; then
  pkill -f llama-server; systemctl start ollama; sleep 5
  snap ollama
  ollama ps > "$D/ollama-ps-before.txt" 2>&1
  python3 -I "$HERE/llm_http_bench.py" ollama http://127.0.0.1:11434 "$D/ollama.jsonl" 6 256 \
      $PROMPTS > "$D/ollama.out" 2>&1
  ollama ps > "$D/ollama-ps.txt" 2>&1
  N_PROBS=2 python3 -I "$HERE/llm_http_bench.py" ollama http://127.0.0.1:11434 "$D/ollama-probs.jsonl" 1 256 \
      $PROBE >> "$D/ollama.out" 2>&1
  curl -s 127.0.0.1:11434/api/show -d "{\"model\":\"$MODEL\"}" > "$D/ollama-show.json"
fi

snap end
kill $TS 2>/dev/null
echo "done $LABEL"
