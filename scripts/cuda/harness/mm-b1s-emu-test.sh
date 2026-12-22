#!/bin/bash
# mm-b1s-emu-test.sh - host checks of slm_mm_q6k_hmma_b1s (#1488).
#
#   1. mm_b1s_emu_test on scripts/cuda/slm/slm_mm_b1s.cu: every case of
#      mm_b1s_check.h, lane by lane, must pass.
#   2. Five mutants of the source must fail:
#        shift    no 16-bit shift for a block that starts 2 bytes off a word
#        bits     the high bits of groups 2 and 3 taken one bit too far
#        column   x given to the wrong sub-block's column
#        wait     the cp.async wait comes after the weights are read
#        clamp    rows past N read past W (a fault on the guard page, exit 139)
#   3. With nvcc, the cubin is launchable by SLM-OS (oplib-extract.py's rules),
#      reads nothing below the arguments in cbuf 0 except the two words every
#      kernel reads, and has no control barrier, because the launch gives none.
#   4. With nvcc 12.0, the board bundle (mm-b1s-bundle-test.sh).
#
# Exit 0 when all of the above hold.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../slm/slm_mm_b1s.cu"
WORK="$(mktemp -d -t mm-b1s-emu-XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
CXX="${CXX:-g++}"
FLAGS=(-O2 -std=c++17 -fopenmp -Wall -Wextra -Wno-unknown-pragmas -Wno-unused-function -I"$HERE")
rc=0

build() { # <kernel source> <binary>
    "$CXX" "${FLAGS[@]}" -I"$(dirname "$1")" -DB1S_KERNEL_SRC="\"$(basename "$1")\"" \
        "$HERE/mm_b1s_emu_test.cpp" -o "$2"
}

build "$SRC" "$WORK/emu" || exit 2
if "$WORK/emu" > "$WORK/log"; then
    echo "mm-b1s-emu-test: source PASS ($(tail -1 "$WORK/log"))"
else
    grep -E 'FAIL|gqa_emu:|failed' "$WORK/log"
    echo "mm-b1s-emu-test: source FAIL"
    rc=1
fi

mutant() { # <name> <sed expression>
    mkdir -p "$WORK/$1"
    sed "$2" "$SRC" > "$WORK/$1/slm_mm_b1s.cu"
    if cmp -s "$SRC" "$WORK/$1/slm_mm_b1s.cu"; then
        echo "mm-b1s-emu-test: mutant $1 did not change the source"
        rc=1
        return
    fi
    build "$WORK/$1/slm_mm_b1s.cu" "$WORK/$1/emu" || { rc=1; return; }
    # In a subshell with its own stderr, so that a mutant that faults on the
    # guard page does not print the shell's crash message.
    (ulimit -c 0; "$WORK/$1/emu" > "$WORK/$1/log" 2>&1; exit $?) 2> /dev/null
    local st=$?
    if [ $st = 0 ]; then
        echo "mm-b1s-emu-test: mutant $1 passed the checks (must fail)"
        rc=1
    else
        echo "mm-b1s-emu-test: mutant $1 fails as it must: exit $st, $(grep -c FAIL "$WORK/$1/log") failing checks"
    fi
}
mutant shift 's/sh0 = (lead0 & 2u) << 3/sh0 = 0u/'
mutant bits 's/#define B1S_H1 0x03000300u/#define B1S_H1 0x06000600u/'
mutant column 's/(((c >> 1) ^ gr) & 1) == 0/(((c >> 1) ^ gr) \& 1) == 1/'
mutant wait 's/^        b1s_cp_wait();$/        gq_cp_commit();/; s/^        b1s_syncwarp();$/        gq_cp_wait0();/'
mutant clamp 's/(uint32_t)(r < N ? r : N - 1)/(uint32_t)r/'

if command -v nvcc > /dev/null; then
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$SRC" -o "$WORK/b1s.cubin" || exit 2
    python3 - "$HERE" "$WORK/b1s.cubin" <<'EOF' || rc=1
import importlib.util
import re
import subprocess
import sys

here, cubin = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", here + "/../oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
kernels = ox.read_kernels(cubin)
assert set(kernels) == {"slm_mm_q6k_hmma_b1s"}, sorted(kernels)
k = kernels["slm_mm_q6k_hmma_b1s"]
hmma, stack = ox.count_instr(cubin, k["mangled"])
problems = list(k["problems"])
if stack:
    problems.append(f"{stack} stack or absolute-call instructions")
if not hmma:
    problems.append("no HMMA instruction")
sass = subprocess.run(["nvdisasm", "-c", cubin], capture_output=True, text=True, check=True).stdout
low = {int(m, 16) for m in re.findall(r"c\[0x0\]\[(0x[0-9a-f]+)\]", sass)}
low = sorted(o for o in low if o < 0x160 and o not in (0x28, 0x118))
if low:
    problems.append("reads cbuf 0 below the arguments at " + ", ".join(map(hex, low)))
if re.search(r"\bBAR\.", sass):
    problems.append("has a control barrier, but slm_prog.c launches it with barrier count 0")
print(f"mm-b1s-emu-test: sm_87 cubin: regs {k['regs']} smem {k['smem']} code {len(k['code'])} B "
      f"HMMA {hmma}: " + ("ok" if not problems else "PROBLEM " + "; ".join(problems)))
sys.exit(1 if problems else 0)
EOF
    bash "$HERE/mm-b1s-bundle-test.sh" "$WORK/bundle" || rc=1
fi
echo "mm-b1s-emu-test: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
