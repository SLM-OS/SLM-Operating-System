#!/bin/bash
# rlb.sh <label>: the bench, started 5 s late (in pi_bench.py) so that the console capture is open
S=<scratch>; P=$S/ev/1693/p2; cd $P/rl; IP=$(tr -d ' \n' < $S/ev/1695/pi51.ip)
[ -e $1.chk ] && grep -q "no bad line" $1.chk || exit 1
timeout 200 python3 $P/pi_bench.py $IP $1-run.log > $1-run.out 2>&1
