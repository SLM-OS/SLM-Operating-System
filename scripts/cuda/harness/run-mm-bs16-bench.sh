#!/bin/bash
# run-mm-bs16-bench.sh - the prefill matmuls of slm_mm_bs16.cu against
# slm_mm_*_hmma_bs on the board, JetPack (#1166).
#
# On the development host, with the pinned nvcc 12.0:
#   run-mm-bs16-bench.sh --prepare <dir>
# fills <dir> with everything the board needs: this script, the benchmark's
# source, the cubins from nvcc 12.0 (bs: slm_mm_bs.cu, new: slm_mm_bs16.cu, old:
# the _bs16 pair as first committed) and the instruction counts for Q6_K. It
# stops if a kernel's SASS is not the one in MANIFEST.json, and writes the
# hashes to kernels.txt. Copy <dir> to the board and run, as root:
#   bash <dir>/run-mm-bs16-bench.sh
# Nothing else is needed there but the CUDA toolkit in /usr/local/cuda, which
# compiles only the benchmark, not the kernels. No power mode or clock is
# changed; both are read before and after.
#
# Logs in <dir>: env.log, build.log, bench.log, mm_bs16_bench_raw.csv,
# env-after.log. The last line of bench.log is the verdict on taking the new
# kernels instead of _bs: KEEP, CHANGE or STOP, by the rule at the top of the
# benchmark's source. Exit 0 when the checks pass and the timing finished.
set -u
OLD_REV=ab659873 # the _bs16 kernels before the fix for small activations
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "${1:-}" = --prepare ]; then
    OUT="${2:?usage: $0 --prepare <dir>}"
    set -e
    ver="$(nvcc --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    [ "$ver" = 12.0 ] || { echo "nvcc is CUDA $ver, the operator library is pinned to 12.0"; exit 3; }
    mkdir -p "$OUT"
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$HERE/../slm/slm_mm_bs.cu" -o "$OUT/bs.cubin"
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$HERE/../slm/slm_mm_bs16.cu" -o "$OUT/new.cubin"
    TMP="$(mktemp -d)"
    trap 'rm -rf "$TMP"' EXIT
    git -C "$HERE" show "$OLD_REV:scripts/cuda/slm/slm_mm_bs16.cu" > "$TMP/old.cu"
    nvcc -arch=sm_87 -O3 --cubin -I"$HERE/../slm" "$TMP/old.cu" -o "$OUT/old.cubin"
    python3 - "$HERE" "$OUT" "$OLD_REV" <<'PY'
# The board loads these cubins, so the code measured is the operator library's
# if its sha256 is the one in MANIFEST.json (of OLD_REV for the old kernels).
import hashlib, importlib.util, json, subprocess, sys
here, out, old = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", here + "/../oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
def manifest(text):
    return {e["name"]: e["sha256"] for e in json.loads(text)["entries"]}
now = manifest(open(here + "/../slm/MANIFEST.json").read())
was = manifest(subprocess.run(["git", "-C", here, "show", old + ":scripts/cuda/slm/MANIFEST.json"],
                              capture_output=True, text=True, check=True).stdout)
bad = 0
with open(out + "/kernels.txt", "w") as f:
    f.write("SASS sha256 of each kernel in the cubins, against MANIFEST.json, nvcc 12.0\n")
    for cubin, want, suffix in (("bs", now, ("bs", "bs")), ("new", now, ("ahead", "bs16")),
                                ("old", was, ("bs16", "bs16"))):
        kernels = ox.read_kernels(f"{out}/{cubin}.cubin")
        for fmt, suf in zip(("q4k", "q6k"), suffix):
            name = f"slm_mm_{fmt}_hmma_{suf}"
            h = hashlib.sha256(kernels[name]["code"]).hexdigest()
            ok = h == want[name]
            bad += not ok
            f.write(f"{cubin + '.cubin':11} {name:21} {h} {'same' if ok else 'DIFFERS'}\n")
print(open(out + "/kernels.txt").read(), end="")
sys.exit(f"{bad} kernels differ from MANIFEST.json: run `make oplib-shaders`" if bad else 0)
PY
    python3 "$HERE/mm-bs16-instr.py" "$OUT/bs.cubin" "$OUT/new.cubin" > "$OUT/instr.txt"
    cp "$HERE/run-mm-bs16-bench.sh" "$HERE/mm_bs16_bench.cu" "$HERE/mm_bs16_check.h" \
        "$HERE/gguf_lite.h" "$OUT/"
    (cd "$OUT" && sha256sum -- *.cubin *.cu *.h instr.txt kernels.txt run-mm-bs16-bench.sh > SHA256SUMS)
    echo "prepared $OUT:"
    ls -l "$OUT"
    exit 0
fi

cd "$HERE" || exit 2
[ -f new.cubin ] || { echo "no new.cubin here: run --prepare on the host first"; exit 2; }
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
cat kernels.txt >> env.log
OMP_NUM_THREADS=6 timeout 900 ./mm_bs16_bench bs.cubin new.cubin --old old.cubin --instr instr.txt \
    > bench.log 2>&1
rc=$?
grep -vE ': PASS$' bench.log
clocks > env-after.log 2>&1
cat env-after.log
echo "run-mm-bs16-bench: exit $rc, done $(date -u +%FT%TZ)"
exit $rc
