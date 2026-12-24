#!/bin/bash
# rlc.sh <label>: console of the bench, figures, shutdown
S=<scratch>; P=$S/ev/1693/p2; cd $P/rl; b=$1; sleep 2
python3 $S/ev/1693/cap.py $PWD/$b-console.txt 1 > /dev/null; grep -q "usage: poke" $b-console.txt || echo "CONSOLE INCOMPLETE"; sed 1d $b-console.txt | grep -E "\[ERROR\]|PANIC|FAULT|Unhandled" && echo "BAD LINE"
grep -E "RESULT|NOT OK|no mean|rror" $b-run.out; grep -hE "online /|temperature|Throttling" $b-run.log | tr -s ' ' | tr '\n' ';'; echo
echo "$b $(grep RESULT $b-run.out | awk '{print $NF}' | tr '\n' ' ')" >> table.txt
bash $P/pdown.sh | grep -E "saved|FAILED|refused|Powering"; cat table.txt
