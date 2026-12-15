#!/bin/bash
# suitecmp.sh <baseline run file> <run files...>: compare the set of failing tests and the checker lines
fl(){ grep -aoE '^ *\[FAIL\] test_\w+' $1 | sed 's/^ *//' | sort -u; }
b=$1; shift
for f in "$@"; do echo "$f pass=$(grep -ac '\[PASS\] test_' $f) fail=$(fl $f | wc -l) $(grep -aoE '[0-9]+ total failure|All test suites passed' $f) new=[$(comm -13 <(fl $b) <(fl $f)|tr '\n' ' ')] gone=[$(comm -23 <(fl $b) <(fl $f)|tr '\n' ' ')] $(grep -aoE 'unlisted=[0-9]+' $f | tr '\n' ' ') $(grep -aoE 'unexpected=[0-9]+' $f | tail -1) alive/reap=$(grep -ac 'left alive\|reap_unrun' $f) panic=$(grep -ac 'KERNEL PANIC' $f) rtlock=$(grep -ac 'RTLOCK' $f) build=$(grep -aoE 'build [0-9]+ \([^)]*\)' $f | head -1)"; done
