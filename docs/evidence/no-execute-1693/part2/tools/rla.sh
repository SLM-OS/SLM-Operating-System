#!/bin/bash
# rla.sh <label> <sha9>: save and judge the boot capture
S=<scratch>; P=$S/ev/1693/p2; cd $P/rl; b=$1
python3 $S/ev/1693/cap.py $PWD/$b-boot.log 150 > /dev/null || exit 1
bash $S/ev/1695/chk.sh $b-boot.log $2 > $b.chk; if grep -q "SHA WRONG" $b.chk || ! grep -q "no bad line" $b.chk || ! grep -q "total 4 CPUs" $b.chk; then cat $b.chk; echo STOP; exit 1; fi; echo "$b boot ok"
