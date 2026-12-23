#!/bin/bash
# run-gqa-bench.sh - HMMA GQA against slm_gqa_w8 on the board, JetPack
# (#1167, #1488).
#
# On the development host, with the pinned nvcc 12.0:
#   run-gqa-bench.sh --prepare <dir>
# fills <dir> with everything the board needs: this script, the benchmark's
# source, and the kernels as cubins from nvcc 12.0. It stops unless the code of
# every shipped kernel equals scripts/cuda/slm/MANIFEST.json, so the board times
# the SASS that SLM-OS runs, not what the board's own nvcc would make of the
# source. Copy <dir> to the board and run, as root:
#   bash <dir>/run-gqa-bench.sh [llama|qwen]     (default llama)
# Only the CUDA toolkit in /usr/local/cuda is needed there; it compiles the
# benchmark, not the kernels. No power mode or clock is changed: both are read
# before and after, and the benchmark reads the clocks around every point.
#
# Every run writes to a new directory, <dir>/logs/<shape>-<UTC time>/:
#   env.log        toolkit, power mode, clocks and temperatures before
#   build.log      nvcc of gqa_bench
#   checks.log     every gqa_check.h case, exact reference
#   mutant.log     the same checks on a mask-off-by-one mutant (must fail)
#   timing.log     timing (gqa_bench_raw.csv holds every launch)
#   env-after.log  clocks and temperatures after
#   memcheck-*.log compute-sanitizer memcheck over the kv 2048 and the kv 4096
#                  checks, only with MEMCHECK_TIMEOUT=<seconds, each> set
#   summary.log    the lines this script prints
# Exit 0 when the checks pass, the mutant fails and the timing finished.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "${1:-}" = --prepare ]; then
    OUT="${2:?usage: $0 --prepare <dir>}"
    set -e
    ver="$(nvcc --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    [ "$ver" = 12.0 ] || { echo "nvcc is CUDA $ver, the operator library is pinned to 12.0"; exit 3; }
    mkdir -p "$OUT"
    SLM="$HERE/../slm"
    NV=(nvcc -arch=sm_87 -O3 --cubin -I"$SLM")
    "${NV[@]}" "$SLM/slm_ops.cu" -o "$OUT/ops.cubin"
    "${NV[@]}" "$SLM/slm_gqa_hmma.cu" -o "$OUT/hmma.cubin"
    "${NV[@]}" -DGQA_P16_VARIANTS "$SLM/slm_gqa_hmma.cu" -o "$OUT/variants.cubin"
    # The mutant's causal mask lets in one position too many.
    TMP="$(mktemp -d)"
    trap 'rm -rf "$TMP"' EXIT
    sed 's/t < lim\[e >> 1\]/t <= lim[e >> 1]/' "$SLM/slm_gqa_hmma.cu" > "$TMP/slm_gqa_hmma.cu"
    if cmp -s "$SLM/slm_gqa_hmma.cu" "$TMP/slm_gqa_hmma.cu"; then
        echo "mutant: sed changed nothing"
        exit 1
    fi
    "${NV[@]}" -DGQA_P16_VARIANTS "$TMP/slm_gqa_hmma.cu" -o "$OUT/mutant.cubin"
    need=(--need slm_gqa_w8 --need slm_gqa_hmma_dec --need slm_gqa_hmma_pf
          --need slm_gqa_hmma_dec_hd64 --need slm_gqa_hmma_pf_hd64)
    python3 "$HERE/cubin-manifest-check.py" "${need[@]}" --list "$OUT/kernels.txt" \
        "$OUT/ops.cubin" "$OUT/hmma.cubin" --extra "$OUT/variants.cubin" > "$OUT/manifest-check.txt" ||
        { cat "$OUT/manifest-check.txt"; exit 1; }
    python3 "$HERE/cubin-manifest-check.py" --need slm_gqa_w8 --list "$OUT/kernels-mutant.txt" \
        "$OUT/ops.cubin" --extra "$OUT/mutant.cubin" > /dev/null
    python3 "$HERE/gqa-sass-check.py" "$OUT/hmma.cubin" > "$OUT/sass.txt"
    cp "$HERE/run-gqa-bench.sh" "$HERE/gqa_bench.cu" "$HERE/gqa_check.h" "$HERE/gguf_lite.h" "$OUT/"
    # Compile it where it was put, so a file left out stops here, not on the board.
    (cd "$OUT" && nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -lcuda gqa_bench.cu \
        -o "$TMP/gqa_bench")
    git -C "$HERE" log -1 --format='source: %H' > "$OUT/SOURCE"
    git -C "$HERE" status --porcelain -- .. >> "$OUT/SOURCE"
    (cd "$OUT" && sha256sum -- *.cubin *.cu *.h *.txt SOURCE run-gqa-bench.sh > SHA256SUMS)
    grep -E "gqa.*matches|cubin-manifest-check" "$OUT/manifest-check.txt"
    echo "prepared $OUT:"
    cat "$OUT/SOURCE"
    ls -l "$OUT"
    exit 0
fi

SHAPE=${1:-llama}
case $SHAPE in qwen|llama) ;; *) echo "usage: $0 [llama|qwen] | --prepare <dir>" >&2; exit 2 ;; esac
cd "$HERE" || exit 2
[ -f kernels.txt ] || { echo "no kernels.txt here: run --prepare on the host first"; exit 2; }
sha256sum -c --quiet SHA256SUMS || { echo "a copied file is damaged"; exit 2; }
export PATH=/usr/local/cuda/bin:$PATH
LOG="logs/$SHAPE-$(date -u +%Y%m%dT%H%M%SZ)"
mkdir -p logs && mkdir "$LOG" || exit 2
say() { echo "$*" | tee -a "$LOG/summary.log"; }

GPUF=$(ls -d /sys/class/devfreq/*17000000.gpu* /sys/devices/platform/bus@0/17000000.gpu/devfreq/* \
    2>/dev/null | head -1)
EMC=/sys/kernel/debug/bpmp/debug/clk/emc/rate
export GQA_GPU_FREQ="$GPUF/cur_freq" GQA_EMC_RATE="$EMC"

clocks() {
    echo "date: $(date -u +%FT%TZ)"
    echo "nvpmodel: $(nvpmodel -q 2>&1 | tr '\n' ' ')"
    for f in cur_freq min_freq max_freq governor; do
        echo "gpu $f: $(cat "$GPUF/$f" 2>&1)"
    done
    echo "emc rate: $(cat "$EMC" 2>&1)"
    for c in /sys/devices/system/cpu/cpu[0-9]; do
        echo "$(basename "$c") kHz: $(cat "$c/cpufreq/scaling_cur_freq" 2>&1)"
    done
    for z in /sys/class/thermal/thermal_zone*; do
        echo "$(cat "$z/type") $(cat "$z/temp" 2>/dev/null || echo unavailable)"
    done
}
{
    echo "host: $(uname -a)"
    echo "l4t: $(head -1 /etc/nv_tegra_release 2>&1)"
    nvcc --version | tail -2
    echo "gpu devfreq: $GPUF"
    cat SOURCE
    clocks
} > "$LOG/env.log" 2>&1
cat "$LOG/env.log"

nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -lcuda gqa_bench.cu -o gqa_bench \
    > "$LOG/build.log" 2>&1 || { cat "$LOG/build.log"; say "build failed"; exit 2; }

export OMP_NUM_THREADS=6
fail=0
timeout 1200 ./gqa_bench --shape "$SHAPE" --kernels kernels.txt --checks-only \
    > "$LOG/checks.log" 2>&1
rc=$?
[ $rc = 0 ] || fail=1
say "checks rc=$rc (must be 0) $(tail -1 "$LOG/checks.log")"

timeout 300 ./gqa_bench --shape "$SHAPE" --kernels kernels-mutant.txt --checks-only \
    --only "opcheck rows" > "$LOG/mutant.log" 2>&1
rc=$?
[ $rc = 1 ] || fail=1
say "mutant rc=$rc (must be 1) $(tail -1 "$LOG/mutant.log")"

timeout 1200 ./gqa_bench --shape "$SHAPE" --kernels kernels.txt --no-checks --runs 21 \
    --raw "$LOG/gqa_bench_raw.csv" > "$LOG/timing.log" 2>&1
rc=$?
[ $rc = 0 ] || fail=1
say "timing rc=$rc (must be 0)"
sed -n '/^summary/,$p' "$LOG/timing.log"
clocks > "$LOG/env-after.log" 2>&1
cat "$LOG/env-after.log"

if [ -n "${MEMCHECK_TIMEOUT:-}" ]; then
    for kv in 2048 4096; do
        timeout "$MEMCHECK_TIMEOUT" compute-sanitizer --tool memcheck --error-exitcode 9 \
            ./gqa_bench --shape "$SHAPE" --kernels kernels.txt --checks-only --only "kv $kv" \
            > "$LOG/memcheck-$kv.log" 2>&1
        rc=$?
        [ $rc = 0 ] || fail=1
        say "memcheck kv $kv rc=$rc (must be 0) $(grep -E 'ERROR SUMMARY' "$LOG/memcheck-$kv.log" | tail -1)"
    done
fi
say "run-gqa-bench: exit $fail, logs in $HERE/$LOG, done $(date -u +%FT%TZ)"
exit $fail
