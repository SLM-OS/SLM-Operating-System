# AI Task Scheduler — Fact Sheet

Learned scheduling policies (MLP, PPO, an XGBoost cascade) beside the
`heuristic` baseline, all registered in the kernel scheduler's policy
table and switchable at run time with `sched policy <name>`. This sheet
covers the policies and their measured results; the scheduler's
internals are in [`scheduler.md`](../scheduler.md).

## Result in one paragraph

The measurements cannot separate the policies from noise on deadline
misses: across repeated runs nearly every cell spans most of 0-100 %,
on the Jetson and the Pi 5 alike, and the run-to-run spread is larger
than any difference between medians. The CPU scheduler MLP takes
30.36 µs per decision on the Jetson and 39.28 µs on the Pi 5 (median of
15 runs of 1000 decisions, trained weights). Whether a learned
scheduler helps is open. Figures and manifests:
[`results.md`](../results.md#scheduling).

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Policy registry | `kernel/include/sched_policy.h` vtable | Same | Same | Same |
| Policies registered | `heuristic` (baseline); with `AI_SCHED=ON`: `ai_mlp`, `ai_ppo`, `ai_xgb`, `ai_hailo` | Same | Same | Same, without `ai_hailo` |
| Runtime policy switch | `sched policy <name>` (`sched_set_policy`) | Same | Same | Same |
| State vector | 108 (6 cores × 6 + 8 tasks × 8 + 8 global) | 108 | 108 | 108 |
| Action space | 42 = (6 cores + GPU slot) × 3 priorities × 2 preempt | 24 = 4 cores × 3 × 2 | 42 | 42 |
| MLP | 108 → 256 → 256 → 128 → actions, ReLU, three hidden layers (`kernel/sched/ai/ai_types.h`) | Same | Same | Same |
| PPO | Actor only, same shape as the MLP; no value head is compiled in. No trained PPO weights exist: even `AI_WEIGHTS=real` carries a synthetic actor | Same | Same | Same |
| XGBoost | 3-classifier cascade (`core` → `priority(+core)` → `preempt(+core+priority)`), runtime-loaded only (`xgb_sched.smb` blob, ~9 MB for the trained model) | Same (CPU ids clamped to 4 cores) | Same | Same |
| Compiled-in weights | MLP and PPO as C arrays (`ai_weights_mlp.c`, `ai_weights_ppo.c`; ADR 0016); `AI_WEIGHTS=synthetic` (default) or `real` | Same | Same | Same |
| Runtime models | MLP, PPO, config, thresholds, rebalance and XGBoost blobs: `sched model load\|activate\|rollback\|clear <kind>`, boot autoload | Same | Same | Same |
| Model size | Two FP32 networks of up to 132,010 parameters each (about 0.5 MB each) | Same | Same | Same |
| SIMD backend (CPU) | NEON | NEON | NEON | SSE |
| GPU backend (`ai_mlp`) | — | — | `gpu use sched on`: the MLP runs on GA10B, try-locked and rate-limited to one GPU pass per 50 ms; built-in weights only, so an active runtime model stays on the CPU (#1113). No latency measured on the UEFI-direct channel | — |
| Hailo backend (`ai_hailo`) | registered, no model | registered; Hailo-8L inference never completes, path frozen ([ADR 0017](../adr/0017-hailo-path.md)) | registered, no model | not built |
| Priority actions | `sched ai-prio [on\|off]`; off = CPU placement only | Same | Same | Same |
| Decision trigger | Hardware tick | Hardware tick (default `SECONDARY_PREEMPT=ON`, #777) | Hardware tick (default `JETSON_HW_TICK=ON`) | Hardware tick |
| Build gate | `AI_SCHED=ON` (default OFF) | default ON | default ON | `AI_SCHED=ON` (default OFF) |
| Decision trace | `sched aitrace start\|stop\|stats\|clear\|dump` ([format](../sched-trace-format.md)) | Same | Same | Same |
| Observability | `sched stats`, per-policy counters | Same | Same | Same |

## Results

From D1 (2026-12-06/07, image built with
`AI_WEIGHTS=real EVICTION_MODELS=ON`; [`results.md`](../results.md#scheduling)):

- **Decision latency** (`bench sched-policy`, 1000 decisions): `ai_mlp`
  on the CPU 30.36 µs [30.33-30.38] on jetson-nano-1 and 39.28 µs
  [39.25-39.33] on pi-5-2, n = 15 each. The GPU-backed `ai_mlp` was
  timed over a single dispatch, which is not a figure; the bench has no
  latency mode for `heuristic` or `ai_ppo`.
- **Deadline misses** (`bench sched-policy --workload W --all`, Jetson
  n = 18, Pi 5 n = 14): no policy separates from the others; the ranges
  overlap on every workload.
- **Throughput on `cpu-bound`** (no deadlines, outside the training
  distribution): overlapping on the Jetson. On the Pi 5 the heuristic,
  `ai_mlp` and `ai_xgb` ranges are disjoint, but `bench sched-policy`
  reported no XGBoost cascade staged on that image, so what `ai_xgb`
  ran is not established, and one board on one workload is not a
  scheduling result.

## Skipped / Blocked

- **GPU-backed scheduler inference on Pi 5 / x86-64.** The Pi 5's
  Hailo path is frozen (ADR 0017); x86-64 GPU compute is blocked by
  the SEC2 privilege lock (#185).
- **Training in the kernel.** Weights change only by staging a runtime
  blob; nothing trains on the target.
- **A trained PPO actor.** None exists.
- **Automatic policy selection per workload.** `sched policy` needs an
  explicit name.
- **More than 8 tasks in the state vector.** Tasks beyond 8 are left
  out of the state; no plan to expand.
- **x86-64 `cache_pressure`.** The per-core L1D miss-rate feature
  (#872) is live on ARM64 and reads 0.0 on x86-64 (#870). The shipped
  weights were trained with it at 0.0, so on ARM64 the models see a
  mild input shift.

## See also

- [`scheduler.md`](../scheduler.md): the scheduler, including the AI
  policies' integration.
- [`results.md`](../results.md#scheduling): the measured figures and
  manifests.
- [`benchmarks.md`](../benchmarks.md): how the learned-policy benches
  are run, and the XGBoost cascade's bit-equality bench
  (`bench xgb-equiv`).
- [`design/gpu-policy-models.md`](../design/gpu-policy-models.md): the
  MLP on the GPU.
- `kernel/sched/ai/ai_types.h`: state and action encoding.

*Last updated: 14 December 2026*
