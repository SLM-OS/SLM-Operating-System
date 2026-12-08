#!/usr/bin/env bash
# slmos-jetson-boot.sh - one full D1 measurement boot of SLM-OS on a Jetson
# (UEFI-direct), in the order the blocks need:
#   1. slmos-qwen-block.sh        Qwen2.5-1.5B GPU program + CPU path
#   2. slmos-kbench-block.sh      #1417 kernel micro-benchmarks
#   3. model bench mnist 200      x4 (CPU ONNX engine)
#   4. slmos-small-block.sh       SmolLM2-135M CPU path (NOGPU: no GPU program)
#   5. slmos-policy-block.sh      env sched quality evict steal gpu e2e
#                                 (e2e last: it resizes the model pool)
#   6. iperf3 -s on the board, then iperf-matrix.sh on the host (test-pc)
#
# usage: slmos-jetson-boot.sh <board-ip> <out-dir> <tag> [host=root@192.168.4.136]
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IP=$1; O=$2; T=$3; H=${4:-root@192.168.4.136}
mkdir -p "$O"
"$HERE/slmos-qwen-block.sh" "$IP" "$O/qwen-$T.txt"
"$HERE/slmos-kbench-block.sh" "$IP" "$O/kbench-$T.txt"
python3 -I "$HERE/slmos_shell.py" "$IP" "$O/mnist-$T.txt" 300 "model list" \
    "model bench mnist 200" "model bench mnist 200" "model bench mnist 200" "model bench mnist 200"
NOGPU=1 "$HERE/slmos-small-block.sh" "$IP" "$O/smol-$T.txt" smollm2-135m-instruct-q4_k_m.gguf 1 "$HERE/prompts"
"$HERE/slmos-policy-block.sh" "$IP" "$O/policy-$T.txt" env sched quality evict steal gpu e2e
python3 -I "$HERE/slmos_shell.py" "$IP" "$O/iperf-srv-$T.txt" 20 "iperf3 -s" "iperf3d status"
ssh -o BatchMode=yes "$H" "/root/d1-bench/iperf-matrix.sh $IP /root/d1-bench/nano1-slmos-$T 6 20 > /root/d1-bench/nano1-slmos-$T.log 2>&1"
scp -q -r "$H:/root/d1-bench/nano1-slmos-$T" "$O/"
python3 -I "$HERE/slmos_shell.py" "$IP" "$O/iperf-srv-$T.txt" 20 "iperf3d status" "iperf3d stop"
echo "done $T"
