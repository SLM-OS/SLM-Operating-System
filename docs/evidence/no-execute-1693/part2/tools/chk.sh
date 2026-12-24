#!/bin/bash
# chk.sh <boot log> <sha>: the pass rules that a capture can show
f=$1; echo "== $f"; grep -m1 "build 2026" $f; grep -q "($2)" $f && echo "sha ok" || echo "SHA WRONG"
grep -E "secondary CPUs online|total . CPUs active" $f
grep -nE "\[ERROR\]|\[FAIL\]|PANIC|panic|PAGE FAULT|Synchronous|Unhandled|did not report within|not started: CPU|it gets no tasks|TIMEOUT|LOCKDEP" <(tail -n +2 $f) || echo "no bad line"
grep -E "\[WARN\]|WARN" $f; tail -n 2 $f | grep -c "slmos>" | sed 's/^/prompt: /'
