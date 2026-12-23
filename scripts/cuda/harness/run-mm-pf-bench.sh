#!/bin/bash
# run-mm-pf-bench.sh - the candidate prefill matmuls of slm_mm_pf.cu against the
# kernels in use, on the board under JetPack (#1744).
#
# On the development host, with the pinned nvcc 12.0:
#   run-mm-pf-bench.sh --prepare <dir>
# Copy <dir> to the board and run there, as root:
#   bash <dir>/run-mm-pf-bench.sh
# Only the benchmark is compiled on the board, not the kernels. No power mode or
# clock is changed; both are read before and after.
#
# Logs in <dir>: env.log, build.log, bench.log, mm_pf_bench_raw.csv,
# env-after.log. Exit 0 when the timing finished.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "${1:-}" = --prepare ]; then
    OUT="${2:?usage: $0 --prepare <dir>}"
    set -e
    ver="$(nvcc --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    [ "$ver" = 12.0 ] || { echo "nvcc is CUDA $ver, the operator library is pinned to 12.0"; exit 3; }
    mkdir -p "$OUT"
    for p in now:slm_mm_bs16 b8q4:slm_mm_q4k b8q6:slm_mm_q6k pf:slm_mm_pf; do
        nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$HERE/../slm/${p#*:}.cu" -o "$OUT/${p%%:*}.cubin"
    done
    python3 - "$HERE" "$OUT" <<'PY'
# "now" must be the operator library's code: compare with MANIFEST.json.
import hashlib, importlib.util, json, sys
here, out = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", here + "/../oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
want = {e["name"]: e["sha256"] for e in json.load(open(here + "/../slm/MANIFEST.json"))["entries"]}
bad = 0
with open(out + "/kernels.txt", "w") as f:
    for cubin in ("now", "b8q4", "b8q6", "pf"):
        for name, k in sorted(ox.read_kernels(f"{out}/{cubin}.cubin").items()):
            h = hashlib.sha256(k["code"]).hexdigest()
            state = "not in the manifest" if name not in want else "same" if want[name] == h else "DIFFERS"
            bad += state == "DIFFERS"
            f.write(f"{cubin + '.cubin':11} {name:24} {h} {state}\n")
print(open(out + "/kernels.txt").read(), end="")
sys.exit(f"{bad} kernels differ from MANIFEST.json" if bad else 0)
PY
    cp "$HERE/run-mm-pf-bench.sh" "$HERE/mm_pf_bench.cu" "$HERE/mm_bs16_check.h" "$HERE/gguf_lite.h" "$OUT/"
    (cd "$OUT" && sha256sum -- *.cubin *.cu *.h kernels.txt run-mm-pf-bench.sh > SHA256SUMS)
    exit 0
fi

cd "$HERE" || exit 2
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
    cat kernels.txt
} > env.log 2>&1
cat env.log
nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -lcuda mm_pf_bench.cu -o mm_pf_bench \
    > build.log 2>&1 || { cat build.log; echo "build failed"; exit 2; }
OMP_NUM_THREADS=6 timeout 540 ./mm_pf_bench now.cubin b8q4.cubin b8q6.cubin pf.cubin "$@" \
    > bench.log 2>&1
rc=$?
grep -vE ': PASS$' bench.log
clocks > env-after.log 2>&1
cat env-after.log
echo "run-mm-pf-bench: exit $rc, done $(date -u +%FT%TZ)"
exit $rc
