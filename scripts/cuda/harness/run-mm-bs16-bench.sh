#!/bin/bash
# run-mm-bs16-bench.sh - 16-row prefill matmuls against slm_mm_*_hmma_bs on
# the board, JetPack (#1166).
#
# On the development host, with the pinned nvcc 12.0:
#   run-mm-bs16-bench.sh --prepare <dir>
# fills <dir> with everything the board needs: this script, the benchmark's
# source, both cubins from nvcc 12.0 and the instruction counts. Copy <dir> to
# the board and run, as root:
#   bash <dir>/run-mm-bs16-bench.sh
# Nothing else is needed there but the CUDA toolkit in /usr/local/cuda, which
# compiles only the benchmark, not the kernels. No power mode or clock is
# changed; both are read before and after.
#
# Logs in <dir>: env.log, build.log, bench.log, mm_bs16_bench_raw.csv,
# env-after.log. Exit 0 when the checks pass and the timing finished.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "${1:-}" = --prepare ]; then
    OUT="${2:?usage: $0 --prepare <dir>}"
    set -e
    ver="$(nvcc --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    [ "$ver" = 12.0 ] || { echo "nvcc is CUDA $ver, the operator library is pinned to 12.0"; exit 3; }
    mkdir -p "$OUT"
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$HERE/../slm/slm_mm_bs.cu" -o "$OUT/bs.cubin"
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$HERE/../slm/slm_mm_bs16.cu" -o "$OUT/bs16.cubin"
    python3 "$HERE/mm-bs16-instr.py" "$OUT/bs.cubin" "$OUT/bs16.cubin" > "$OUT/instr.txt"
    cp "$HERE/run-mm-bs16-bench.sh" "$HERE/mm_bs16_bench.cu" "$HERE/mm_bs16_check.h" \
        "$HERE/gguf_lite.h" "$OUT/"
    (cd "$OUT" && sha256sum -- *.cubin *.cu *.h instr.txt run-mm-bs16-bench.sh > SHA256SUMS)
    echo "prepared $OUT:"
    ls -l "$OUT"
    exit 0
fi

cd "$HERE" || exit 2
[ -f bs16.cubin ] || { echo "no bs16.cubin here: run --prepare on the host first"; exit 2; }
sha256sum -c --quiet SHA256SUMS || { echo "a copied file is damaged"; exit 2; }
export PATH=/usr/local/cuda/bin:$PATH
GPUF=$(ls -d /sys/class/devfreq/*17000000.gpu* /sys/devices/platform/bus@0/17000000.gpu/devfreq/* \
    2>/dev/null | head -1)
clocks() {
    echo "date: $(date -u +%FT%TZ)"
    echo "nvpmodel: $(nvpmodel -q 2>&1 | tr '\n' ' ')"
    for f in cur_freq min_freq max_freq governor; do
        echo "gpu $f: $(cat "$GPUF/$f" 2>&1)"
    done
    echo "emc rate: $(cat /sys/kernel/debug/bpmp/debug/clk/emc/rate 2>&1)"
}
{
    echo "host: $(uname -srvm)" # no host name: the log is committed
    echo "l4t: $(head -1 /etc/nv_tegra_release 2>&1)"
    nvcc --version | tail -2
    clocks
} > env.log 2>&1
cat env.log
nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -lcuda mm_bs16_bench.cu \
    -o mm_bs16_bench > build.log 2>&1 || { cat build.log; echo "build failed"; exit 2; }
OMP_NUM_THREADS=6 timeout 900 ./mm_bs16_bench bs.cubin bs16.cubin --instr instr.txt \
    > bench.log 2>&1
rc=$?
grep -vE ': PASS$' bench.log
clocks > env-after.log 2>&1
cat env-after.log
echo "run-mm-bs16-bench: exit $rc, done $(date -u +%FT%TZ)"
exit $rc
