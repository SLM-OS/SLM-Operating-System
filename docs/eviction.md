# AI-Driven Page Eviction

The `ModelAllocator` uses a pluggable `EvictionPolicy` trait to decide
which 2 MB block to evict when the weight or workspace pool is full.
Phase AI-Eviction lands the trait, the classical policies (LRU, LFU,
ARC, SLM-Heuristic), the trained XGBoost and int8 MLP predictors, and
the CACHEUS adaptive ensemble.

This document covers build flags, the ML import flow, and the runtime
layout of the eviction subsystem. The live tracker for open work is
the [Open Issues](#open-issues) section below; the original
Phase AI-Eviction TODO has been archived under
`docs/archive/todos/TODO - PHASE AI-Eviction.md` and is no longer
maintained.

---

## Build Flags

Eviction is on by default. There are now two user-facing controls:

| Flag | Adds | Binary cost |
|------|------|-------------|
| default build | Trait, registry, classical policies, stub ML predictors (`xgb_stub`, `mlp_stub` return 0.5) | ~30 KB |
| `EVICTION_MODELS=ON` | Trained XGBoost (~150 KB source, 16-tree, retrained per #989 on the 8-scenario dataset) + int8 MLP (~5 KB) | still ~30 KB until M4 calls them; LTO drops the unused weight tables |
| `DISABLE_EVICTION=ON` | Compiles the eviction framework out entirely | saves the eviction-framework footprint |
| `EVICTION_DEFAULT_POLICY=<name>` | Chooses the compiled-in default policy (`lru`, `lfu`, `arc`, `slm`, `cacheus`, ...) | none beyond the selected built-in policy set |

`EVICTION_MODELS=ON` requires eviction to stay enabled. CMake enforces
that dependency at configure time: setting `ENABLE_EVICTION_MODELS=ON`
with `DISABLE_EVICTION=ON` aborts with a `FATAL_ERROR`.

### Build Examples

```bash
# Default: eviction enabled, default policy = LRU
make kernel

# Pick a different compiled-in default policy
make kernel EVICTION_DEFAULT_POLICY=lfu

# Full: real trained models (requires import step first)
./scripts/import_eviction_weights.sh
make kernel EVICTION_MODELS=ON

# Compile eviction out entirely
make kernel DISABLE_EVICTION=ON

# Combined with AI scheduler
make kernel AI_SCHED=ON EVICTION_MODELS=ON
```

The Cargo feature names match the Makefile flags: `ai_eviction` and
`ai_eviction_models`. Building the runtime crate directly:

```bash
cd runtime
cargo build --target aarch64-unknown-none                          # default
cargo build --target aarch64-unknown-none --features ai_eviction   # stub
cargo build --target aarch64-unknown-none --features ai_eviction_models
```

---

## Importing Trained Weights

> **Graduating an XGBoost model from experimentation to baked-in
> default?** See
> [`eviction-xgboost-graduation.md`](eviction-xgboost-graduation.md) —
> this section covers the mechanical import; the graduation doc
> covers the full lifecycle (blob-path experimentation, equivalence
> verification, on-device baked-path check, and the four gotchas
> the import alone doesn't surface).

The trained models live in the sibling `slm-os-page-sim` project.
Run its export pipeline first, then stage the files into the runtime:

```bash
# 1. In the sibling project, regenerate the exports after any retrain.
cd ~/projects/slm-os-page-sim
python scripts/export_to_slmos.py --output-dir data/export/
python scripts/verify_rust_export.py   # cross-checks Python vs Rust

# 2. In this repo, pull them into runtime/src/mm/eviction/generated/.
cd ~/projects/CS-496-Capstone-SLM-Operating-System
./scripts/import_eviction_weights.sh
```

`import_eviction_weights.sh` does three things:

1. **Copies** `xgb_policy_generated.rs`, `mlp_policy_generated.rs`, and
   the optional `mlp_policy_f32.rs` (used by cross-check tests) from
   the sibling's `data/export/` into `runtime/src/mm/eviction/generated/`.
2. **Rewrites** the sibling's `use crate::mm::eviction_policy::*` path
   to the runtime's `use crate::mm::eviction::policy::*`, and
   substitutes `(expr).exp()` with `libm::expf(expr)` so the code is
   `no_std`-safe. A second comment line is prepended recording the
   import timestamp.
3. **Validates** that `pub fn xgb_predict`, `pub fn mlp_predict`, and
   the MLP weight constants (`W_L1`, `W_L2`, `W_L3`, `W_OUT`) are
   present. Missing required symbols abort the import; missing optional
   ones print a warning.

Pass `--source <path>` to override the default source directory
(`~/projects/slm-os-page-sim/data/export/`).

---

## Runtime Layout

```
runtime/src/mm/eviction/
├── mod.rs           # init(), public re-exports (gated on `ai_eviction`)
├── policy.rs        # EvictionPolicy trait, BlockMeta, PoolType,
│                    # BlockFeatures = [f32; 27]
├── registry.rs      # ACTIVE_POLICY (default LruPolicy),
│                    # FirstCandidatePolicy (test-only trivial policy),
│                    # set/get/with_active_policy,
│                    # select_victim / score / update_feedback helpers
├── lru.rs           # LruPolicy — ported from sibling Rust crate
├── lfu.rs           # LfuPolicy — ported from sibling Rust crate
├── slm_heuristic.rs # SlmHeuristicPolicy — ported from sibling Rust crate
├── arc.rs           # ARCPolicy — translated from sibling Python
├── features.rs      # extract_features — 15 per-block + 12 global features,
│                    # normalised to match the simulator's FeatureNormalizer
├── xgboost.rs       # XGBoostPolicy — thin wrapper over generated::xgb_predict
├── mlp.rs           # MlpPolicy — thin wrapper over generated::mlp_predict
├── cacheus.rs       # CacheusSelector — weighted expert ensemble with
│                    # multiplicative weight updates. ml_only() is the
│                    # recommended runtime configuration.
├── tracker.rs       # EvictedContentTracker — recent-eviction FIFO that
│                    # feeds CACHEUS's update_feedback when a just-
│                    # allocated content key matches a past eviction
└── generated/
    ├── mod.rs       # Selects stub vs real at compile time
    ├── xgb_stub.rs  # xgb_predict(_) -> 0.5 when models are off
    ├── mlp_stub.rs  # mlp_predict(_) -> 0.5 when models are off
    # After `import_eviction_weights.sh` runs:
    ├── xgb_policy_generated.rs   # Real XGBoost if-else chain
    ├── mlp_policy_generated.rs   # Real int8-quantized MLP
    └── mlp_policy_f32.rs         # Float32 reference (consumed by the
                                  # int8-vs-f32 cross-check test in
                                  # rust_eviction_run_tests when
                                  # ai_eviction_models is on)
```

### Classical Policies

Four classical policies, installable via `set_eviction_policy`:

| Policy | Behaviour | Source |
|--------|-----------|--------|
| `LruPolicy` | Picks the candidate with the smallest `last_access_time`; first-index tie break. `score()` returns inverse recency in [0, 1]. | Ported from sibling Rust |
| `LfuPolicy` | Picks the smallest `access_count`; LRU tie-break within the tied set. | Ported from sibling Rust |
| `SlmHeuristicPolicy` | Priority cascade: workspace → inactive-model weights → global LRU. `set_active_inferences(map)` and `bump_active(id, delta)` feed the scheduler signal. | Ported from sibling Rust |
| `ARCPolicy` | Adaptive Replacement Cache (Megiddo & Modha FAST 2003). Four LRU lists (T1, T2, B1, B2) with adaptive `p`. `notify_access` / `notify_eviction` drive the ghost-list adaptation; `update_feedback` bridges the generic trait hook. | Translated from sibling Python (`src/policies/arc.py`) |

`LruPolicy` is the default installed by `mm::eviction::init()`. M1 used a
minimal `FirstCandidatePolicy` placeholder; that is still exported
(`mm::eviction::FirstCandidatePolicy`) for tests that need a
deterministic trivial policy.

### ML Policies (M4)

| Policy | Predictor | Size | Source |
|--------|-----------|------|--------|
| `XGBoostPolicy` | `generated::xgb_predict` — 16-tree if-else chain with sigmoid (pruned from 200 per #961; model retrained per #989 on the 8-scenario dataset incl. `multimodel_skew`) | ~150 KB generated Rust (dead-code-eliminated until actually called) | Imported from sibling `data/export/xgb_policy_generated.rs` |
| `MlpPolicy` | `generated::mlp_predict` — int8-quantised 4-layer MLP (27→64→32→16→1, sigmoid) | ~20 KB of weights + predict fn | Imported from sibling `data/export/mlp_policy_generated.rs` |

Both policies funnel their input through `features::extract_features`,
which mirrors the sibling's `FeatureExtractor` + `FeatureNormalizer`
pipeline:

- **15 per-block features**: `recency_rank/(n-1)`, `frequency_rank/(n-1)`,
  `log1p(access_count)/log1p(1024)`, `time_since_access / 1s`,
  `time_since_load / 1s`, `ref_count`, `is_gpu_mapped`, `pool_type`,
  `is_dirty`, `layer_idx_norm`, `model_priority/7`,
  `model_active_inferences` (placeholder 0 until M5/M6 scheduler feed),
  `access_pattern` (placeholder 0 — `BlockMeta` doesn't yet track this),
  `predicted_reuse_dist` (Sequential-branch heuristic), `eviction_cost`.
- **12 global features**: `weight_pool_util`, `workspace_pool_util`,
  `total_gpu_mapped/n`, plus nine zeros reserved for the scheduler
  feed (`num_loaded_models`, `pending_loads`, `avg_model_priority`,
  `max_deadline_pressure`, `recent_fault_rate`, `hot_swap_active`, and
  the three `req_block_*` signals).

**Approximation vs the sibling training pipeline**: our runtime measures
time in real nanoseconds; the simulator uses a logical tick counter.
We normalise both `time_since_*` values against `AI_HORIZON_NS` (1 s)
to keep them in the simulator's training range. Access-count
normalisation uses a fixed `log1p(1024)` denominator rather than a
running max — acceptable because `log1p` is forgiving past the
training ceiling.

### CACHEUS Adaptive Ensemble (M5)

`CacheusSelector` combines a weighted pool of expert policies and
updates the weights online based on feedback from the
`EvictedContentTracker` (below). Per-candidate scores are the
weighted sum of expert scores; the ensemble picks the argmax. On
feedback (`update_feedback(block_id, was_fault)`):

- **was_fault = true** (evicted block was re-accessed): experts that
  agreed with the ensemble's choice are penalised by `(1 - lr)`;
  experts that disagreed get a small reward `(1 + 0.5 * lr)`.
- **was_fault = false**: agreeing experts get a reward `(1 + lr)`.
- Weights are floored at `min_weight = 0.01` and renormalised so no
  expert is silenced permanently.

Two named constructors:

| Constructor | Experts | Default use |
|-------------|---------|-------------|
| `CacheusSelector::ml_only()` | XGBoost + int8 MLP | Recommended runtime configuration. Wins the sibling Phase 5 sweep at 0.212 mean normalised fault rate. |
| `CacheusSelector::all_5()` | LRU + LFU + SLM-Heuristic + XGBoost + MLP | Ablation experiments only. Loses to `ml_only` (0.427 vs 0.212) because the classical experts dilute the ensemble on the SLM workload. |

Tuning constants (`CACHEUS_DEFAULT_LR = 0.4`,
`CACHEUS_DEFAULT_WINDOW = 200`) match the sibling's Phase 5 sweep.
Accessors (`weights`, `expert_names`, `expert_faults`,
`expert_decisions`, `history_len`) enable runtime introspection for
the upcoming `eviction stats` shell subcommand (M7).

### Eviction-Feedback Tracker

`EvictedContentTracker` records a `ContentKey`
(`pool_type`, `model_id`, `layer_idx`) alongside the evicted
`block_id` and the eviction timestamp. When the allocator later
admits a new block with the same key, `probe_on_alloc` reports a hit
and clears the entry — M6's allocator integration funnels this back
into `update_feedback(_, true)` so CACHEUS learns the eviction was
bad. Entries older than `EVICTION_FEEDBACK_WINDOW_NS` (200 ms
default) are drained as "good" evictions and trigger
`update_feedback(_, false)`.

The tracker is separate from CACHEUS so it can also drive future
non-CACHEUS feedback paths (e.g. a traced ARC variant). `probe_and_report_fault`
and `drain_and_report_good` are the one-call-does-both wrappers M6
invokes from the allocator's slow path.

### Allocator Integration (M6)

`alloc_weights` / `alloc_workspace` now route through
`alloc_with_eviction(pool_id)`:

1. **Fast path**: take the allocator lock, try the pool's free-block
   scan. Success returns immediately.
2. **Slow path** (only when `ai_eviction` is on, and only on
   `OutOfMemory`):
   1. Drain expired tracker entries and fire
      `update_feedback(block_id, was_fault=false)` for each (credits
      good evictions).
   2. Snapshot non-pinned candidates for the requested pool via
      `snapshot_evictable_blocks` and filter by `PoolType`.
   3. If `candidates.is_empty()` (every block pinned): return
      `AllocError::OutOfMemory`.
   4. Ask `ACTIVE_POLICY.select_victim(&candidates)` for a victim.
   5. Free the victim under the pool lock, record the
      `(pool_type, model_id, layer_idx)` key in the tracker, bump
      `evictions_total`.
   6. Retry the allocation. Any stale-handle race on the victim's
      free is tolerated — the retry still succeeds if another slot
      opens up.

`set_metadata(handle, model_id, layer_idx, ...)` probes the tracker
after writing the block's content key. A hit means the caller just
"re-admitted" a content key that was evicted recently, so the tracker
reports it to the active policy via `update_feedback(old_id,
was_fault=true)`. The allocator itself never sees content keys — they
arrive once the caller labels the block — so this split keeps the
feedback loop complete without forcing callers to set metadata before
allocation.

**Lock ordering**: the allocator's `LOCK` and the eviction registry's
`REGISTRY_LOCK` are never held simultaneously. `evict_and_retry`
releases the allocator lock before calling `eviction::select_victim`,
then re-acquires it to free the victim and retry. Feedback callbacks
follow the same pattern.

**Stale victims (#1066).** Because the allocator lock is dropped for
the consult, the chosen block can change before it is freed. Each
candidate's slot generation is captured in the same locked pass as the
snapshot, and the victim is freed with that generation, so a block
freed and reallocated in the window fails with `StaleHandle`. A block
`share`d in the window (a `WeightLease` on another CPU) keeps its
generation, so `refcount <= 1` is re-checked as well; freeing it would
consume the sharer's reference. A stale victim is dropped and the
policy is consulted again over the rest, up to 4 times, after which
the allocation is simply retried. Only a reclaim that actually freed a
slot counts in `evictions_total` and reaches `notify_eviction`.
Before #1066 the generation was re-read live, so neither check could
fire. `update_feedback` routes by the pool encoded in `block_id` bits
24+, so workspace feedback reaches the workspace policy.
Host tests: `mm::model_mem::eviction_tests` (stale, shared and
exhausted victims) and
`mm::weight_cache::tests::classical_policy_fault_rates_match_reference_table`,
which replays the E2E traces and pins the classical rows of the table
below.

`mm::eviction::generated::MODELS_AVAILABLE` is a `const bool` callers
can check to decide whether to fall back to a classical policy when
the real weights are not present.

### Latency Benchmarks (M9)

`rust_eviction_bench_latency_ns(name, iterations)` drives each
policy's `select_victim` 1000 times against a canned 8-candidate
set and returns the average per-call latency in nanoseconds. The
`test_bench_all_policies` Unity test prints numbers for every
registered policy so the values land in each `make test` log.

**QEMU baseline** (aarch64 `virt`, cortex-a76, Release build,
re-captured 2026-05-17 alongside the Pi 5 / Jetson runs below):

| Policy | Default build | Real models (`EVICTION_MODELS=ON`) |
|--------|---------:|---------:|
| first_candidate | 60 ns | 58 ns |
| lru | 75 ns | 279 ns |
| lfu | 109 ns | 342 ns |
| arc | 3,892 ns | 3,764 ns |
| slm | 1,026 ns | 1,287 ns |
| xgboost | 23,419 ns | 240,270 ns |
| mlp | 52,223 ns | 1,877,428 ns |
| cacheus (ml_only) | 100,313 ns | 2,124,355 ns |

QEMU TCG numbers fluctuate with host load and TB-cache warmup; treat
the table as order-of-magnitude rather than tight bounds. The
re-capture is up an order of magnitude on `mlp` / `cacheus` in the
default build (stub generators got slower since the M9 capture) and
~3–4× on `lru` / `lfu` under `EVICTION_MODELS=ON` — neither move
matters for the < 1 µs target evaluation, which lives on real silicon
below.

**Pi 5 hardware** (pi-5-2, BCM2712 Cortex-A76 @ 2.4 GHz, Release
build; captured 2026-05-17 from `test_bench_all_policies` for
[#108](https://github.com/SLM-OS/SLM-Operating-System/issues/108)):

| Policy | Default build | Real models (`EVICTION_MODELS=ON`) |
|--------|---------:|---------:|
| first_candidate | 4 ns | 4 ns |
| lru | 18 ns | 49 ns |
| lfu | 25 ns | 58 ns |
| arc | 497 ns | 497 ns |
| slm | 157 ns | 167 ns |
| xgboost | 4,117 ns | 15,029 ns |
| mlp | 4,157 ns | 129,151 ns |
| cacheus (ml_only) | 8,999 ns | 145,061 ns |

**Jetson Orin Nano hardware** (jetson-nano-1, Cortex-A78AE @ 1.5 GHz
under NS-EL2/VHE, Release build; captured 2026-05-17 from
`test_bench_all_policies` for
[#109](https://github.com/SLM-OS/SLM-Operating-System/issues/109)):

| Policy | Default build | Real models (`EVICTION_MODELS=ON`) |
|--------|---------:|---------:|
| first_candidate | 4 ns | 4 ns |
| lru | 26 ns | 105 ns |
| lfu | 33 ns | 69 ns |
| arc | 621 ns | 627 ns |
| slm | 221 ns | 227 ns |
| xgboost | 6,098 ns | 21,956 ns |
| mlp | 6,170 ns | 174,248 ns |
| cacheus (ml_only) | 13,311 ns | 197,228 ns |

Cortex-A76 (Pi 5, 2.4 GHz) consistently beats Cortex-A78AE (Jetson,
1.5 GHz) — observed Jetson/Pi 5 ratios sit around 1.3–1.5×, a bit
better than the raw 1.6× clock ratio thanks to A78AE's wider issue
width. Real silicon is over an order of magnitude faster than QEMU
TCG on the heavy ML policies (Pi 5 `EVICTION_MODELS=ON` cacheus is
145 µs vs the refreshed QEMU number of 2,124 µs in the table above
— ~15×), confirming the M9 prediction that QEMU's TCG-emulated int8
MLP forward pass was not representative of hardware. The **< 1 µs Cortex-A78 target from
the Phase AI-Eviction TODO is missed on every hardware config**:
xgboost lands at 4–22 µs, mlp at 4–174 µs, cacheus at 9–197 µs. The
classical policies (`first_candidate`, `lru`, `lfu`, `arc`, `slm`) all
stay safely under 1 µs on both platforms in both build configs.
Tree-pruning the XGBoost ensemble and batching the MLP forward pass
are the two known speed-up levers carried over from the sibling
project; tracked as a perf follow-up against the M9 deliverable.

### Storage-backed eviction — end-to-end harness (#979)

The latency tables above time `select_victim` on synthetic candidate
sets; the eviction *quality* numbers (normalised fault rate, page-fault
reduction) come from the sibling `slm-os-page-sim` simulator. Neither
exercises a real eviction-and-reload cycle: the production inference
engine holds a model's weights resident (`engine.rs` reads
`weight_base + offset`) and never faults, and the `model_mem` eviction
pools are otherwise only touched by tests.

`bench eviction-e2e` closes that gap **on real hardware** by replaying
the **simulator's own per-scenario access traces** through the real
pools + the active eviction policy:

```
bench eviction-e2e [--policy <p>|--all] [--weight-mb N]
                   [--workspace-mb N] [--block-kb N]
                   [--read --file <path>]
```

The traces are exported from `slm-os-page-sim` by
`scripts/export_eviction_trace.py` and embedded via `include_bytes!`
(`runtime/src/mm/eviction_trace.bin`, 8 scenarios). Each access carries
the simulator's `(model_id, layer_idx, pool_type)` identity and its
`access_pattern`; a residency miss runs a real `alloc_weights` /
`alloc_workspace` (evicting a victim chosen by the active policy when
the pool is full), and with `--read` a real `vfs_pread` of the block's
bytes from storage. Pools default to the simulator's cache size
(64 weight + 32 workspace blocks ⇒ 128 / 64 MB) so the per-policy fault
rates line up.

**What "fault%" means here.** A *fault* is a **residency miss in the
fixed-capacity weight/workspace pool** — the requested `(model_id,
layer_idx, pool)` block was not currently held in the pool, so the
active policy evicts a victim and the block is brought back in.
`fault% = faults / accesses`; lower is better. This is **cache-residency
accounting, not MMU/demand paging** — the block's bytes are always in
RAM; "resident" means "currently kept in the managed pool." The miss
path marks the block resident (allocates a slot and inserts it into the
residency index) **regardless of `--read`**; `--read` only governs
whether real bytes are physically `vfs_pread`'d into that slot, which
feeds the *latency* measurement and has zero effect on fault accounting.
A re-access is therefore a hit until the policy evicts the block again.
A 100% fault rate means every access missed — e.g. the `adversarial`
loop of 65 distinct blocks cycled through a 64-slot pool, where LRU
evicts exactly the block needed next on every step (blocks are loaded
constantly, but each is kicked out one access too early).

Two fidelity points let the **ML** policies differentiate at all (a
separate fix from the workload diversity that lets the **classical**
policies differentiate — see "Reading the matrix" below):

- **`access_pattern` is threaded through `BlockMeta`** so the
  `predicted_reuse_dist` feature uses the simulator's real 4-branch
  heuristic (SEQUENTIAL/BURST/STRIDED/RANDOM) instead of collapsing to
  recency. Without it the dominant feature (76% of XGBoost gain) is
  constant and the ML policies can't differentiate.
- **Feature-time runs on the simulator's logical-tick base**
  (`SIM_TICK_NS = AI_HORIZON_NS / 1000` per access, via
  `set_clock_override` + `set_eviction_times`). A tight real-ns replay
  loop would otherwise drive `time_since` to ~0 and flatten the recency
  feature.

Implementation: `slm_vfs_pread` FFI, `runtime/src/mm/weight_cache.rs`
(trace parse + residency index + reload-on-miss + logical clock), and
the `rust_eviction_e2e_{scenario_count,scenario_name,trace}` FFI.

**Scope (honest).** This replays *traces*, not a live LLM forward pass
(that maximal version — demand-paging weights during inference — is
tracked in #980). The pool resize is **destructive** to any loaded
model (`rust_model_mem_reinit` frees the backing pages); the bench is a
diagnostic, reboot before inference. Fault *rate* is the quality metric
(comparable to the simulator's normalized table); `--read` adds
hardware-measured reload latency, replacing the previously-assumed
"ms-scale fault" cost.

**Result (`EVICTION_MODELS=ON`, 64+32-block cache, seed-42 traces,
2026-05-22; all eviction runtime blobs cleared so the compiled-in models
are authoritative — `eviction model clear xgboost` + `... cacheus_config`,
see deployment gotcha below).** Per-policy fault% (lower is better).
These are the **deterministic** fault rates (the harness reinitialises
the pool + tracker and resets the policy per scenario — #981 fix below).
Verified **bit-identical on pi-5-2 (Cortex-A76)** for **all 8 policies**
with both runtime blobs cleared (`eviction model clear xgboost` +
`... cacheus_config`), and two back-to-back hardware runs were identical
(the #981 instability — cacheus's adversarial cell swinging 6%→93% — is
gone; it now reads a stable 2%). Scenarios: s0 single_inference,
s1 multi_model, s2 hot_swap, s3 burst_load, s4 mixed_priority, s5
gpu_contention, s6 adversarial, s7 multimodel_skew.

| policy | s0 | s1 | s2 | s3 | s4 | s5 | s6 | s7 |
|--------|---:|---:|---:|---:|---:|---:|---:|---:|
| first_candidate | 55 | 69 | 69 | 66 | 56 | 66 | 4 | 51 |
| lru | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 75 |
| lfu | 79 | 82 | 75 | 54 | 86 | 72 | 100 | **50** |
| arc | 79 | 81 | 75 | 46 | 76 | 72 | **5** | 59 |
| slm | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 75 |
| **xgboost** | **55** | **69** | **69** | **31** | **55** | **66** | **2** | 96 |
| **mlp** | **55** | **69** | **69** | **32** | **56** | **66** | 4 | 98 |
| cacheus | 55 | 69 | 69 | 31 | 55 | 66 | 2 | 98 |

The ML rows above predate later compiled-in model changes; as of
2026-11-02 the host replay and pi-5-1 both give xgboost
`55 69 67 32 51 67 2 62`, mlp `55 69 69 32 56 66 4 98` and cacheus
`55 69 67 32 50 67 2 59` (classical rows unchanged). `--all` currently
hangs Pi 5 partway through (#1074); run one `--policy` at a time.

With its experts un-shadowed (both runtime blobs cleared), `cacheus`
tracks its XGBoost+MLP experts — verified on pi-5-2. On a card with the
autoloaded `eviction-cacheus_config.blob` still active it instead tracks
the classical family (≈76/82/75/54/86/72) — the same runtime-blob shadow
class as #983; clear it with `eviction model clear cacheus_config` to get
the row above.

**Reading the matrix — no single policy wins everywhere.** The earlier
suite was sweep-only (uniform per-block frequency), where recency- and
frequency-based policies provably coincide, so every classical policy
produced *identical* fault counts on every scenario — a table that reads
as "broken" regardless of correctness. The fixed `adversarial` (cyclic
scan now larger than the pool) and the new `multimodel_skew`
(frequency-skewed hot/cold workload) restore the cases where the
policies are *supposed* to diverge, and each policy's character emerges:

- **LRU / SLM-Heuristic** — pure recency; tie at the baseline and fail
  hardest where recency is the wrong signal (100% on the adversarial
  loop, 75% on skew). (SLM tracks LRU exactly here because the harness
  feeds it no priority/active-inference signals — a harness limitation,
  not a policy verdict.)
- **LFU** — ties LRU on the uniform sweeps (no frequency signal to
  exploit) but wins decisively on frequency skew (**50% vs 75%**), its
  home-field workload.
- **ARC** — the standout classical adapter: scan-resistance crushes the
  adversarial loop (**5% vs 100%**) and also helps on burst_load (46 vs
  54), mixed_priority (77 vs 86), and skew (59 vs 75).
- **ML (xgboost / mlp)** — win the in-distribution sweeps (55–69% vs
  79–82%) and the loop (2–4%), but **underperform every classical policy
  on frequency skew (96–98%)**. This is not a bug: the models were
  trained on the original sweep-dominated scenarios and never saw
  frequency skew, so classical LFU's frequency bias beats the learned
  policy out-of-distribution. It is the eviction analogue of a sorting
  algorithm that loses on a pre-sorted array — the simple policy's bias
  happens to match the workload. Retraining with `multimodel_skew` in
  the dataset is a tracked follow-up opportunity, not a correction.

**Parity with the simulator.** Fault% is deterministic and
platform-independent (it falls out of the trace + the policy's victim
choices), so the pi-5-2 numbers are **bit-identical to the QEMU run**
for **all 8 policies** (with both runtime blobs cleared), confirming the
ported policies make the same decisions on real ARM hardware as in
emulation. One policy still diverges from the Python simulator:

- **ARC** diverges sim-vs-hardware: the sim's ARC port degenerates to LRU
  on the loop and skew (100% / 75%), while the SLM-OS ARC port adapts
  (5% / 59%). So "matches the simulator ranking" holds for LRU/LFU/ML but
  **not** ARC.

The previously-reported `cacheus` instability (an adversarial cell that
swung 6%→93% across back-to-back runs) is **fixed** — the harness now
reinitialises the pool + eviction tracker and resets the active policy at
the start of every scenario, so stateful policies (CACHEUS online
weights, ARC ghost lists) start each scenario from an identical state
(see #981 + the determinism note below). Because fault% is now
deterministic *and* platform-independent, the QEMU and pi-5-2 matrices
are the same numbers — a board only adds the reload-*latency* columns
below.

Measured reload latency with `--read` against the SD card: **≈55 µs per
2 KB block** (overhead-dominated floor; larger blocks add transfer).
For context, the learned eviction *inference* costs ~15 µs (XGBoost) to
~130 µs (MLP) on this CPU — so against a 55 µs SD fault, XGBoost
amortizes and the MLP is marginal at small block sizes (see
`docs/design/gpu-policy-models.md` for the GPU path).

**Deployment gotcha + residuals:**
- **A runtime model blob shadows the compiled-in predictor (#983).** A
  runtime blob takes precedence over the compiled-in model
  (`XGBoostPolicy`/`MlpPolicy::score_row` prefer the runtime cache;
  CACHEUS loads its config the same way). A stale/placeholder autoload
  blob — e.g. the 90-byte 1-tree/3-node `parse_single` toy
  `eviction-xgboost.blob` — therefore silently degrades the policy toward
  `first_candidate`. **Resolution (#983, option B — keep OTA, make it
  loud):** `store::activate` now emits a `log_warn` whenever a runtime
  XGBoost / MLP / CACHEUS blob is activated while real models are
  compiled in (`MODELS_AVAILABLE`), at the single activation chokepoint
  that both boot autoload and the shell route through. Runtime OTA model
  replacement is intentionally preserved (no precedence change), so the
  override is a logged event, not a silent one. **Deployment:** the toy
  blobs are not part of the shipped image — they are leftover card state
  (staged at runtime, persisted into `0:/slmstore/autoload/` +
  `blob_autoload.conf`). Remove them from any card that has them; the
  numbers above are with `eviction model clear xgboost` +
  `... cacheus_config` so the compiled-in models are authoritative.
- **CACHEUS instability — FIXED (#981).** Earlier the adversarial cell
  swung 6%→93% across back-to-back runs because the harness reset only
  residency per scenario, leaving the global `EvictedContentTracker`
  (and the pool free-list) carrying state across scenarios and
  invocations while the logical clock reset to 0 — stale future-dated
  tracker entries then fed nondeterministic feedback to stateful
  policies. `weight_cache::reset` now reinitialises the pool + tracker
  every scenario (`model_mem_reinit` clears both) and `run_scenario`
  resets the active pool policies, matching the sibling sim's per-run
  `policy.reset()`. Pinned by
  `test_eviction_e2e_per_scenario_reset_is_deterministic`. The remaining
  #981 item is the on-card config-blob shadow above (cacheus tracking
  classical until `eviction model clear cacheus_config`), not instability.

**GPU dispatch status (as of 2026-10-30) — Jetson plumbing landed;
per-candidate GPU scores on 10 of 10 hardware boots both alone and
alongside the MNIST and sched-MLP helpers after the #1029 whole-VM
reserve; batched dispatch (#1020) GPU-served on hardware, through
both the direct and the registry path;
Pi 5 still CPU-only.** The numbers above are all host-CPU paths. PR-6 of
[`docs/design/gpu-policy-models.md`](design/gpu-policy-models.md)
([#965](https://github.com/SLM-OS/SLM-Operating-System/issues/965))
wires `MlpPolicy` to the 9-op pipeline that `ga10b_cold_pipelines.c`
builds on the cold channel (#1092; first staged by a Linux producer on
the kexec path, PR-5, #968, removed in ADR 0018) through the `slm_gpu_run_eviction_batch` FFI (#1020), and
`MlpPolicy::has_gpu_backend()` now returns `true`. A decision is
offered to the GPU only when **all** of the following hold; otherwise,
and on any dispatch failure, every candidate is scored on the CPU
silently:

- `gpu use inference on` (master toggle) **and** `gpu use eviction on`.
- The active policy is `mlp` or `cacheus`. **CACHEUS offloads only its
  MLP expert** (#965): `CacheusSelector::gpu_batch_features` hands the
  MLP expert's feature rows to the same batched dispatch, and
  `finish_gpu_select` scores that expert from the result while every
  other expert (XGBoost, plus LRU / LFU / SLM-Heuristic in `all_5`)
  scores on the CPU and the weighted vote is unchanged.
  `CacheusSelector::has_gpu_backend()` is `true` whenever the pool
  contains the MLP (both shipped pools do), so `gpu use eviction on`
  under CACHEUS no longer prints "scaffold only". The embedded expert
  (`MlpPolicy::ensemble_expert`) never dispatches on its own, so an
  ensemble decision never runs a dispatch with `REGISTRY_LOCK` held.
  GPU scores are used only if every one is finite and in [0, 1] (the
  producer's sigmoid range); a NaN or out-of-range batch from a bad
  readback is discarded and the expert scores on the CPU, so it cannot
  pin or swamp the weighted vote. Discarded batches (also wrong-length
  or blob-stale ones, for `mlp` too) show as `scores rejected` next to
  the `ok` count in `eviction stats`, since the dispatch itself
  counted them as `ok`.
  On jetson-nano-2 (2026-11-02, `EVICTION_MODELS=ON`, all three helpers
  preserved, the batched eviction producer), `bench eviction-e2e
  --policy cacheus` made one GPU attempt per decision (11 323 of 11 323)
  and 267 were GPU-served at 250 µs on average (216–292 µs, 64 rows),
  the same cost as `mlp`; the rest hit the 50 ms rate limit. With
  `gpu use eviction off` the same replay made 0 attempts over 10 722
  decisions. (That run needed a current producer build: the one in
  `/root/gpu-mnist` predates batching, #1063.)
- `EVICTION_MODELS=ON` with no runtime MLP blob active. The producer
  bakes the compiled-in fp32 weights, so GPU routing is skipped when
  the CPU fallback would score with a different model (the 0.5 stub,
  or an `eviction model load mlp` blob).

**Batched dispatch (#1020).** One dispatch scores a decision's whole
candidate set. The producer stages the pipeline for a fixed batch of
rows (`--batch`, default 64, at most 256); SLM-OS writes one 27-feature
row per candidate and reads back one score per candidate, and the GPU
computes the unused rows and ignores them. No new shaders were needed:
GEMM takes M = batch, add-bias-ReLU takes the batch on `blockIdx.z`,
and sigmoid is element-wise. Either every candidate is scored on the
GPU or, on any failure, every candidate is scored on the CPU; one
argmax never mixes fp32 GPU and int8 CPU scores, and a non-finite GPU
score counts as a failure. A decision with more candidates than the
producer's batch goes to the CPU and is counted as `oversize`; it does
not count toward the #552 circuit breaker, since nothing reached the
GPU. Every dispatch still passes the 50 ms rate limiter
(`GPU_EVICTION_DISPATCH_RATE_LIMIT_NS`), so at most one decision per
window is GPU-served.

**Locking (#1020).** `registry::select_victim` no longer dispatches
under `REGISTRY_LOCK`. The decision runs in three phases: under the
lock the policy hands out its feature rows
(`EvictionPolicy::gpu_batch_features`); the lock is released for the
dispatch; the lock is re-taken and the policy picks from the scores
(`EvictionPolicy::finish_gpu_select`). If a policy swap happened
during the dispatch, the stale scores are discarded and the new policy
decides on its own path. The allocator lock was never held here:
`model_mem::alloc_with_eviction` drops it before `evict_and_retry`,
which snapshots the candidates with their generations and frees the
victim only if its generation and refcount are unchanged (see "Stale
victims" above). The dispatch itself still runs with IRQs
masked behind the GPU try-lock and polls for up to 2 s on a GR fault;
the rate limiter, the try-lock and the circuit breaker bound how often
that happens. Direct callers of `MlpPolicy::select_victim` (the bench
harness) dispatch inline.

**Observability.** `eviction stats` prints
`GPU dispatch: attempts N, ok N, fallback N (rate-limited N, oversize N)`
(one attempt per decision, since boot) and the current `inference` /
`eviction` toggle state; `fallback − rate-limited − oversize` is the
downstream-error count (no handoff, try-lock contention, circuit
breaker, GA10B fault). Counts recorded before #1020 (including the
hardware tables below) are per candidate, not per decision. A second
line, `GPU dispatch time: avg … us, min … us, max … us over N (avg R
rows); first … us incl. bring-up`, times each GPU-served dispatch
(try-lock through output read, the IRQs-masked span), keeping the
first dispatch after boot, which pays for channel bring-up, apart.
`eviction stats gpu-reset` zeroes the counters and steady-state
timing, but not the first-dispatch figure, so a single measurement
window can be read on its own. The first
GPU-served decision after boot logs
`[INFO] eviction GPU fastpath dispatching (kind=EVICTION_QNET, N rows)`
once. The QEMU suite pins the toggle matrix (`test_eviction_gpu_*` in
`kernel/tests/test_eviction.c`: master off + consumer on → CPU, both on
→ one GPU attempt per decision, consumer off → CPU, the same matrix
for CACHEUS, and the runtime-blob guard) through the non-Jetson stub, which counts
attempts and always falls back. The two-phase registry contract
(scores used, dispatch unlocked, stale scores discarded on a policy
swap) is pinned by the `two_phase_*` and `mlp_finish_*` checks in
`rust_eviction_selftest`.

**Batched dispatch on hardware (#1020, 2026-10-30; measured on the former Jetson kexec boot (2026-10-30), not re-measured on UEFI-direct).** One
jetson-nano-2 boot of the #1020 kernel (`EVICTION_MODELS=ON`), with
the batched producer (then `--batch 64`, built on the board) plus the
default MNIST and sched-MLP helpers preserved, `eviction policy mlp`
and both GPU toggles on:

- **Producer self-check (Linux).** All 64 rows matched the fp32 CPU
  reference, worst |gpu − cpu| = 6.0e-8, and row 0 matched
  `expected_score.bin`.
- **`bench eviction`** (direct `select_victim` calls, 8 candidates).
  It logged `eviction GPU fastpath dispatching (kind=EVICTION_QNET, 8
  rows)`. The counters showed 156 attempts, ok 1 and 155 rate-limited,
  with 0 errors and 0 oversize. That is one attempt per decision: the
  same bench counted 1248 = 156 × 8 under per-candidate dispatch.
  Fault rates were identical to the CPU path.
- **`bench eviction-e2e --policy mlp`** (real pools, through
  `registry::select_victim` and its unlocked dispatch phase, 64
  candidates per decision). 12,404 decisions, all offered to the GPU.
  187 were GPU-served and the rest rate-limited, with 0 errors and 0
  oversize. Fault rates matched a CPU-only rerun
  (`gpu use eviction off`) on 7 of 8 scenarios. The other,
  `single_inference`, read 56% against 55%, consistent with 187
  decisions scored in fp32 on the GPU instead of int8 on the CPU.
  Average select latency was 759 µs against 738 µs CPU-only. Both
  numbers are dominated by CPU feature extraction and scoring for 64
  candidates, since only 1.5% of decisions reached the GPU under the
  50 ms window. A per-dispatch GPU latency still needs a dedicated
  measurement (#965).
- **`--batch 256` also works.** The producer self-check passed on all
  256 rows (worst error 6.0e-8). In the e2e replay, 64-candidate
  decisions went through the 256-row pipeline: 204 GPU-served, 0
  errors, 0 oversize, and fault rates identical to the 64-row run.

**GPU dispatch latency (#965, 2026-10-30; measured on the former Jetson kexec boot (2026-10-30), not re-measured on UEFI-direct).** `eviction stats` reports
the wall time of each GPU-served dispatch (`GPU dispatch time`), from
the try-lock through the output read, which is the span run with IRQs
masked. At the time it also showed the per-op split of the last pipeline
dispatch (`Last pipeline ops:`, each op timed to its drain-waiting
semaphore; the per-op timing was removed in #1252).
The numbers are from jetson-nano-2 with the default helpers preserved
and 64-candidate decisions (`bench eviction-e2e --policy mlp`):

| Producer | `--batch 64` | `--batch 256` |
|---|---|---|
| add-bias-ReLU 256 threads/CTA (before #1036) | 0.72 ms | 2.37 ms |
| add-bias-ReLU 32 threads/CTA (#1036, current) | **0.25 ms** | **0.56 ms** |

- **Cause (#1036).** Each add-bias-ReLU op launched one 256-thread CTA
  per output element, i.e. `B × N` CTAs of 8 warps, of which only
  thread 0 does work (H = W = 1). The launch itself was cheap, about
  77 µs total. But it slowed the next op's GEMM about 6× at batch 64:
  GEMM 2 took 313 µs after it, and the same GEMM shape took 8 µs as
  the pipeline's first op. Experiments ruled out data origin
  (CPU- vs GPU-written), page attributes, weight values and GEMM shape.
  - Shrinking those CTAs to one warp (32 or 1 threads; identical
    results) cut GEMMs 2–4 from 313 / 164 / 86 µs to 57 / 33 / 21 µs.
  - Shrinking the grid to one CTA (timing-only, wrong results) took
    them to 9 µs. The remaining gap tracks the CTA count, so a
    feature-major layout with `N` CTAs per layer would close most of
    it.
- **Against the CPU.** A CPU-only `select_victim` over 64 candidates
  averages about 0.74 ms, and that includes the feature extraction
  both paths pay. The GPU dispatch alone is now 0.25 ms, so for
  64-candidate decisions the GPU path is likely the faster one. That
  hasn't been measured end to end, because the 50 ms rate limit lets
  too few decisions through for the run averages to show it. For small
  candidate sets (8 rows) the CPU is still cheaper. Either way it is
  about 250× the 1 µs target #965 asked to re-evaluate.
- **First dispatch.** The first GPU-served dispatch after boot took
  88.6 ms and 84.1 ms on the two boots, all with IRQs masked. A step
  breakdown (#1037) showed inherit 39 ms and channel 42 ms, almost all
  of it about 950 characters of bring-up progress lines written to the
  115200-baud console under the dispatch lock. The DRAM handoff scan
  was cheap when the handoff existed. With those lines suppressed on
  the dispatch path, and the boot scan's handoff record reused instead
  of a rescan, the first dispatch is 4.1 ms: inherit 2.1 ms, channel
  1 µs, warmup 0.75 ms, then the throwaway and real dispatch. Steady
  state is unchanged at 0.72 ms.
- **Select-latency averages are dominated by CPU scoring.** The
  per-run average `select_victim` latency varied between 738 and
  1011 µs. GPU dispatches add only about 15–45 µs to a run's average,
  because the 50 ms window lets few through.

**Hardware status (kexec path, history: removed in ADR 0018).** On 2026-10-29, jetson-nano-2 ran 10 power-cycled
boots of the PR-6 kernel (`EVICTION_MODELS=ON`). Each boot staged the
producer on Linux, ran the Linux kexec helper (both removed in #1252), turned on
`gpu use inference` + `gpu use eviction` + `eviction policy mlp`, and
ran `bench eviction`. The producer's Linux-side self-check passed on
every boot (|gpu − cpu| = 6e-8). After kexec:

| Outcome | Boots |
|---|---|
| GPU-served score (`eviction GPU fastpath dispatching` logged; `eviction stats`: attempts 1248, ok 1, fallback 1247, all rate-limited) | 1 |
| Handoff found and channel inherited, dispatch failed with the #844 `ctxsw_mb6=0x00` "no side effect" class | 6 |
| Handoff found and channel inherited, dispatch failed with FECS_ERROR_PENDING (`mb6=0x15` / `0x21`) | 2 |
| Handoff not found after kexec | 1 |

That is 1/10 end-to-end, and 1/9 given a successful inherit, well
below the roughly 65% per-boot rate #844 records for channel inherit.

A second 10-boot run the same day changed one variable: the kexec helper's
`--no-helper` option, so the eviction producer was the only GPU channel
preserved across kexec (the default also starts the MNIST and
sched-MLP helpers). **8/10 boots served a GPU score**. The two
failures were one FECS_ERROR_PENDING (`mb6=0x5a`) and one "GP_GET did
not advance" (`mb6=0x00`). The handoff was found on all 10 boots.
1/10 versus 8/10 is significant (Fisher exact, two-sided p = 0.0055).
At the time this was read as multiple preserved channels at kexec
breaking each other, and tracked in
[#1029](https://github.com/SLM-OS/SLM-Operating-System/issues/1029).
That reading was superseded the next day; see the root cause below.

**Root cause (2026-10-30).** Neither the helper count nor the eviction
pipeline was the real variable. The boot-time PMM reserve
(`ga10b_handoff_reserve.c`) pinned the buffers each handoff names, but
not the inherited channel's GMMU page tables, nor the shaders, cbufs
and buffers that its QMDs reference. A v6 dispatch relaunches the
helper's own QMDs, so all of those pages must survive. `pmm_init`
writes a `{next, prev}` free-list link into the first 16 bytes of
every free block's head page. On jetson-nano-2 that link was read back
from entry 0 of the eviction channel's PDE2 table, which unmapped the
pushbuffer ("GP_GET did not advance"). It was also read back from
op[0]'s first SASS instruction at VA `0x1ffc010000`, giving SM
`illegal_instr_encoding` and "payload didn't land" with
`gr_intr=0x00200000`. Whether a page is a block head depends on the
rest of the reserve set. That is why changing what else was reserved
(more helpers, #1030's per-kind reserves) moved the pass rate. On the
#1030 kernel the eviction-only rate fell to 0/6, against 8/13 on the
#1022 kernel. The v6 per-op shader reserve was also reading 24-byte
v6 ops as 96-byte v7 ops.

The fix enumerates each inherited channel's whole VM from its inst
block (`ga10b_gmmu_enum_pages`) and reserves every page-table page
and every mapped page. The boot log shows one line per channel, for
example `vm @inst 0x...: 8 tables, 813 pages (3252 KB) in 63
ranges`. With it, the eviction producer alone served a GPU score on
**10/10** boots. The default multi-helper configuration (MNIST +
sched-MLP + eviction channels preserved) served one on
**10/10** boots, against 1/10 before (Fisher exact p = 0.0001).
The kexec helper then no longer needed `--no-helper` for GPU eviction
testing, and staged the producer alongside the default helpers (#1055).
On every failed boot the #552 circuit breaker tripped after three
consecutive failures, and `bench eviction` completed on CPU scoring.
One FECS_ERROR_PENDING boot spent more than 10 minutes in the bench
because each attempt busy-polls to the 2 s timeout. The one successful
boot shows the per-candidate shape described above: the whole bench
fits inside one 50 ms window, so 1 of 1248 candidate scores came from
the GPU.

Earlier, on 2026-05-17, jetson-nano-1 found the
kind=EVICTION_QNET handoff and inherited the channel, but the compute
dispatch faulted inside the GR engine (`gr_intr=0x00080000` =
`FECS_ERROR_PENDING`, `trapped_addr=0x80000000`). This is the same fault
class that blocks W-series oplib dispatch through the rebuilt PDB after
#969 (post-kexec channel-inherit infrastructure) landed. A fix depends on
the FECS context-switch work tracked under
[#844](https://github.com/SLM-OS/SLM-Operating-System/issues/844). Post-kexec
channel inherit succeeded on about 65% of boots on either board before
the #1029 whole-VM reserve (#844, 101/156 `nvgpu run-mnist` boots in
May 2026). On `main` b9de6824, which includes that reserve, it passed
10/10 on jetson-nano-2 (2026-10-30), with bit-identical logits on every
boot (Fisher p = 0.03 against the old rate). That is strong evidence
that most of the residual failures were the same page clobber, but
any hardware claim still needs a multi-boot ratio, not a single run.
Of the #965 hardware criteria:

- ✅ Serial `fastpath dispatching` capture. Met on 2026-10-29 (9 boots
  across the two runs) and on 2026-10-30 (20 more with the whole-VM
  reserve).
- ✅ Toggle gating on hardware. Checked on 2026-10-30 on one
  jetson-nano-2 boot of b9de6824, with the eviction producer plus the
  default MNIST and sched-MLP helpers preserved and `eviction policy
  mlp`. The `eviction stats` attempts counter was read after a
  `bench eviction` in each state:

  | `inference` | `eviction` | GPU attempts added | Path |
  |---|---|---|---|
  | off | off | 0 | CPU |
  | off | on | 0 | CPU |
  | on | off | 0 | CPU |
  | on | on | 1248 (ok 1, 1247 rate-limited, 0 errors) | GPU, `fastpath dispatching` logged |
  | on | off (after GPU use) | 0 | CPU |

  Fault rates were identical in every state (`mlp` 164/368), as
  expected with one GPU score per `select_victim` and the same model
  on both paths.
- ✅ GPU latency and the 1 µs re-evaluation, measured on the batched
  path (#1020): 0.25 ms per GPU-served decision at the default
  `--batch 64` after #1036 (0.71 ms before). The target is missed.
  See §"GPU dispatch latency" above. The
  §"Latency Benchmarks (M9)" table stays CPU-only, because
  `bench eviction` with the toggle on mixes a few GPU-served decisions
  with many rate-limited CPU ones, so it has no clean "Jetson GPU"
  column. The per-dispatch figure is that column's value.

On Pi 5 there is no GPU-side path in any
form: VideoCore is intentionally stubbed and the AI HAT+ (Hailo-8L) is
wedged at boundary IN ch=2 by
[#682](https://github.com/SLM-OS/SLM-Operating-System/issues/682),
plus there is no design pass for eviction-on-Hailo.

### Memory Overhead (M9)

Binary size (QEMU_VIRT Release `slmos.elf`):

| Config | ELF size | Δ vs eviction-disabled build |
|--------|---------:|---------:|
| `DISABLE_EVICTION=ON` | 2,444,536 B | — |
| default build | 2,580,376 B | +135,840 B (~133 KB) |
| `EVICTION_MODELS=ON` | 2,789,944 B | +345,408 B (~337 KB) |

The stripped `slmos.bin` footprint is smaller (+48 KB stubs /
+254 KB real), well under the 2 MB M9 target.

Runtime heap (order-of-magnitude):

- `CacheusSelector::ml_only`: 2 boxed experts + 2 f32 weights +
  counters + a 200-slot `VecDeque<EvictionRecord>`. Upper bound ~8 KB.
- `EvictedContentTracker` (default): 256-slot
  `VecDeque<TrackerEntry>` at 16 B/entry = ~4 KB.
- Classical policies: zero additional heap beyond the `Box`.

Total under 16 KB when CACHEUS is installed.

### Runtime Contracts

A few invariants are load-bearing but non-obvious; they're documented
here so future callers don't trip over them.

- **Task context only.** Every public entry in `mm::eviction::*`
  expects to run from a task. The model_mem spinlock is not IRQ-safe,
  and CACHEUS allocates from the global heap during `select_victim`.
  Do not call `select_victim` / `score` / `update_feedback` /
  `set_eviction_policy` from an interrupt handler.
- **FP / NEON state.** The Rust eviction path uses `f32` arithmetic
  (CACHEUS weight updates, the MLP forward pass, the feature
  extractor's `log1pf` / divisions). This is safe on ARM64 because
  `kernel/arch/arm64/context.S` eagerly saves all 32 NEON registers
  plus `FPCR` / `FPSR` on every context switch (see its
  "Save FPU/SIMD registers (eager save for SLM workloads)" comment).
  The runtime crate is compiled without `-mgeneral-regs-only`, so
  `f32` is a legal ISA-level operation. Kernel C callers that need to
  emit floats directly (e.g. the shell's stats printer) must either
  route through the AI-Sched `FP_CONTEXT_SAVE()` wrappers or use
  integer-encoded values — M7's `expert_weights_bp: [u32; 5]` is an
  example. Test coverage: every `make test` run with eviction enabled
  exercises 91 internal CACHEUS / MLP / feature-extraction checks
  while QEMU's timer preempts; no FP corruption has been observed.
- **Lock ordering.** `alloc_weights` / `alloc_workspace` release the
  allocator `LOCK` before calling `eviction::select_victim`, and
  re-acquire it to free the victim and retry. The registry's
  `REGISTRY_LOCK` is therefore never nested inside the allocator
  `LOCK`. CACHEUS's heap allocations go through the Rust heap's own
  lock (`rust::heap`, IRQ-saving since #1435), a third independent lock
  domain that takes no other lock — no ABBA cycle is possible.
- **Cross-CPU coherency.** `EVICTED_CONTENT_TRACKER` is accessed
  under the allocator `LOCK`. Its cross-CPU visibility inherits from
  the existing model memory pools, which on cacheable Pi 5 memory
  rely on the spinlock's `Acquire` / `Release` semantics (these map
  to `DMB ISH` on ARM64). The same coherency question applies to the
  whole `ModelAllocator` on Pi 5; it is tracked as part of the multi-
  CPU concurrent alloc stress test (#116), not as an eviction-
  specific concern.

### Shell Command (M7)

`eviction` is a shell subcommand modelled on `sched`:

```
slmos> eviction
AI eviction:
  Policy:              LRU
  Models:              trained (xgb + mlp)
  Weight pool:         12 / 128 blocks allocated
  Workspace pool:       3 / 64  blocks allocated
  Evictions (weight):  0
  Evictions (ws):      0
  Evictable candidates (snapshot): 15

slmos> eviction policy
Available eviction policies:
  lru (active)
  lfu
  arc
  slm
  xgboost
  mlp
  cacheus
  cacheus_all5
  first_candidate

slmos> eviction policy cacheus
Switched to policy: CACHEUS

slmos> eviction stats
AI eviction:
  Policy:              CACHEUS
  ...

CACHEUS expert weights (2 experts):
  expert0:  50.00%
  expert1:  50.00%
```

The shell layer lives in `kernel/src/shell_sys.c` (`cmd_eviction`) and
calls into four Rust FFI entry points (`rust_eviction_policy_name`,
`_policy_list`, `_policy_set`, `_get_stats`). Weights cross the FFI in
basis points (0..10000) so the kernel's `-mgeneral-regs-only` C code
stays clear of float arithmetic.

### Public FFI (Phase AI-Eviction M1 / M2)

The C kernel calls Rust through the following entry points. All are
safe to call regardless of the `ai_eviction` feature — the block
tracking fields are always on so baseline and AI builds don't diverge.

**Tracking setters** (always on; return `0` on success, `-1` on error):

| Symbol | Purpose |
|--------|---------|
| `rust_model_touch(handle)` | Bump `access_count` + `last_access_time` |
| `rust_model_set_metadata(handle, model_id, layer_idx, priority)` | Attach identity to a block |
| `rust_model_set_gpu_mapped(handle, mapped)` | Flip the GPU-mapped flag |
| `rust_model_set_dirty(handle, dirty)` | Flip the dirty flag |

**Tracking getters** (always on; sentinels for invalid handles
documented in `kernel/tests/test_eviction.c`):

| Symbol | Sentinel |
|--------|----------|
| `rust_model_get_access_count(handle) -> u32` | `0` |
| `rust_model_get_load_time(handle) -> u64` | `0` |
| `rust_model_get_last_access_time(handle) -> u64` | `0` |
| `rust_model_get_model_id(handle) -> i32` | `-1` |
| `rust_model_get_layer_idx(handle) -> i32` | `i32::MIN` |
| `rust_model_get_model_priority(handle) -> i32` | `-1` |
| `rust_model_is_gpu_mapped(handle) -> i32` | `-1` |
| `rust_model_is_dirty(handle) -> i32` | `-1` |

**Eviction subsystem probes:**

| Symbol | Purpose |
|--------|---------|
| `rust_eviction_enabled() -> i32` | `1` if the `ai_eviction` feature is linked, else `0` |
| `rust_eviction_selftest() -> i32` | Registry round-trip selftest. `0` on success, `-1` on mismatch, `-2` when feature is off |
| `rust_eviction_run_tests() -> i32` | Comprehensive Rust-internal tests for the trait + registry + generated predictors. Returns failure count (`0` on success); `0` without running anything when feature is off. Prints `[PASS]` / `[FAIL]` per test via UART. |
| `rust_eviction_snapshot_count() -> i32` | Count of blocks the active policy would see via `snapshot_evictable_blocks` (allocated AND `ref_count ≤ 1`). Returns `-1` when the feature is off. Used by the M1 snapshot filter test. |

M3 adds classical-policy registration, M4 the ML policies, M5 CACHEUS,
M6 wires the trait into the allocator, and M7 adds the `eviction`
shell command. This document updates as each milestone lands.

### Test Coverage

`kernel/tests/test_eviction.c` registers the **Eviction Policy Tests**
Unity suite (24 tests) alongside the existing `test_suite_model_mem`:

- **Tracking-field FFI** (9 tests, always run):
  - Alloc seeds `load_time`, `last_access_time`, and `access_count = 1`
  - Touch bumps `access_count` and advances `last_access_time`
  - `set_metadata`, `set_gpu_mapped`, `set_dirty` round-trip through the
    getters; invalid handles return documented sentinels; `free()`
    clears tracking; `share()`-ref releases preserve tracking on the
    primary handle.
- **Eviction subsystem** (4 tests, skip cleanly when feature is off):
  - `rust_eviction_enabled()` returns a valid boolean
  - `rust_eviction_selftest()` returns `0`
  - `rust_eviction_run_tests()` returns `0`
  - `rust_eviction_snapshot_count()` honours the evictable-block filter
    (excludes free blocks and pinned blocks with `ref_count > 1`;
    re-admits them on ref drop; returns to baseline on free)
- **Allocator integration (M6)** (4 tests, skip cleanly when feature is off):
  - `test_alloc_evicts_when_full_weights` — eviction path doesn't
    crash when the fill does not reach pool exhaustion
  - `test_alloc_evicts_after_total_fill` — fully drain the workspace
    pool, next alloc evicts (`evictions_total += 1`, new handle valid)
  - `test_alloc_oom_when_all_pinned` — drain + share every block,
    next alloc returns a null handle (no evictable candidates)
  - `test_pool_stats_reports_evictions` — `evictions_total` field is
    readable on both pool-stats snapshots
- **Shell FFI (M7)** (4 tests, always run):
  - `test_policy_name_returns_active` — name buffer null-terminated and
    returns `"LRU"` (feature on) or `"none"` (feature off)
  - `test_policy_list_is_null_terminated` — list points at static
    storage, contains `lru` and `cacheus` tokens when feature is on
  - `test_policy_set_switches_active` — switching lfu → cacheus → lru
    round-trips; unknown name returns -1 and leaves the active policy
    unchanged; feature-off returns -2
  - `test_get_stats_populates_fields` — pool totals sane, snapshot ≥ 0,
    CACHEUS policy populates `cacheus_expert_count = 2` with uniform
    5000 bp weights
- **M8 workload stress** (2 tests, skip cleanly when feature off):
  - `test_memory_pressure_no_leak` — 4-round workspace workload that
    exceeds pool capacity several times over; final `allocated_blocks`
    is 0 and `free_blocks` returns to the pre-test baseline.
  - `test_policy_swap_mid_workload` — LRU → XGBoost → CACHEUS during
    live alloc pressure; name remains valid and no leaks.
- **M9 latency benchmarks** (1 test, skips when feature off):
  - `test_bench_all_policies` — runs `rust_eviction_bench_latency_ns`
    against every registered policy (8 total), prints the QEMU
    numbers to the test log, and asserts each stays under 10 ms per
    call (sanity cap; the < 1 µs hardware target lives in the
    benchmarks table above). Numbers surface in every `make test`
    run with eviction enabled.

`rust_eviction_run_tests()` itself exercises 91 internal invariants (87
when `ai_eviction_models` is off — the int8-vs-f32 cross-check and
the three Python-parity smoke cases are models-only):

- **Registry / trait** (17): default / swap / reset, `FirstCandidatePolicy`
  behaviour, `select_victim` / `score` / `update_feedback` helpers, default
  `score()` impl correctness, `with_active_policy` return values, and a
  5-swap consistency check.
- **Classical-policy parity** (14): LRU evicts oldest, LRU single-
  candidate, LRU score monotonic, LFU evicts least-accessed, LFU breaks
  ties by LRU, SLM evicts workspace first, SLM prefers inactive models,
  SLM fallback is LRU, ARC fallback is LRU, ARC initial accesses fill
  T1, ARC second access promotes to T2, ARC eviction T1→B1, ARC B1
  ghost hit grows p, ARC B2 ghost hit shrinks p, ARC reset clears all
  lists. Cases mirror the sibling parity tests candidate-for-candidate.
- **Audit-pass edge cases** (5): LFU single-candidate, SLM fallback
  with empty active table, LRU repeated-call stability, ARC ghost-list
  overflow trimming, registry `update_feedback` drives ARC's
  `notify_access` (integration through the trait).
- **Generated predictors** (11): `MODELS_AVAILABLE` matches feature,
  `xgb_predict` / `mlp_predict` finite in [0, 1] on three input shapes
  each, stubs return exactly `0.5`.
- **ML policies (M4)** (10 always + 1 gated): `extract_features` shape
  and rank-distinctness, `XGBoostPolicy` / `MlpPolicy` produce valid
  indices and finite scores in [0, 1], victim matches argmax of scores
  for both, and — only under `EVICTION_MODELS=ON` — int8 MLP vs
  float32 MLP decision agreement (≥ 85% across 7 candidate groups).
- **CACHEUS + tracker (M5)** (15): initial uniform weights, weights
  sum to 1 after update, reset restores uniform, min_weight floor
  protects experts after many penalties, `ml_only` / `all_5`
  constructors produce the expected experts, default tuning
  (`lr=0.4`, `window=200`) matches Phase 5, CACHEUS installs and
  selects via the registry, tracker stores / probes / consumes / FIFO-
  evicts / drains entries correctly.
- **M8 workload + feedback** (8, with 3 gated on models): CACHEUS
  adaptation on asymmetric feedback (bad-expert weight drops),
  feedback-loop probe hit fires `update_feedback(_, true)`, probe miss
  fires nothing, window-expiry drain fires `update_feedback(_, false)`,
  rapid-swap stress leaves a valid active policy. Under
  `EVICTION_MODELS=ON`, three Python-parity smoke cases exercise
  the XGBoost + MLP loaded code path.

All suites pass under `make test` on the three supported configs:
`DISABLE_EVICTION=ON`, default build, and `EVICTION_MODELS=ON`.

---

## Open Issues

- ☐🎫 XGBoost eviction on-device vs. trainer numerical equivalence —
  [#932](https://github.com/SLM-OS/SLM-Operating-System/issues/932).
  Adds `bench xgb-equiv-evict` against the producer-side corpus
  (`evict.smb` + `test_vectors_xgb_evict.bin` + `expected_evict.bin`)
  landed in `slm-os-page-eviction` PR #3. Consumer side bundled with
  [#448](https://github.com/SLM-OS/SLM-Operating-System/issues/448).
- ☐🔗🎫 Generalize runtime policy blob formats —
  [#448](https://github.com/SLM-OS/SLM-Operating-System/issues/448).
  Reshapes the eviction-blob envelope (magic/version negotiation,
  feature-schema versioning, reserved-field forward-compat, structured
  reject path). Now absorbs the #932 consumer side: FFI
  `rust_eviction_xgb_predict`, `bench xgb-equiv-evict` shell verb,
  `eviction blob load/activate xgboost`, kernel-side mini-corpus
  regression, and `docs/benchmarks.md` entry. The envelope rework is
  done only when the bundled #932 hardware verification on pi-5-2
  passes.
- ⏸️🔗🎫 Promote XGBoost from opt-in to default eviction policy —
  [#953](https://github.com/SLM-OS/SLM-Operating-System/issues/953).
  Decision-gate ticket. Held (`blocked` label) until #932 closes with
  passing equivalence on pi-5-2. Dependencies also include
  [#110](https://github.com/SLM-OS/SLM-Operating-System/issues/110)
  (x86-64 latency capture; Pi 5 + Jetson captured 2026-05-17 — closes
  [#108](https://github.com/SLM-OS/SLM-Operating-System/issues/108) /
  [#109](https://github.com/SLM-OS/SLM-Operating-System/issues/109)),
  [#116](https://github.com/SLM-OS/SLM-Operating-System/issues/116)
  (multi-CPU stress), and the sibling-repo quality harness
  ([slm-os-page-eviction#2](https://github.com/SLM-OS/slm-os-page-eviction/issues/2)).
- ☐🎫 ML eviction policies miss the < 1 µs Cortex-A78 target —
  [#961](https://github.com/SLM-OS/SLM-Operating-System/issues/961).
  Hardware capture on pi-5-2 / jetson-nano-1 has xgboost at 4–22 µs,
  mlp at 4–174 µs, cacheus at 9–197 µs (see §"Latency Benchmarks
  (M9)" above). Levers: prune the XGBoost ensemble (done — pruned
  200→16 trees; page-sim 5-seed sweep shows hit-rate preserved, see
  #961) and batch the int8 MLP forward pass. The 16-tree baked
  predictor clears the target: `bench xgb-equiv-evict --baked` on
  pi-5-2 (Cortex-A76 @ 2.4 GHz) reports ~300 ns/predict (296–303 ns
  over two runs) at 1000/1000 corpus match — vs ~1.41 ms for the
  blob path (#959) and 4–22 µs for the M9 per-policy capture. The
  baked model was subsequently **retrained on the expanded 8-scenario
  dataset** (#989, root cause: original training data predated
  `multimodel_skew`); in simulation the retrained K=16 hits
  Belady-optimal on `multimodel_skew` (NFR 1.96 → 0.0) with no
  regression elsewhere, so the #953 default-promotion question
  becomes defensible. Hardware re-bench on pi-5-2 confirms equivalence
  and latency hold: 1000/1000 corpus match at ~270 ns/predict (268–271
  ns over two runs) — a touch faster than the pre-retrain 16-tree.
- ☐🎫 Continuous eviction-quality eval harness (sibling repo) —
  [slm-os-page-eviction#2](https://github.com/SLM-OS/slm-os-page-eviction/issues/2).
  Replay xgb / mlp / cacheus / arc / lru through the simulator on
  held-out trajectories; report hit-rate, eviction count, tail-latency
  proxy; CI knob for hit-rate regression. Feeds #953's decision memo.

---

## References

- Sibling reference crate: `slm-os-page-sim/slm_os_integration/` (zero-
  dependency Rust port of the Python simulator, parity-tested).
- Python simulator: `slm-os-page-sim/src/simulator/` — the ground truth
  for workload traces, feature extraction, and policy decisions.
- Phase 5 sweep: `slm-os-page-sim/data/results/RESULTS.md` — why
  `ml_only` (XGBoost + MLP, `lr=0.4`, `window=200`) is the default
  CACHEUS pool.
