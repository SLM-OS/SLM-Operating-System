#!/bin/bash
# gqa-emu-test.sh - host checks of the HMMA GQA kernels (#1167).
#
#   1. gqa_emu_test on scripts/cuda/slm/slm_gqa_hmma.cu: every case of
#      gqa_check.h, lane by lane, must pass (--quick: KV up to 600 only).
#   2. Mutants of the source must fail, which shows the checks can see each
#      class of defect. Four run on the head dim 128 and on the 64 shapes:
#        mask     the causal mask lets in one position too many
#        block    a 16-position block one past a row's limit skips the mask
#        barrier  no barrier before a K/V stage is refilled (seen with cp.async
#                 landing at issue)
#        wait     no cp.async wait before a stage is read (seen with cp.async
#                 landing at the wait)
#      and four touch what only the head dim 64 kernels have (#1488):
#        scale    head dim 128's 1/sqrt(hd) in the scores
#        slice    the second 16 dims of a 32-dim decode slice read as the first
#        pfrow    prefill tile rows of 16 chunks where hd 64 has 8
#        dshape   the decode tile's row limit halved (a full tile is not run)
#   3. With nvcc, the cubin passes gqa-sass-check.py (launchable by SLM-OS).
#
# Usage: gqa-emu-test.sh [--quick]. Exit 0 when all of the above hold.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../slm/slm_gqa_hmma.cu"
WORK="$(mktemp -d -t gqa-emu-XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
QUICK=""
[ "${1:-}" = --quick ] && QUICK=--quick
CXX="${CXX:-g++}"
FLAGS=(-O2 -std=c++17 -fopenmp -Wall -Wextra -Wno-unknown-pragmas -Wno-unused-function -I"$HERE")
rc=0

build() { # <kernel source> <binary>
    "$CXX" "${FLAGS[@]}" -I"$(dirname "$1")" -DGQA_KERNEL_SRC="\"$(basename "$1")\"" \
        "$HERE/gqa_emu_test.cpp" -o "$2"
}

echo "== gqa_emu_test (source as is; head dims 128 and 64 side by side)"
build "$SRC" "$WORK/emu" || exit 2
"$WORK/emu" $QUICK --hd 64 > "$WORK/hd64.log" 2>&1 &
pid64=$!
"$WORK/emu" $QUICK --hd 128
rc128=$?
wait "$pid64"
rc64=$?
cat "$WORK/hd64.log"
if [ "$rc128" = 0 ] && [ "$rc64" = 0 ]; then
    echo "gqa-emu-test: source PASS"
else
    echo "gqa-emu-test: source FAIL (exit $rc128 at head dim 128, $rc64 at 64)"
    rc=1
fi

mutant() { # <name> <sed expression> <case filter> <head dim>
    mkdir -p "$WORK/$1"
    sed "$2" "$SRC" > "$WORK/$1/slm_gqa_hmma.cu"
    if cmp -s "$SRC" "$WORK/$1/slm_gqa_hmma.cu"; then
        echo "gqa-emu-test: mutant $1 did not change the source"
        rc=1
        return
    fi
    build "$WORK/$1/slm_gqa_hmma.cu" "$WORK/$1/emu" || { rc=1; return; }
    if "$WORK/$1/emu" --quick --hd "$4" --only "$3" > "$WORK/$1/log" 2>&1; then
        echo "gqa-emu-test: mutant $1 passed the checks (must fail)"
        rc=1
    else
        echo "gqa-emu-test: mutant $1 fails as it must: $(grep -c FAIL "$WORK/$1/log") failing checks; $(grep -m1 -E 'FAIL|gqa_emu:' "$WORK/$1/log" | cut -c1-110)"
    fi
}
echo "== mutants"
for hd in 128 64; do
    # Two rows: with one, every M row has the loop's own limit and the mask
    # decides nothing.
    mutant "mask$hd" 's/t < lim\[e >> 1\]/t <= lim[e >> 1]/' "opcheck rows 2" "$hd"
    mutant "block$hd" 's/t0 + 16 <= tmin/t0 + 16 <= tmin + 1/' "rows 2 pos 30,50" "$hd"
    mutant "barrier$hd" '/everyone is done with stage st before it is refilled/d' \
        "kv 512 rows 64" "$hd"
    mutant "wait$hd" 's/^            gq_cp_wait1();$//' "kv 512 rows 64" "$hd"
done
mutant scale 's/0\.18033688011112043f/0.12751743074602467f/' "kv 17 rows 1" 64
mutant slice 's/ + 16 \* j + 8 \* ch/ + 8 * ch/' "kv 17 rows 1" 64
mutant pfrow 's/e >> (HD == 64 ? 3 : 4)/e >> 4/' "kv 17 rows 1" 64
mutant dshape 's/M > 8 \* NR/M > 4 * NR/' "opcheck rows 1" 64

if command -v nvcc > /dev/null; then
    echo "== sm_87 cubin"
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$SRC" -o "$WORK/gqa.cubin" || exit 2
    python3 "$HERE/gqa-sass-check.py" "$WORK/gqa.cubin" || rc=1
fi
echo "gqa-emu-test: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
