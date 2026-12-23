#!/bin/bash
# run-mm-b1s-bench.sh - slm_mm_q6k_hmma_b1s against slm_mm_q6k_hmma_b1 on the
# board, JetPack (#1488).
#
# On the development host, with the pinned nvcc 12.0:
#   run-mm-b1s-bench.sh --prepare <dir>
# fills <dir> with everything the board needs: this script, the benchmark's
# source and the two kernels as cubins, whose code sections must have the
# sha256 in scripts/cuda/slm/MANIFEST.json (exit 3 if not). Copy <dir> to the
# board and run, as root:
#   bash <dir>/run-mm-b1s-bench.sh
# The board's CUDA toolkit in /usr/local/cuda compiles only the benchmark, not
# the kernels. No power mode or clock is changed; both are read before, during
# and after.
#
# Logs in <dir>: env.log, build.log, bench.log, mm_b1s_bench_raw.csv,
# env-after.log. Exit 0: all checks passed and the timing finished, read the
# DECISION line. 1: a check failed. 2: setup or build. 3: a CUDA call failed.
# 124: the time limit.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "${1:-}" = --prepare ]; then
    OUT="${2:?usage: $0 --prepare <dir>}"
    ver="$(nvcc --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    [ "$ver" = 12.0 ] || { echo "nvcc is CUDA $ver, the operator library is pinned to 12.0"; exit 3; }
    mkdir -p "$OUT" || exit 2
    for k in b1 b1s; do
        nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$HERE/../slm/slm_mm_$k.cu" \
            -o "$OUT/$k.cubin" || exit 2
    done
    python3 - "$HERE/.." "$OUT" > "$OUT/kernels.txt" <<'EOF' || { rm -f "$OUT/kernels.txt"; exit 3; }
import hashlib
import importlib.util
import json
import sys

cuda, out = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", cuda + "/oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
with open(cuda + "/slm/MANIFEST.json", encoding="utf-8") as f:
    manifest = {e["name"]: e for e in json.load(f)["entries"]}
for cubin in ("b1", "b1s"):
    name = "slm_mm_q6k_hmma_" + cubin
    k = ox.read_kernels(f"{out}/{cubin}.cubin")[name]
    e = manifest[name]
    got = (hashlib.sha256(k["code"]).hexdigest(), k["regs"], k["smem"])
    want = (e["sha256"], e["regs"], e["smem_bytes"])
    if got != want:
        sys.exit(f"{name}: cubin {got}, MANIFEST.json {want}: not the shipped SASS")
    print(f"{cubin}.cubin {k['mangled']} {k['regs']} {k['smem']} {got[0]}")
EOF
    cp "$HERE/run-mm-b1s-bench.sh" "$HERE/mm_b1s_bench.cu" "$HERE/mm_b1s_check.h" \
        "$HERE/gguf_lite.h" "$OUT/" || exit 2
    (cd "$OUT" && sha256sum -- *.cubin *.cu *.h kernels.txt run-mm-b1s-bench.sh > SHA256SUMS) || exit 2
    echo "prepared $OUT, code sections equal to MANIFEST.json:"
    cat "$OUT/kernels.txt"
    exit 0
fi

cd "$HERE" || exit 2
[ -f kernels.txt ] || { echo "no kernels.txt here: run --prepare on the host first"; exit 2; }
sha256sum -c --quiet SHA256SUMS || { echo "a copied file is damaged"; exit 2; }
export PATH=/usr/local/cuda/bin:$PATH
rm -f bench.log mm_b1s_bench_raw.csv env-after.log mm_b1s_bench
GPUF=$(ls -d /sys/class/devfreq/*17000000.gpu* /sys/devices/platform/bus@0/17000000.gpu/devfreq/* \
    2>/dev/null | head -1)
EMC=/sys/kernel/debug/bpmp/debug/clk/emc/rate
clocks() {
    echo "date: $(date -u +%FT%TZ)"
    echo "nvpmodel: $(nvpmodel -q 2>&1 | tr '\n' ' ')"
    for f in cur_freq min_freq max_freq governor; do
        echo "gpu $f: $(cat "$GPUF/$f" 2>&1)"
    done
    echo "emc rate: $(cat $EMC 2>&1)"
}
{
    echo "host: $(uname -a)"
    echo "l4t: $(head -1 /etc/nv_tegra_release 2>&1)"
    nvcc --version | tail -2
    clocks
} > env.log 2>&1
cat env.log
nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -ldl mm_b1s_bench.cu \
    -o mm_b1s_bench > build.log 2>&1 || { cat build.log; echo "build failed"; exit 2; }
OMP_NUM_THREADS=6 timeout 900 ./mm_b1s_bench kernels.txt --watch "$GPUF/cur_freq" --watch $EMC \
    > bench.log 2>&1
rc=$?
grep -vE ': PASS$' bench.log
clocks > env-after.log 2>&1
cat env-after.log
echo "run-mm-b1s-bench: exit $rc, done $(date -u +%FT%TZ)"
exit $rc
