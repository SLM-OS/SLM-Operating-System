#!/bin/bash
# mm-b1s-bundle-test.sh <work dir> - host checks of run-mm-b1s-bench.sh and of
# mm_b1s_bench's decision rule (#1488). No GPU; needs nvcc 12.0.
#
#   1. --prepare accepts the kernels of this tree.
#   2. --prepare refuses (exit 3) a kernel whose SASS is not MANIFEST.json's.
#   3. The board command refuses (exit 2) a bundle with a damaged cubin.
#   4. --decide says MERGE or NO MERGE as its rule does, on made-up times.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
W="${1:?usage: $0 <work dir>}"
RUN=run-mm-b1s-bench.sh
rc=0
mkdir -p "$W" || exit 2
if ! nvcc --version | grep -q 'release 12\.0'; then
    echo "mm-b1s-bundle-test: SKIP: nvcc is not 12.0"
    exit 0
fi
expect() { # <what> <wanted exit> <got exit> [pattern file]
    local ok=ok
    [ "$2" = "$3" ] && { [ $# -lt 5 ] || grep -q -- "$4" "$5"; } || { ok=FAIL; rc=1; }
    echo "mm-b1s-bundle-test: $1: exit $3, $ok"
}

bash "$HERE/$RUN" --prepare "$W/good" > "$W/good.log" 2>&1
expect "prepare" 0 $? "code sections equal to MANIFEST.json" "$W/good.log"

# The same tree with one mask changed in a copy of b1s.
mkdir -p "$W/tree/harness"
cp -r "$HERE/../slm" "$HERE/../oplib-extract.py" "$W/tree/"
cp "$HERE/$RUN" "$HERE/mm_b1s_bench.cu" "$HERE/mm_b1s_check.h" "$HERE/gguf_lite.h" "$W/tree/harness/"
sed -i 's/#define B1S_H1 0x03000300u/#define B1S_H1 0x06000600u/' "$W/tree/slm/slm_mm_b1s.cu"
bash "$W/tree/harness/$RUN" --prepare "$W/other" > "$W/other.log" 2>&1
expect "prepare with other SASS" 3 $? "not the shipped SASS" "$W/other.log"

cp -r "$W/good" "$W/damaged"
printf 'x' >> "$W/damaged/b1s.cubin"
bash "$W/damaged/$RUN" > "$W/damaged.log" 2>&1
expect "run with a damaged cubin" 2 $? "a copied file is damaged" "$W/damaged.log"

nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -ldl "$W/good/mm_b1s_bench.cu" \
    -o "$W/bench" > "$W/build.log" 2>&1 || { cat "$W/build.log"; exit 1; }
times() { # b1s times as a percentage of b1, for the seven shapes in order
    echo "K,N,kernel,run,us"
    for s in 2048,128256 1536,151936 8192,2048 8960,1536 2048,1024 2048,512 1536,256; do
        for r in 0 1 2; do
            echo "$s,b1,$r,$((1000 + r))"
            echo "$s,b1s,$r,$((10 * $1 + r))"
            echo "$s,read,$r,600"
        done
        shift
    done
}
decide() { # <name> <wanted exit> <pattern> <seven percentages>
    local name="$1" want="$2" pat="$3"
    shift 3
    times "$@" > "$W/t.csv"
    "$W/bench" --decide "$W/t.csv" > "$W/t.log" 2>&1
    expect "decide, $name" "$want" $? "$pat" "$W/t.log"
}
decide "faster everywhere" 0 "^DECISION: MERGE, once" 70 80 60 80 90 120 130
decide "one head 3 % faster only" 0 "^DECISION: NO MERGE" 70 97 60 80 90 120 130
decide "one ffn_down slower" 0 "^DECISION: NO MERGE" 70 80 60 110 90 120 130
decide "slower at 1024 only" 0 "raise MM_B1S_MIN_N to 1536" 70 80 60 80 110 120 130
decide "slower at 1024 still merges" 0 "^DECISION: MERGE, once" 70 80 60 80 110 120 130
grep -v ',b1s,' "$W/t.csv" > "$W/part.csv"
"$W/bench" --decide "$W/part.csv" > "$W/t.log" 2>&1
expect "decide, no b1s times" 2 $? "no times for b1s" "$W/t.log"
exit $rc
