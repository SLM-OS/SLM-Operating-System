#!/bin/bash
# post.sh <tag> <sha>: take the boot capture, judge it, run the bench
S=<scratch>; D=$S/ev/1693/ipc/run; IP=$(cat $S/ev/1695/nano1.ip); f=$D/$1-boot.txt; ok=PASS
python3 $S/ev/1693/cap.py $f 100 | cut -c1-160; [ -f $f ] || exit 1
for w in 'slmos>' "$2" 'SMP: 5/5 secondary CPUs online' 'total 6 CPUs active' 'Boot source: UEFI' 'Coldboot'; do grep -aqiF "$w" $f || { echo "missing '$w'"; ok=FAIL; }; done
bad=$(tail -n +2 $f | grep -aE '\[ERROR\]|\[FAIL\]|PANIC|panic|PAGE FAULT|Synchronous|Unhandled Exception|did not report within|not started: CPU|it gets no tasks|LOCKDEP|login:|L4TLauncher'); [ -n "$bad" ] && { echo "$bad"; ok=FAIL; }
echo "$1: $ok lines=$(wc -l < $f)" | tee -a $D/series.txt; [ $ok = PASS ] || exit 1
for i in $(seq 40); do ping -c1 -W1 $IP >/dev/null 2>&1 && break; sleep 1; done; sleep 5
timeout 200 python3 $S/ev/1695/jb.py $IP $D/$1-bench.log | grep -E "RESULT|NOT OK|no mean|clock changes|sha|rc=[1-9]"; echo "bench rc=${PIPESTATUS[0]}"
