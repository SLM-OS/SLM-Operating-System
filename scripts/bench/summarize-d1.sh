#!/usr/bin/env bash
# summarize-d1.sh - run every D1 analysis over the evidence tree and print
# the figures docs-refresh-1.md quotes (median [min-max] (n=...)).
#
# usage: summarize-d1.sh [evidence-dir=docs/evidence/bench-2026-12]
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
E=${1:-docs/evidence/bench-2026-12}
A="python3 -I $HERE/analyze.py"
J=$E/jetson-linux; S=$E/jetson-slmos; P=$E/pi5-slmos; L=$E/pi5-linux
for d in maxn-jc 25w smol-maxn-jc llama32-maxn-jc; do
  echo "#### jetson-linux/$d"
  $A llama-bench $J/$d/bench-*.jsonl
  $A http $J/$d/server.jsonl
  [ -f $J/$d/ollama.jsonl ] && $A http $J/$d/ollama.jsonl
  cat $J/$d/server-mem.txt
done
for d in maxn-jc 25w; do
  echo "#### power jetson-linux/$d"
  python3 -I "$HERE/power.py" $J/$d/tegrastats.log $J/$d/server.jsonl $J/$d/ollama.jsonl
done
echo "#### jetson-linux kbench (maxn-jc)"; $A linux-kbench $J/maxn-jc/linux-kbench.txt; grep -v onnxruntime:Default $J/maxn-jc/ort-mnist.txt
echo "#### jetson-slmos qwen (boots 1-3)"; $A slm $S/boot*/qwen-boot*.txt
echo "#### jetson-slmos smollm2 CPU"; $A slm $S/boot*/smol-boot*.txt
echo "#### jetson-slmos llama-3.2 GPU (wrong output, #1431)"; $A slm $S/boot1/llama-boot1.txt
echo "#### jetson-slmos llama-3.2 CPU"; $A slm $S/boot1/llama-cpu-boot1.txt
echo "#### jetson-slmos kbench"; $A kbench $S/boot*/kbench-boot*.txt
echo "#### jetson-slmos mnist"; $A mnist $S/boot*/mnist-boot*.txt
echo "#### jetson-slmos policy"; $A policy $S/boot*/policy-boot*.txt
for b in 1 2 3; do echo "#### jetson-slmos usb0 iperf boot$b"; $A iperf $S/boot$b/iperf-usb0; done
echo "#### jetson-slmos ping"; tail -n 2 $S/boot2/ping-boot2.txt $S/boot3/ping-boot3.txt
echo "#### pi5-slmos kbench"; $A kbench $P/kbench-boot*.txt
echo "#### pi5-slmos mnist"; $A mnist $P/mnist-boot*.txt
echo "#### pi5-slmos smollm2 CPU"; $A slm $P/smol-cpu-boot*.txt
echo "#### pi5-slmos policy"; $A policy $P/policy-boot7.txt $P/policy-boot8.txt $P/policy-boot9.txt $P/steal-boot9.txt
for d in qwen smol; do
  echo "#### pi5-linux/$d"
  $A llama-bench $L/$d/bench-*.jsonl
  $A http $L/$d/server.jsonl
  cat $L/$d/server-mem.txt
done
echo "#### pi5-linux kbench"; $A linux-kbench $L/kbench-root.txt; cat $L/ort-mnist.txt
for d in nano1-linux-usb pi5-pios pi5-slmos; do echo "#### net/$d"; $A iperf $E/net/$d; done
echo "#### tests"; $A tests $E/tests/qemu-arm64-run1-test-output.log; $A tests $E/tests/qemu-x86-test-output.log
echo "#### boot: power-on -> network (boot_net_time.py + labctl power_on)"
( cd $E/boot && python3 -I "$HERE/pon-calc.py" pon.tsv | grep -v ' [0-9]* ping ' )
echo "#### boot: power-on -> console (labctl boot_test durations)"
cut -f1,2,6 $E/boot/boots.tsv | tail -n +2 | grep -v pios
grep -h 'PASS (' $E/boot/pi5-slmos-boottest-*.txt | sed 's/^/pi-5-2 slmos-d1 /'
