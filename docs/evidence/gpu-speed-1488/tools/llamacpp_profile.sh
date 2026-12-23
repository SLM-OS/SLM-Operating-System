#!/bin/bash
# llama.cpp per-kernel GPU time (#1488). Output in /root/d1/prof/
set -u
cd /root/d1; mkdir -p prof; B=llama.cpp/build/bin
G=$(ls -d /sys/devices/platform/bus@0/17000000.gpu/devfreq/*/)
{ nvpmodel -q; jetson_clocks --show | grep -E 'GPU|EMC|CPU Cluster'; cat $G/cur_freq; cat /sys/kernel/debug/bpmp/debug/clk/{gpc0clk,emc}/{rate,pto_counter}; } > prof/env.txt 2>&1
for m in qwen llama; do
  if [ $m = qwen ]; then M=qwen2.5-1.5b-instruct-q4_k_m.gguf; P=prompts; S=""; else M=llama-3.2-1b-instruct-q4_k_m.gguf; P=prompts/llama32; S=.nobos; fi
  for p in p1 L2048; do for ub in 64 512; do for k in off on; do
    o=prof/$m-$p-ub$ub-$k
    E=(); [ $k = on ] && E=(CUDA_INJECTION64_PATH=/root/d1/cupti_kernels.so KPROF_OUT=$o.csv)
    env "${E[@]}" $B/llama-completion -m $M -f $P/$p$S.txt -no-cnv -n 32 --temp 0 --seed 1 --ignore-eos -ngl 99 -t 4 -c 4096 -b 2048 -ub $ub --no-display-prompt --perf > $o.out 2> $o.err < /dev/null
    echo "$o rc=$? $(grep -E 'eval time' $o.err | sed 's/.*: *//' | tr '\n' '|') $( [ -f $o.csv ] && wc -l < $o.csv)"
  done; done; done
done
