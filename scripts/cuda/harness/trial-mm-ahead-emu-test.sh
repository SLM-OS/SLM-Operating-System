#!/bin/bash
# trial-mm-ahead-emu-test.sh - host checks of trial_mm_ahead.cu (#1166): all
# five kernels on every Q4_K case of mm_bs16_check.h, in lockstep and serialised
# both ways, with the asynchronous copies landing early and late; then mutants
# that must fail. Each mutant runs on a case where the mutation matters, and a
# run in which no case ran is an error. Exit 0 when all of that holds.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$(mktemp -d -t mm-ahead-emu-XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
rc=0
build() { # <source dir> <binary>
    g++ -O2 -std=c++17 -fopenmp -fno-strict-aliasing -Wall -Wextra -Wno-unknown-pragmas \
        -Wno-unused-function -DAHEAD_SRC="\"$1/trial_mm_ahead.cu\"" -I"$HERE" \
        "$HERE/trial_mm_ahead_emu.cpp" -o "$2"
}
build "$HERE" "$WORK/emu" || exit 2
pids=()
for v in "0 15" "1 15" "2 15" "1 16" "2 16"; do
    # shellcheck disable=SC2086
    set -- $v
    "$WORK/emu" --ahead "$1" --rows "$2" > "$WORK/log-$1-$2" 2>&1 &
    pids+=("$! $1-$2")
done
for p in "${pids[@]}"; do
    if wait "${p% *}"; then st=PASS; else st=FAIL; rc=1; grep -E "FAIL|gqa_emu" "$WORK/log-${p#* }" | head; fi
    echo "source, ahead-rows ${p#* }: $st ($(tail -1 "$WORK/log-${p#* }"))"
done

mutant() { # <name> <sed command> <ahead> <rows> <case filter>
    local d="$WORK/$1-$3-$4"
    mkdir -p "$d"
    sed -E "$2" "$HERE/trial_mm_ahead.cu" > "$d/trial_mm_ahead.cu"
    cmp -s "$HERE/trial_mm_ahead.cu" "$d/trial_mm_ahead.cu" && { echo "mutant $1: source unchanged"; rc=1; return; }
    build "$d" "$d/emu" 2> "$d/build" || { cat "$d/build"; echo "mutant $1 does not build"; rc=1; return; }
    (ulimit -c 0; "$d/emu" --ahead "$3" --rows "$4" --only "$5" > "$d/log" 2>&1; exit $?) 2> /dev/null
    local st=$? bad
    bad=$(grep -c ': FAIL$' "$d/log")
    if { [ $st = 1 ] && [ "$bad" -gt 0 ]; } || [ $st = 139 ] || [ $st = 4 ]; then
        echo "mutant $1 (ahead $3, rows $4) fails as it must: exit $st, $bad checks ($5)"
    else
        echo "mutant $1 (ahead $3, rows $4): exit $st, $bad checks failed ($5), must fail"
        rc=1
    fi
}
C="K 768 N 40 B 64"
for a in 1 2; do
    for r in 15 16; do
        mutant barrier '/^        pa_sync\(\);/d' $a $r "$C"
        mutant wait 's/AHEAD > 0 \? AHEAD - 1 : 0/AHEAD/' $a $r "$C"
        mutant slot 's/np, ahead, lane, w\)/np, slot, lane, w)/' $a $r "$C"
        mutant header 's/sm->h\[\(p >> 2\) & 1\]/sm->h[0]/' $a $r "$C"
        mutant permute 's/0x4342/0x4243/' $a $r "$C"
        mutant lastrow 's/base \+ wr < N/base + wr <= N/' $a $r 'K 768 N 8 '
    done
    mutant ones 's/0u : PA_ONE2/0u : 0u/' $a 15 "$C"
    mutant lastmeans 's/np \+ \(R16 \? 1 : 0\)/np/' $a 16 "$C"
    mutant meanset 's/sm->s\[b & 1\]\[w\]/sm->s[0][w]/' $a 16 "$C"
done
mutant ring 's/AHEAD == 0 \? 2/AHEAD == 0 ? 1/' 0 15 "$C"
echo "trial-mm-ahead-emu-test: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
