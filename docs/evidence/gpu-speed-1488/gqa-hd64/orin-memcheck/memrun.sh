#!/bin/bash
# memrun.sh: build gqa_bench as run-gqa-bench.sh does, then only its memcheck part (Llama shape)
cd /root/bench-1488/gqa64-memcheck; export PATH=/usr/local/cuda/bin:$PATH; mkdir -p logs-memcheck; L=logs-memcheck
sha256sum -c --quiet SHA256SUMS || { echo damaged > $L/rc; exit; }
{ date -u +%FT%TZ; uname -srvm; head -1 /etc/nv_tegra_release; nvcc --version | tail -2; compute-sanitizer --version | tail -2; } > $L/env.log 2>&1
nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -lcuda gqa_bench.cu -o gqa_bench > $L/build.log 2>&1 || { echo build > $L/rc; exit; }
for kv in 2048 4096; do s=$(date +%s)
timeout 2400 compute-sanitizer --tool memcheck --error-exitcode 9 ./gqa_bench --shape llama --kernels kernels.txt --checks-only --only "kv $kv" > $L/memcheck-$kv.log 2>&1
echo "kv $kv rc=$? $(($(date +%s)-s)) s" >> $L/rc; done; echo done >> $L/rc
