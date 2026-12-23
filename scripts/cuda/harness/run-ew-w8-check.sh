#!/bin/bash
# run-ew-w8-check.sh - slm_add_w8 and slm_swiglu_w8 on the board, under JetPack
# (#1166): the compiled kernels against the CPU reference and against the
# kernels they replace, then three mutants that must fail, then the times.
#
# On the development host, with the pinned nvcc 12.0:
#   run-ew-w8-check.sh --prepare <dir>
# Copy <dir> to the board and run there:
#   bash <dir>/run-ew-w8-check.sh
# The board needs the CUDA toolkit in /usr/local/cuda, which compiles only the
# checker. It takes no model and changes no clock or power mode.
#
# PASS: exit 0 and the last line says PASS. Any failed check, or a mutant that
# passes, is exit 1. The times are information, not part of the verdict.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "${1:-}" = --prepare ]; then
    OUT="${2:?usage: $0 --prepare <dir>}"
    set -e
    SLM="$HERE/../slm"
    ver="$(nvcc --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    [ "$ver" = 12.0 ] || { echo "nvcc is CUDA $ver, the operator library is pinned to 12.0"; exit 3; }
    mkdir -p "$OUT"
    TMP="$(mktemp -d)"
    trap 'rm -rf "$TMP"' EXIT
    build() { nvcc -arch=sm_87 -O3 --cubin -I"$SLM" "$1" -o "$2"; }
    build "$SLM/slm_ops.cu" "$OUT/ops.cubin"
    # Each mutant must change both kernels: two lines of the source.
    mutant() { # <name> <pattern> <replacement>
        [ "$(grep -cE "$2" "$SLM/slm_ops.cu")" = 2 ] || { echo "mutant $1: pattern not found twice"; exit 1; }
        sed -E "s/$2/$3/" "$SLM/slm_ops.cu" > "$TMP/$1.cu"
        build "$TMP/$1.cu" "$OUT/mutant-$1.cubin"
    }
    E='const unsigned i = (SLM_SPAN_ELEM\(.*\));'
    # Warp 7 of every CTA writes nothing.
    mutant skip-warp "$E" 'const unsigned i = threadIdx.y == 7 ? n : \1;'
    # The last chunk of every CTA is left out, so a span of 1 writes nothing.
    mutant skip-chunk 'for \(int s = 0; s < span; s\+\+\)' 'for (int s = 0; s + 1 < span; s++)'
    # The last element of an odd total is left out.
    mutant skip-odd '\} else if \(i < n\) \{' '} else if (i < n \&\& span < 0) {'
    python3 - "$HERE" "$OUT" <<'PY'
import hashlib, importlib.util, json, sys
here, out = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", here + "/../oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
want = {e["name"]: e["sha256"] for e in json.load(open(here + "/../slm/MANIFEST.json"))["entries"]}
sha = lambda f, n: hashlib.sha256(ox.read_kernels(f"{out}/{f}.cubin")[n]["code"]).hexdigest()
for n in ("slm_add", "slm_swiglu", "slm_add_w8", "slm_swiglu_w8"):
    assert sha("ops", n) == want[n], n + " differs from MANIFEST.json"
    print(f"{n}: SASS as in MANIFEST.json")
for m in ("skip-warp", "skip-chunk", "skip-odd"):
    for n in ("slm_add_w8", "slm_swiglu_w8"):
        assert sha("mutant-" + m, n) != want[n], f"mutant {m} did not change {n}"
print("3 mutants, both kernels changed in each")
PY
    cp "$HERE/run-ew-w8-check.sh" "$HERE/ew_w8_check.cu" "$HERE/gguf_lite.h" "$HERE/slm_cpu_ref.h" \
        "$SLM/slm_chunks.h" "$OUT/"
    (cd "$OUT" && sha256sum -- *.cubin *.cu *.h run-ew-w8-check.sh > SHA256SUMS)
    echo "prepared $OUT"
    exit 0
fi

cd "$HERE" || exit 2
[ -f ops.cubin ] || { echo "no ops.cubin here: run --prepare on the host first"; exit 2; }
sha256sum -c --quiet SHA256SUMS || { echo "a copied file is damaged"; exit 2; }
export PATH=/usr/local/cuda/bin:$PATH
{
    echo "date: $(date -u +%FT%TZ)"
    echo "l4t: $(head -1 /etc/nv_tegra_release 2>&1)"
    echo "nvpmodel: $(nvpmodel -q 2>&1 < /dev/null | tr '\n' ' ')"
    for f in /sys/class/devfreq/*17000000.gpu*/cur_freq; do echo "gpu: $(cat "$f" 2>&1)"; done
    echo "emc: $(cat /sys/kernel/debug/bpmp/debug/clk/emc/rate 2>&1)"
} > env.log
cat env.log
nvcc -O3 -std=c++17 -arch=sm_87 -I. -lcuda ew_w8_check.cu -o ew_w8_check > build.log 2>&1 \
    || { cat build.log; echo "build failed"; exit 2; }
rc=0
timeout 300 ./ew_w8_check ops.cubin > check.log 2>&1 || rc=1
cat check.log
for m in skip-warp skip-chunk skip-odd; do
    timeout 300 ./ew_w8_check "mutant-$m.cubin" --mutant > "mutant-$m.log" 2>&1 || rc=1
    echo "mutant $m: $(tail -1 "mutant-$m.log")"
done
echo "run-ew-w8-check: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
