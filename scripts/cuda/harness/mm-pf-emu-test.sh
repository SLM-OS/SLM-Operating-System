#!/bin/bash
# mm-pf-emu-test.sh - host checks of the prefill matmuls for prompt steps of 2 rows
# and up, or 9 and up for N > 2048 (#1744, scripts/cuda/slm/slm_mm_pf.cu).
#
#   1. mm_pf_emu_test: every case, lane by lane, must pass.
#   2. Mutants of the source must fail, each on cases picked so that the mutation
#      matters. A mutant run in which no case ran is an error, not a pass.
#      Both formats:
#        rescale   the accumulators keep the old unit at a block boundary
#        zero      a block of scale 0 has no unit of its own
#        barrier   no barrier between a pass's writes and its reads
#        wait      a pass does not wait for its copies
#        slot      copies go into the slot of the pass that is running
#        xgroup    every CTA reads the first group of x rows
#        xfirst    the swapped grid is read as if it was not
#        lastrow   the row past N counts as valid
#        lastx     x rows past B are loaded
#        permute   weights 2 and 3 of a word change places
#      q4k:
#        carry     the scale takes a seventh bit from its neighbour
#        offset    row r0's offset is dropped
#        lastoff   the last block's offsets are not applied
#        header    one set of block headers instead of two
#      q6k:
#        centre    weights are n - 31, not n - 32
#        misalign  a block that starts at 2 mod 4 is read as if it did not
#        half      both half blocks share one slot of weights
#        sign      the int8 scale loses its sign
#   3. With nvcc, the cubin is launchable by SLM-OS (oplib-extract.py's rules),
#      has slm_mm_bs16.cu's cbuf ABI, reads nothing below the arguments in cbuf 0
#      but the words that every kernel reads, uses no stack, and leaves room for two CTAs per
#      SM: at most 128 registers for 8 warps and 168 for 6 (65536 per SM).
#
# Usage: mm-pf-emu-test.sh [--mutants] (skips step 1). Exit 0 when all hold.
# JOBS (default 2) is how many emulations run at a time.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../slm/slm_mm_pf.cu"
WORK="$(mktemp -d -t mm-pf-emu-XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
JOBS="${JOBS:-2}"
CXX="${CXX:-g++}"
FLAGS=(-O2 -std=c++17 -fopenmp -fno-strict-aliasing -Wall -Wextra -Wno-unknown-pragmas
       -Wno-unused-function -I"$HERE")
export OMP_NUM_THREADS=1
rc=0

build() { # <kernel source> <binary>
    "$CXX" "${FLAGS[@]}" -I"$(dirname "$1")" -DPF_KERNEL_SRC="\"$1\"" "$HERE/mm_pf_emu_test.cpp" -o "$2"
}
throttle() { while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done; }

if [ "${1:-}" != --mutants ]; then
    build "$SRC" "$WORK/emu" || exit 2
    PARTS=8
    for ((i = 0; i < PARTS; i++)); do
        throttle
        ("$WORK/emu" --part $i/$PARTS > "$WORK/part$i.log" 2>&1; echo $? > "$WORK/part$i.rc") &
    done
    wait
    for ((i = 0; i < PARTS; i++)); do
        if [ "$(cat "$WORK/part$i.rc")" != 0 ]; then
            grep -E 'FAIL|emu:|failed' "$WORK/part$i.log"
            rc=1
        fi
    done
    echo "mm-pf-emu-test: source $([ $rc = 0 ] && echo PASS || echo FAIL)" \
         "($(cat "$WORK"/part*.log | grep -c ': PASS$') checks passed)"
fi

mutant() { # <format> <name> <sed command> <case filter>
    local id="$1-$2" dir="$WORK/$1-$2" st bad ran
    mkdir -p "$dir"
    # Only inside this format's functions; zero changes pf_unit, which both use.
    local in="/^B16_FN .*pf_${1%k}/,/^}/"
    [ "$2" = zero ] && in='1,$'
    sed -E "$in { $3
}" "$SRC" > "$dir/slm_mm_pf.cu"
    if cmp -s "$SRC" "$dir/slm_mm_pf.cu"; then
        echo "mm-pf-emu-test: PROBLEM mutant $id did not change the source"
        return
    fi
    build "$dir/slm_mm_pf.cu" "$dir/emu" 2> "$dir/build.log" || {
        cat "$dir/build.log"; echo "mm-pf-emu-test: PROBLEM mutant $id does not build"; return; }
    # In a subshell with its own stderr: a mutant may fault on the guard page.
    (ulimit -c 0; "$dir/emu" --only "$4" > "$dir/log" 2>&1; exit $?) 2> /dev/null
    st=$?
    bad=$(grep -c ': FAIL$' "$dir/log")
    ran=$(grep -cE ': (FAIL|PASS)$' "$dir/log")
    if [ $st = 1 ] && [ "$bad" -gt 0 ]; then
        echo "mm-pf-emu-test: mutant $id fails as it must: $bad of $ran checks ($4)"
    elif [ $st = 139 ]; then
        echo "mm-pf-emu-test: mutant $id fails as it must: fault on a guard page ($4)"
    else
        echo "mm-pf-emu-test: PROBLEM mutant $id: exit $st, $bad of $ran checks failed ($4), must fail"
    fi
}

go() { throttle; mutant "$@" > "$WORK/$1-$2.out" 2>&1 & }

for f in q4k q6k; do
    C="$f K 768 N 40 B 65"
    X="$f K 768 N 40 B 129"
    if [ $f = q4k ]; then
        rescale='s/u0 \* i0, u1 \* i1, i0, i1/1.0f, 1.0f, i0, i1/'
        lastrow='s/wrow < N/wrow <= N/' last="q4k K 256 N 15 "
        lastx='s/S\.bat \+ 8 \* t < B/S.bat + 8 * t < B + 8/'
        go q4k carry 's/b16_q4_scale\(h0\.w1, h0\.w3, 2 \* j \+ hi\)/(64 + b16_q4_scale(h0.w1, h0.w3, 2 * j + hi))/' "$C"
        go q4k offset 's/float o0 = -32\.0f/float o0 = 0.0f/' "$C"
        go q4k lastoff 's/if \(p > 0\)/if (p > 0 \&\& p < np)/' "$C"
        go q4k header 's/sm->h\[\(p >> 2\) & 1\]/sm->h[0]/' "$C"
    else
        rescale='s/r0 = u0 \* pf_rcp\(v0\), r1 = u1 \* pf_rcp\(v1\)/r0 = 1.0f, r1 = 1.0f/'
        lastrow='s/S\.base \+ r < N/S.base + r <= N/' last="q6k K 256 N 15 "
        lastx='s/S\.bat \+ 8 \* xt < B/S.bat + 8 * xt < B + 8/'
        go q6k centre 's/PF_M32/0x801F801Fu/g' "$C"
        go q6k misalign 's/r\.mis = \(a & 2u\) \* 8u/r.mis = 0/' "$C"
        go q6k half 's/sm->w\[(\(p >> 1\) & 1|h)\]/sm->w[0]/g' "$C"
        go q6k sign 's/\(int8_t\)/(uint8_t)/g' "$C"
    fi
    go $f rescale "$rescale" "$C"
    # The name gives slm_mm_bs16.cu's warp count: 8 for q4k, 4 for q6k at N = 64.
    go $f zero 's/d == 0\.0f \? [^:]*: d \*/d */' \
        "$f K 1536 N 64 B 72 nw $([ $f = q4k ] && echo 8 || echo 4) plain f32 zero"
    go $f barrier '/b16_sync\(\);/d' "$C"
    go $f wait '/b16_wait1\(\);/d' "$C"
    go $f slot 's/np, ahead, lane, w, nw\)/np, slot, lane, w, nw)/' "$C"
    go $f xgroup 's/S\.bat = b0 \+/S.bat = 0 * b0 +/' "$X"
    go $f xfirst 's/\(flags & SLM_PF_XFIRST\)/0/g' "$f K 512 N 119 B 130"
    go $f lastrow "$lastrow" "$last"
    go $f lastx "$lastx" "$C"
    go $f permute 's/0x4342/0x4243/' "$C"
done
wait
cat "$WORK"/*.out
grep -q PROBLEM "$WORK"/*.out && rc=1

if command -v nvcc > /dev/null; then
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$SRC" -o "$WORK/pf.cubin" || exit 2
    python3 - "$HERE" "$WORK/pf.cubin" <<'PY' || rc=1
import importlib.util
import re
import subprocess
import sys

here, cubin = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", here + "/../oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
kernels = ox.read_kernels(cubin)
limit = {"slm_mm_q4k_hmma_pf8": 128, "slm_mm_q6k_hmma_pf8": 128,
         "slm_mm_q4k_hmma_pf16": 168, "slm_mm_q6k_hmma_pf16": 168}
assert set(kernels) == set(limit), sorted(kernels)
sass = subprocess.run(["nvdisasm", "-c", cubin], capture_output=True, text=True, check=True).stdout
low = {int(m, 16) for m in re.findall(r"c\[0x0\]\[(0x[0-9a-f]+)\]", sass)}
low = sorted(o for o in low if o < 0x160 and o not in (0x28, 0x118))
bad = 0
for name in sorted(kernels):
    k = kernels[name]
    hmma, stack = ox.count_instr(cubin, k["mangled"])
    problems = list(k["problems"])
    if stack:
        problems.append(f"{stack} stack or absolute-call instructions")
    if not hmma:
        problems.append("no HMMA instruction")
    if low:
        problems.append("reads cbuf 0 below the arguments at " + ", ".join(map(hex, low)))
    offs = [k["param_base"] + off for _, off, _ in k["params"]]
    if offs != [0x160, 0x168, 0x170, 0x178, 0x180, 0x184, 0x188, 0x18C]:
        problems.append("cbuf ABI " + ", ".join(map(hex, offs)))
    if (k["regs"] + 7) // 8 * 8 > limit[name]:
        problems.append(f"more than {limit[name]} registers: one CTA per SM, not two")
    print(f"mm-pf-emu-test: sm_87 {name}: regs {k['regs']} code {len(k['code'])} B HMMA {hmma}: "
          + ("ok" if not problems else "PROBLEM " + "; ".join(problems)))
    bad += bool(problems)
sys.exit(1 if bad else 0)
PY
else
    echo "mm-pf-emu-test: no nvcc, cubin not checked"
fi
echo "mm-pf-emu-test: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
