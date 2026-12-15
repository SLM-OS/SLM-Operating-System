#!/usr/bin/env bash
# pi_slm.sh <cycle> [smol]: boot timing + idle window, then optionally the SmolLM2 decode
set -e
T=docs/evidence/d1-power/tools/power_run.py; R=docs/evidence/d1-power/raw; IP=192.168.4.97
python3 $T piboot $IP $R $1 slmos
[ "${2:-}" = smol ] || exit 0
for a in 1; do timeout 420 python3 docs/evidence/d1-power/tools/xload_paced.py $IP smol ~/models/SmolLM2-135M-Instruct.Q4_K_M.gguf --connect-timeout 240 && ok=1 && break; sleep 5; done; [ "${ok:-}" ]
python3 $T pismol $IP $R $1
