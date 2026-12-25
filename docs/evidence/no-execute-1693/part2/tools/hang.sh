#!/bin/bash
# hang.sh <boot>: the GPU hang part (fallback.sh unchanged), then Llama loaded as handle 0 for chk1.sh; the closing `poke` ends the console capture
S=<scratch>; P=$S/ev/1693/p2; IP=$(cat $S/ev/1695/nano1.ip); D=$P/jet/$1-hang; mkdir -p $D; sleep 8
timeout 500 bash $S/wt/p2-head/docs/evidence/ttft-1744/cpu/tools/fallback.sh $IP $D 2>&1 | sed "s/$IP/<board>/g" > $D/fallback.out; echo "rc=${PIPESTATUS[0]}" >> $D/fallback.out
timeout 60 python3 $P/care.py $IP $D/prep.log "slm list" "slm load /boot/models/llama-3.2-1b-instruct-q4_k_m.gguf" "slm list" poke > /dev/null; date -u +%T >> $D/fallback.out
