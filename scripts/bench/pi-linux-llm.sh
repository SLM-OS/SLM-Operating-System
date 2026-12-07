#!/bin/bash
# pi-linux-llm.sh - D1 Linux CPU baselines on a Pi 5's Pi OS: llama.cpp
# (same commit as the Jetson build, 1579b025, CPU) on the same GGUF files
# and prompts. Run ON THE BOARD as the pi user from a directory holding this
# script, llm_http_bench.py and prompts/.
#
# usage: pi-linux-llm.sh <out-dir> <label> <model.gguf> [parts]
#   parts (default: env bench server):
#     bench   llama-bench -t 4 and -t 1, -r 6: pp64 and tg128
#     server  llama-server -c 4096 -t 4: 6 runs x PROMPTS at N_PREDICT tokens
#             (ignore_eos), plus a top-2 probability run per PROBE prompt
# Env: LLAMA_BIN (default ~/d1/llama.cpp/build/bin), PROMPTS / PROBE
# (default p1-p3), N_PREDICT (default 256).
set -u
OUT=$1; LABEL=$2; M=$3; shift 3
PARTS="${*:-env bench server}"
HERE="$(cd "$(dirname "$0")" && pwd)"
B=${LLAMA_BIN:-$HOME/d1/llama.cpp/build/bin}
P="$HERE/prompts"
PROMPTS=${PROMPTS:-"$P/p1.txt $P/p2.txt $P/p3.txt"}
PROBE=${PROBE:-"$P/p1.txt $P/p2.txt $P/p3.txt"}
NP=${N_PREDICT:-256}
D="$OUT/$LABEL"; mkdir -p "$D"

snap() {
  {
    echo "### $1 $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    for c in /sys/devices/system/cpu/cpu[0-9]*; do
      echo "$(basename $c) kHz cur/max: $(cat $c/cpufreq/scaling_cur_freq) $(cat $c/cpufreq/scaling_max_freq) gov $(cat $c/cpufreq/scaling_governor)"; done
    vcgencmd measure_temp 2>/dev/null; vcgencmd get_throttled 2>/dev/null
    vcgencmd measure_clock arm 2>/dev/null
  } >> "$D/env.txt" 2>&1
}

if [[ " $PARTS " == *" env "* ]]; then
  {
    echo "label: $LABEL"; echo "board: $(hostname) $(tr -d '\0' < /proc/device-tree/model)"
    echo "os: $(. /etc/os-release; echo $PRETTY_NAME); kernel $(uname -r)"
    echo "model: $M sha256 $(sha256sum "$M" | cut -c1-64)"
    echo "llama.cpp: $(git -C "$B/../.." rev-parse HEAD) $(git -C "$B/../.." describe --tags 2>/dev/null)"
    for f in $PROMPTS; do echo "prompt sha256 $(basename $f): $(sha256sum $f | cut -c1-64)"; done
  } > "$D/env.txt"
fi
snap start

if [[ " $PARTS " == *" bench "* ]]; then
  for t in 4 1; do
    snap bench-t$t
    "$B/llama-bench" -m "$M" -t $t -r 6 -p 64 -n 128 -o jsonl > "$D/bench-cpu-t$t.jsonl" 2> "$D/bench-cpu-t$t.err"
  done
fi

if [[ " $PARTS " == *" server "* ]]; then
  snap server
  "$B/llama-server" -m "$M" -c 4096 -t 4 --host 127.0.0.1 --port 8080 > "$D/server.log" 2>&1 & SV=$!
  for i in $(seq 1 120); do curl -sf 127.0.0.1:8080/health >/dev/null && break; sleep 1; done
  python3 -I "$HERE/llm_http_bench.py" llama http://127.0.0.1:8080 "$D/server.jsonl" 6 "$NP" \
      $PROMPTS > "$D/server.out" 2>&1
  N_PROBS=2 python3 -I "$HERE/llm_http_bench.py" llama http://127.0.0.1:8080 "$D/server-probs.jsonl" 1 "$NP" \
      $PROBE >> "$D/server.out" 2>&1
  grep -E "VmHWM|VmRSS" /proc/$SV/status > "$D/server-mem.txt"
  kill $SV; wait $SV 2>/dev/null
fi
snap end
echo "done $LABEL"
