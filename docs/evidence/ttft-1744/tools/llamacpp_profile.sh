#!/bin/bash
# Per-kernel GPU time of llama-server's prompt passes (#1744). Run ON THE BOARD
# as root, after install_linux.sh. Output in /root/d1/prof1744/
set -u
cd /root/d1; O=prof1744; mkdir -p $O
sync; echo 3 > /proc/sys/vm/drop_caches    # a full page cache made the first CUDA allocation fail
nvpmodel -m 2 < /dev/null; sleep 3; jetson_clocks; sleep 2
state() { echo "== $1"; date -u +%T; nvpmodel -q; jetson_clocks --show | grep -E 'GPU|EMC|CPU Cluster|cpu0'; cat /sys/kernel/debug/bpmp/debug/clk/{gpc0clk,emc}/rate; cat /sys/class/thermal/thermal_zone*/temp | tr '\n' ' '; echo; }
state before > $O/env.txt 2>&1
for ub in 512 64; do for k in off on; do
  o=$O/ub$ub-$k; rm -f $o.*
  E=(); [ $k = on ] && E=(CUDA_INJECTION64_PATH=/root/d1/cupti_kernels.so KPROF_OUT=$o.csv)
  env "${E[@]}" llama.cpp/build/bin/llama-server -m qwen2.5-1.5b-instruct-q4_k_m.gguf -ngl 99 -c 4096 -t 4 -ub $ub --host 127.0.0.1 --port 8080 > $o.log 2>&1 < /dev/null &
  pid=$!; up=0
  for i in $(seq 90); do curl -sf 127.0.0.1:8080/health > /dev/null && { up=1; break; }; sleep 1; done
  [ $up = 1 ] || { echo "$o: server did not start"; exit 1; }
  python3 -I llm_http_bench.py llama http://127.0.0.1:8080 $o.jsonl 6 8 prompts/p1.txt prompts/L512.txt prompts/L2048.txt
  kill -INT $pid; wait $pid; echo "$o server rc=$?"
done; done
state after >> $O/env.txt 2>&1
wc -l $O/*.csv
