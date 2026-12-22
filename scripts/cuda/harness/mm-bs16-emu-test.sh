#!/bin/bash
# mm-bs16-emu-test.sh - host checks of the 16-row prefill matmuls (#1166).
#
#   1. mm_bs16_emu_test on scripts/cuda/slm/slm_mm_bs16.cu: every case of
#      mm_bs16_check.h, lane by lane, must pass, and slm_mm_bs.cu's too.
#   2. Mutants of the source must fail, 15 for q4k (slm_mm_q4k_hmma_ahead) and 13
#      for q6k (slm_mm_q6k_hmma_bs16), each on cases picked so that the mutation
#      matters. Both:
#        sum       a batch gets its neighbour's sub-block sum
#        lo        the sum is a single FP16, without its low part
#        floor     the low part at the scale of the mean, as first committed
#                  (ab659873): on small x, on one small row among plain ones, and
#                  for q6k on small x of one sign (a Q4_K output is so much larger
#                  there that the lost part stays within the pass rule)
#        offset    row r0's offset is dropped
#        row15     tile row 15 reads the weights of row 14
#        lastrow   the row past N counts as valid
#        sumset    one set of sums instead of two
#        barrier   no barrier between a pass's writes and its reads
#        subblock  a sum lands in the wrong sub-block
#      q4k, the copies issued ahead:
#        wait      a pass does not wait for its copies
#        slot      they go into the slot of the pass that is running
#        header    one set of block headers instead of two
#        permute   weights 2 and 3 of a word change places
#        lastoff   the last block's offsets are not applied
#      q6k, 4 to 8 warps:
#        ctarows   CTAs step by 8 warps when the launch has 6 (N = 1536)
#        xtiles    x tiles 6 and 7 are not loaded when there are 6 warps
#      A mutant run in which no case ran is an error, not a pass: a filter that
#      matches nothing, or only cases the mutation leaves alone, proves nothing.
#   3. With nvcc, the cubin is launchable by SLM-OS (oplib-extract.py's rules),
#      has slm_mm_bs.cu's cbuf ABI, reads nothing below the arguments in cbuf 0
#      except the two words every kernel reads, and takes at most 128 registers,
#      so that two CTAs of 8 warps fit on an SM.
#
# Usage: mm-bs16-emu-test.sh [--full] (adds the models' shapes, minutes).
# Exit 0 when all of the above hold.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../slm/slm_mm_bs16.cu"
WORK="$(mktemp -d -t mm-bs16-emu-XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
FULL=()
[ "${1:-}" = --full ] && FULL=(--full)
CXX="${CXX:-g++}"
FLAGS=(-O2 -std=c++17 -fopenmp -fno-strict-aliasing -Wall -Wextra -Wno-unknown-pragmas
       -Wno-unused-function -I"$HERE")
rc=0

build() { # <kernel source> <binary>
    "$CXX" "${FLAGS[@]}" -I"$(dirname "$1")" -DBS16_KERNEL_SRC="\"$(basename "$1")\"" \
        "$HERE/mm_bs16_emu_test.cpp" -o "$2"
}

build "$SRC" "$WORK/emu" || exit 2
if "$WORK/emu" "${FULL[@]}" > "$WORK/log" 2>&1; then
    echo "mm-bs16-emu-test: source PASS ($(tail -1 "$WORK/log"))"
else
    grep -E 'FAIL|gqa_emu:|failed' "$WORK/log"
    echo "mm-bs16-emu-test: source FAIL"
    rc=1
fi
[ -n "${EMU_LOG:-}" ] && cp "$WORK/log" "$EMU_LOG"

mutant() { # <format> <name> <sed command> <case filter>
    local id="$1-$2" dir="$WORK/$1-$2"
    mkdir -p "$dir"
    # Only inside this format's functions; lo and floor change the shared split.
    local in="/^B16_FN void b16_${1%k}/,/^}/"
    case $2 in lo | floor*) in='1,$' ;; esac
    sed -E "$in { $3
}" "$SRC" > "$dir/slm_mm_bs16.cu"
    if cmp -s "$SRC" "$dir/slm_mm_bs16.cu"; then
        echo "mm-bs16-emu-test: mutant $id did not change the source"
        rc=1
        return
    fi
    build "$dir/slm_mm_bs16.cu" "$dir/emu" 2> "$dir/build.log" || {
        cat "$dir/build.log"; echo "mm-bs16-emu-test: mutant $id does not build"; rc=1; return; }
    # In a subshell with its own stderr: a mutant may fault on the guard page.
    (ulimit -c 0; "$dir/emu" --bs16-only --only "$4" > "$dir/log" 2>&1; exit $?) 2> /dev/null
    local st=$? bad ran
    bad=$(grep -c ': FAIL$' "$dir/log")
    ran=$(grep -cE ': (FAIL|PASS)$' "$dir/log")
    if [ $st = 1 ] && [ "$bad" -gt 0 ]; then
        echo "mm-bs16-emu-test: mutant $id fails as it must: $bad of $ran checks ($4)"
    elif [ $st = 139 ]; then
        echo "mm-bs16-emu-test: mutant $id fails as it must: fault on a guard page ($4)"
    else
        echo "mm-bs16-emu-test: mutant $id: exit $st, $bad of $ran checks failed ($4), must fail"
        rc=1
    fi
}

for f in q4k q6k; do
    C="$f K 768 N 40 B 64"
    if [ $f = q4k ]; then
        nw=8 small="2e-4 mix" last="q4k K 768 N 8 "
        sum='s/b16_split\(g \? m0\[1\] : m0\[0\]\)/b16_split(m0[0])/'
        sub='s/\[2 \* c \+ g\]\[j\]/[2 * c + g][j ^ 1]/'
        row15='s/S\.aw \? wrow : 0/S.aw ? wrow - (lane >> 1 == 15) : 0/'
        lastrow='s/wrow < N/wrow <= N/'
        sumset='s/\*d = sm->s\[bset\]/*d = sm->s[0]/'
        mutant q4k wait '/b16_wait1\(\);/d' "$C"
        mutant q4k slot 's/np, ahead, lane, w\)/np, slot, lane, w)/' "$C"
        mutant q4k header 's/sm->h\[\(p >> 2\) & 1\]/sm->h[0]/' "$C"
        mutant q4k permute 's/0x4342/0x4243/' "$C"
        mutant q4k lastoff 's/j == 0 && p > 0/j == 0 \&\& p > 0 \&\& p < np/' "$C"
    else
        nw=4 small="2e-4 pos mix" last="q6k K 512 N 1530 B 64 nw 6"
        sum='s/b16_split\(hi4 \? m\[1\] : m\[0\]\)/b16_split(m[0])/'
        sub='s/sb = ht \+ 2 \* \(gr & 3\)/sb = (ht ^ 1) + 2 * (gr \& 3)/'
        row15='s/has1 \? \(size_t\)r1 : 0/has1 ? (size_t)(r1 - (gr == 7)) : 0/'
        lastrow='s/has1 = r1 < N/has1 = r1 <= N/'
        sumset='/bset \^= 1;/d'
        mutant q6k ctarows 's/cta \* nw \+ w/cta * 8 + w/' "q6k K 512 N 1536 B 64 nw 6"
        mutant q6k xtiles 's/t1 = w \+ nw/t1 = w + 8/' "q6k K 512 N 1536 B 64 nw 6"
    fi
    mutant $f sum "$sum" "$C"
    mutant $f lo 's/return hi \| \(slm_f2h\(.*\) << 16\);/return hi;/' \
        "$f K 1536 N 64 B 64 nw $nw spike"
    for x in $small; do
        mutant $f "floor-$x" \
            's/^#define B16_LO 2048.0f/#define B16_LO 1.0f/; s/m0 << 4, m1 << 4,/p0, p1,/' \
            "$f K 768 N 64 B 64 nw $nw $x"
    done
    mutant $f offset 's/float o0 = -/float o0 = -0.0f * /' "$C"
    mutant $f row15 "$row15" "$C"
    mutant $f lastrow "$lastrow" "$last"
    mutant $f sumset "$sumset" "$C"
    mutant $f barrier '/b16_sync\(\);/d' "$C"
    mutant $f subblock "$sub" "$C"
done

if command -v nvcc > /dev/null; then
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$SRC" -o "$WORK/bs16.cubin" || exit 2
    python3 - "$HERE" "$WORK/bs16.cubin" <<'PY' || rc=1
import importlib.util
import re
import subprocess
import sys

here, cubin = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", here + "/../oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
kernels = ox.read_kernels(cubin)
want = {"slm_mm_q4k_hmma_ahead", "slm_mm_q6k_hmma_bs16"}
assert set(kernels) == want, sorted(kernels)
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
    if k["regs"] > 128:
        problems.append("more than 128 registers: one CTA of 8 warps per SM, not two")
    print(f"mm-bs16-emu-test: sm_87 {name}: regs {k['regs']} smem {k['smem']} "
          f"code {len(k['code'])} B HMMA {hmma}: "
          + ("ok" if not problems else "PROBLEM " + "; ".join(problems)))
    bad += bool(problems)
sys.exit(1 if bad else 0)
PY
else
    echo "mm-bs16-emu-test: no nvcc, cubin not checked"
fi
echo "mm-bs16-emu-test: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
