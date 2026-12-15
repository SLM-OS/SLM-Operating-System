#!/usr/bin/env bash
# summarize-llama-1468.sh - the Llama-3.2-1B figures of docs-refresh-1.md §5b
# (after #1468), from the evidence tree: SLM-OS (3 boots on jetson-nano-1),
# llama.cpp and Ollama on SD Linux (MAXN_SUPER + jetson_clocks), greedy
# agreement with llama-server, and Linux's on-board VDD_IN during decode.
#
# usage: summarize-llama-1468.sh [evidence-dir=docs/evidence/bench-2026-12]
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
E=${1:-docs/evidence/bench-2026-12}
A="python3 -I $HERE/analyze.py"
J=$E/jetson-linux/llama32-1468-maxn-jc
S=$E/jetson-slmos-llama
echo "#### jetson-slmos llama-3.2 GPU program (boots 1-3)"
$A slm $S/boot*/llama-boot*.txt
echo "#### jetson-slmos prompt tokens (slm stats 0 after p1 and after the last L2048)"
grep -ah "tokens_in=" $S/boot*/llama-boot*.txt
echo "#### jetson-linux/llama32-1468-maxn-jc"
$A llama-bench $J/bench-*.jsonl
$A http $J/server.jsonl
$A http $J/ollama.jsonl
grep -o '"prompt_n": [0-9]*' $J/server.jsonl | sort | uniq -c
cat $J/server-mem.txt
echo "#### agreement against llama-server (top-2 probes)"
python3 -I "$HERE/agree.py" $J/server-probs.jsonl $J/ollama.jsonl $S/boot*/llama-boot*.txt
echo "#### power jetson-linux/llama32-1468-maxn-jc (tegrastats VDD_IN; SLM-OS: not measurable)"
python3 -I "$HERE/power.py" $J/tegrastats.log $J/server.jsonl $J/ollama.jsonl
