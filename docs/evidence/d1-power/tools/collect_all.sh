#!/usr/bin/env bash
# collect raw replies, derive boots, recompute every figure. usage: collect_all.sh <session.jsonl>
set -e
cd "$(dirname "$0")"; python3 collect.py "$1" ../raw; python3 boots.py ../raw; python3 analyze.py ../raw | tee ../summary.txt
