#!/bin/bash
# run-mm-ahead-bench.sh - trial: Q4_K prefill matmuls that load ahead with
# cp.async, against slm_mm_q4k_hmma_bs and _bs16, on the board, JetPack (#1166).
#
# On the development host, with the pinned nvcc 12.0:
#   run-mm-ahead-bench.sh --prepare <dir>
# Copy <dir> to the board and run, as root:
#   bash <dir>/run-mm-ahead-bench.sh
# The board needs the CUDA toolkit in /usr/local/cuda, which compiles only the
# benchmark, and ncu for the last part. No power mode or clock is changed; ncu
# is told to leave the clocks alone.
#
# DECISION RULE, fixed before the run. All at 64 rows, medians of 21:
#   STOP   any check against the exact reference fails, before or after timing.
#   GO     the best load-ahead kernel (lowest Qwen Q4_K time per step) takes at
#          most 0.90 of what PR #1715 selects, both at K 1536 N 8960 and over
#          Qwen's Q4_K launches of a step. It is then written up as a kernel, and
#          used for the shapes where it is below 0.97 at 64 and at 40 rows.
#   NO-GO  otherwise. The trial is dropped.
# Separately, a1/a0 at K 1536 N 8960 answers whether the wait for loads was the
# cost: a0 has the same copies and arithmetic without the head start. At or
# below 0.90, yes. The profile does not enter the decision.
#
# Logs in <dir>: env.log, build.log, bench.log, mm_ahead_bench_raw.csv,
# profile-*.txt, profile-*.ncu-rep, env-after.log.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ "${1:-}" = --prepare ]; then
    OUT="${2:?usage: $0 --prepare <dir>}"
    set -e
    SLM="$HERE/../slm"
    ver="$(nvcc --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    [ "$ver" = 12.0 ] || { echo "nvcc is CUDA $ver, the operator library is pinned to 12.0"; exit 3; }
    mkdir -p "$OUT"
    nvcc -arch=sm_87 -O3 --cubin -I"$SLM" "$SLM/slm_mm_bs.cu" -o "$OUT/bs.cubin"
    nvcc -arch=sm_87 -O3 --cubin -I"$SLM" "$SLM/slm_mm_bs16.cu" -o "$OUT/bs16.cubin"
    nvcc -std=c++17 -arch=sm_87 -O3 --cubin -I"$SLM" "$HERE/trial_mm_ahead.cu" -o "$OUT/ahead.cubin"
    python3 - "$HERE" "$OUT" <<'PY'
import hashlib, importlib.util, json, sys
here, out = sys.argv[1:]
spec = importlib.util.spec_from_file_location("ox", here + "/../oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)
want = {e["name"]: e["sha256"] for e in json.load(open(here + "/../slm/MANIFEST.json"))["entries"]}
for f in ("bs", "bs16"):
    for name, k in ox.read_kernels(f"{out}/{f}.cubin").items():
        assert hashlib.sha256(k["code"]).hexdigest() == want[name], name + " differs from MANIFEST.json"
        print(f"{name}: SASS as in MANIFEST.json")
for name, k in sorted(ox.read_kernels(f"{out}/ahead.cubin").items()):
    hmma, stack = ox.count_instr(f"{out}/ahead.cubin", k["mangled"])
    assert not k["problems"] and not stack and k["regs"] <= 128 and k["smem"] <= 49152, (name, k["problems"])
    print(f"{name}: regs {k['regs']} smem {k['smem']} HMMA {hmma}, launchable by SLM-OS")
PY
    cp "$HERE/run-mm-ahead-bench.sh" "$HERE/mm_ahead_bench.cu" "$HERE/mm_bs16_check.h" \
        "$HERE/gguf_lite.h" "$OUT/"
    (cd "$OUT" && sha256sum -- *.cubin *.cu *.h run-mm-ahead-bench.sh > SHA256SUMS)
    echo "prepared $OUT"
    exit 0
fi

cd "$HERE" || exit 2
[ -f ahead.cubin ] || { echo "no ahead.cubin here: run --prepare on the host first"; exit 2; }
sha256sum -c --quiet SHA256SUMS || { echo "a copied file is damaged"; exit 2; }
export PATH=/usr/local/cuda/bin:$PATH
GPUF=$(ls -d /sys/class/devfreq/*17000000.gpu* /sys/devices/platform/bus@0/17000000.gpu/devfreq/* \
    2>/dev/null | head -1)
clocks() {
    echo "date: $(date -u +%FT%TZ)"
    echo "nvpmodel: $(nvpmodel -q 2>&1 < /dev/null | tr '\n' ' ')"
    for f in cur_freq min_freq max_freq governor; do
        echo "gpu $f: $(cat "$GPUF/$f" 2>&1)"
    done
    echo "emc rate: $(cat /sys/kernel/debug/bpmp/debug/clk/emc/rate 2>&1)"
}
{
    echo "host: $(uname -srvm)"
    echo "l4t: $(head -1 /etc/nv_tegra_release 2>&1)"
    nvcc --version | tail -2
    clocks
} > env.log 2>&1
cat env.log
nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -lcuda mm_ahead_bench.cu \
    -o mm_ahead_bench > build.log 2>&1 || { cat build.log; echo "build failed"; exit 2; }
OMP_NUM_THREADS=6 timeout 900 ./mm_ahead_bench bs.cubin bs16.cubin ahead.cubin > bench.log 2>&1
rc=$?
grep -vE ': PASS$' bench.log
clocks > env-after.log 2>&1
cat env-after.log
echo "run-mm-ahead-bench: bench exit $rc"

# What the warps wait for, after the timing so that it cannot disturb it. The
# percentages are of an instrumented, replayed launch; its times are not used.
NCU="$(command -v ncu || ls /opt/nvidia/nsight-compute/*/ncu 2>/dev/null | tail -1)"
if [ $rc -ne 0 ]; then
    echo "profile: skipped, the bench did not finish"
elif [ -z "$NCU" ]; then
    echo "profile: skipped, no ncu on this system"
else
    "$NCU" --version | tail -1
    R=smsp__average_warp_latency_issue_stalled
    M=sm__cycles_active.avg,sm__inst_executed.sum,smsp__issue_active.avg,smsp__cycles_active.avg
    M=$M,sm__warps_active.avg.pct_of_peak_sustained_active,smsp__average_warp_latency
    M=$M,sm__pipe_tensor_cycles_active.avg.pct_of_peak_sustained_active,lts__t_bytes.sum
    for r in barrier long_scoreboard short_scoreboard math_pipe_throttle mio_throttle lg_throttle \
        wait selected not_selected no_instruction dispatch_stall imc_miss; do
        M=$M,${R}_$r
    done
    for k in bs a0 a1 a2 a2r16; do
        app=(./mm_ahead_bench bs.cubin bs16.cubin ahead.cubin --profile "$k")
        flt=(--clock-control none --kernel-name 'regex:hmma|trial' --launch-skip 1 --launch-count 1)
        timeout 120 "$NCU" "${flt[@]}" --metrics "$M" --print-units base "${app[@]}" \
            > "profile-$k-stalls.txt" 2>&1
        echo "profile $k: stall counters exit $?"
        grep -E "stalled|issue_active|cycles_active|warp_latency|lts__t" "profile-$k-stalls.txt"
        case $k in bs | a2)
            # Sampled program counters, per SASS instruction.
            timeout 180 "$NCU" "${flt[@]}" --section SourceCounters --section WarpStateStats \
                --force-overwrite --export "profile-$k-pcsamp.ncu-rep" --page source \
                --print-source sass --csv "${app[@]}" > "profile-$k-pcsamp.txt" 2>&1
            echo "profile $k: PC sampling exit $?, $(wc -l < "profile-$k-pcsamp.txt") lines"
            ;;
        esac
    done
    clocks > env-after-profile.log 2>&1
    grep -E "cur_freq|emc" env-after-profile.log
fi
echo "run-mm-ahead-bench: exit $rc, done $(date -u +%FT%TZ)"
exit $rc
