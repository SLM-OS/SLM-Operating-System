#!/bin/bash
# post2.sh <tag, e.g. T1-CT>: judge the boot, run the bench, then look up the addresses and prove which image runs
S=<scratch>; D=$S/ev/1693/ipc; i=${1#*-}
case $i in O) sha=d146e32f5; elf=$S/wt/series3-o/build/O-jet/slmos.elf;; C) sha=854a81d42; elf=$S/wt/series3-c/build/C-jet/slmos.elf;; *) sha=854a81d42; elf=$D/relink/$i.elf;; esac
bash $D/post.sh $1 $sha || exit 1
timeout 200 python3 $D/where.py $(cat $S/ev/1695/nano1.ip) $1 $elf $D/run/$1-where.log > $D/run/$1-where.txt 2>&1; echo "where rc=$?"; grep -E "image|replay|IN the|Error" $D/run/$1-where.txt; grep -m6 -E "req|rep|stack" $D/run/$1-where.txt | tr -s ' ' | tr '\n' ';'; echo
