#!/usr/bin/env bash
# slmos-policy-block.sh - one boot's learned-policy measurements (D1 item 7),
# over the TCP shell (slmos_shell.py). Image: AI_WEIGHTS=real EVICTION_MODELS=ON.
#
# usage: slmos-policy-block.sh <board-ip> <out-file> [parts]
#   parts (default: env sched quality evict e2e):
#     env      kernel status, cpu, sched stats, eviction policy, eviction model status
#     sched    6 x `bench sched-policy` (per-policy decision latency, the
#              classical and learned schedulers on the CPU; first run dropped)
#     quality  6 x `bench sched-policy --workload <w> --all` for mixed,
#              deadline-heavy, latency-sensitive, cpu-bound (cpu-bound is the
#              scheduler's out-of-distribution workload); the spread between
#              repeats and boots is the noise floor
#     evict    `bench eviction` (#117 fault-rate comparison) and
#              `eviction stats` (decision latency per policy)
#     e2e      `bench eviction-e2e --policy <p>` for each policy, one per
#              command (--all hangs Pi 5, #1074); fault rates are a
#              deterministic replay, so one run per policy per boot. Resizes
#              the model pool until a reboot: run it last. Refused while an
#              ONNX model is loaded.
#     gpu      Jetson only: GPU-dispatched ai_mlp and eviction mlp
#              (gpu use sched on; mixed workload ai_mlp; sched stats;
#               gpu use eviction on; eviction policy mlp;
#               eviction-e2e --policy mlp; eviction stats)
#     steal    WORK_STEALING=ON image: 6 x `bench stealing`, 2 x `--sustain`
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IP=$1; OUT=$2; shift 2
PARTS="${*:-env sched quality evict e2e}"
CMDS=$(mktemp)
trap 'rm -f "$CMDS"' EXIT
for part in $PARTS; do
  case $part in
    env)     printf '%s\n' "kernel status" "cpu" "sched stats" "eviction policy" \
                           "eviction model status" ;;
    sched)   for r in 1 2 3 4 5 6; do echo "bench sched-policy"; done ;;
    quality) for r in 1 2 3 4 5 6; do for w in mixed deadline-heavy latency-sensitive cpu-bound; do
               echo "bench sched-policy --workload $w --all"; done; done ;;
    evict)   printf '%s\n' "bench eviction" "eviction stats" ;;
    e2e)     for p in first_candidate lru lfu arc slm xgboost mlp cacheus; do
               echo "bench eviction-e2e --policy $p"; done
             echo "eviction stats" ;;
    gpu)     printf '%s\n' "gpu use sched on" "gpu use status" \
               "bench sched-policy --workload mixed --policy ai_mlp" \
               "bench sched-policy --workload mixed --policy ai_mlp" "sched stats" \
               "gpu use sched off" "gpu use eviction on" "eviction policy mlp" \
               "bench eviction-e2e --policy mlp" "eviction stats" "gpu use eviction off" ;;
    steal)   for r in 1 2 3 4 5 6; do echo "bench stealing"; done
             printf '%s\n' "bench stealing --sustain" "bench stealing --sustain" ;;
    *) echo "unknown part $part" >&2; exit 2 ;;
  esac
done > "$CMDS"
python3 -I "$HERE/slmos_shell.py" "$IP" "$OUT" 600 -f "$CMDS"
