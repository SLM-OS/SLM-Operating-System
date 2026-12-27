# AI-Driven Page Eviction

The `ModelAllocator` uses a pluggable `EvictionPolicy` trait to decide
which 2 MB block to evict when the weight or workspace pool is full.
SLM-OS ships classical policies (LRU, LFU, an ARC variant, the SLM
heuristic), two learned predictors trained in the sibling
`slm-os-page-sim` project (a 16-tree XGBoost model and an int8 MLP) and
the CACHEUS adaptive ensemble over them.

This document is the reference for the eviction subsystem: what the
learned policies have been shown to do, build flags, the weight import
flow, the runtime layout, the policies, the allocator integration, the
end-to-end replay bench, GPU dispatch on the Jetson, the shell surface
and the tests. The live tracker for open work is the
[Open issues](#open-issues) section.

---

## Status of the learned policies

**As shipped, the learned eviction policies do not beat simple
eviction.** The eviction benchmark review of 2026-12-14
([`eviction-review-1`](archive/structural/eviction-review-1.md); figures
and links in [`results.md`](results.md#eviction-quality)) found:

- **Out of distribution** (loops, scans, Zipf, phase shifts and mixed
  working sets from the caching literature), the learned policies
  (XGBoost, the MLP) and the CACHEUS ensemble over them fault more than the best simple policy at all 15 points, with
  every 95 % interval excluding zero.
- **In distribution** (fresh instances of the eight page-sim scenarios)
  they beat the best simple policy on four: burst_load by about 7 points
  of fault rate, and adversarial, hot_swap and (MLP only)
  mixed_priority by under 3. None of the four was held out from the
  winning model's training or tuning; hot_swap and mixed_priority do
  not survive a Bonferroni correction. On hot_swap and gpu_contention,
  left out of the training rows, no difference is shown in the pooled
  comparison (per scenario, XGBoost and CACHEUS are better on hot_swap
  and worse on gpu_contention; the MLP, the only model for which both
  are held out, shows no difference on either).
- **The e2e traces are the training traces.** Seven of the eight traces
  embedded for `bench eviction-e2e` are byte-identical to a training
  trace, so the "7 of 8 against LRU, LFU and ARC" figure the project
  quoted before the review is a training-set score (for the MLP, on
  five of the eight: its training data has no adversarial rows and
  predates multimodel_skew).
- **The MLP behaves as "evict the most recently loaded block".** It
  picks that block in 99.7 % of its decisions on the page-sim instances
  and 100 % on real decode traces, and its top score is almost never
  tied, so the choice comes from its scores. The review points to the
  `time_since_load` input (`runtime/src/mm/eviction/features.rs:369`);
  no ablation isolated it. On new instances the MLP is within 0.0005 of
  first_candidate's fault rate on five of eight scenarios. `first_candidate` makes
  the same choice by another route: the allocator is first-fit
  (`MemoryPool::alloc` in `runtime/src/mm/model_mem.rs`), so once the
  pool is full the only free slot is the one just evicted, and candidate
  0 is always the block loaded last.
- **8 of the 27 features are fixed at 0 in the kernel** (19-26, see
  [Feature vector](#feature-vector)); the models were trained with them
  populated. This is a defect and a candidate cause; the review did not
  measure the models with every feature populated on the
  out-of-distribution workloads, so how much of the loss it explains is
  not known.
- **At 64 candidates, decision cost is not the obstacle.** A decision
  costs 18 µs (XGBoost, MLP) to 37 µs (CACHEUS) on the Jetson against a
  1.2 ms 2 MB fill (32-65 µs against 2.8 ms on the Pi 5); the learned
  policies need 1.1-3.0 % fewer faults to pay for themselves, which
  burst_load clears and the out-of-distribution workloads do not. At 256
  candidates the threshold rises to 5.3-7.3 % (XGBoost, MLP) and
  10.3-13.8 % (CACHEUS); only burst_load's wins would clear it, and
  CACHEUS's not at its conservative end. It is a cost model: production images have no
  weight pager (#980), and the measurement build's is described
  [below](#slm-weight-pager-1534).

A second attempt at training was planned in
[#1534](https://github.com/SLM-OS/SLM-Operating-System/issues/1534) and
is not needed by that issue's gate: in the pool just under the largest
model, a simple rule that knows the models' read order closes at least
98 % of the gap between the best shipped policy and perfect eviction on
all ten traces, in offline replay ([below](#slm-weight-pager-1534)).
Which of the review's candidate causes mattered stays open. The rule is
to go into the kernel and be validated on the boards
([#1857](https://github.com/SLM-OS/SLM-Operating-System/issues/1857)).
The learned policies stay opt-in and `lru` stays the default.

---

## Build Flags

Eviction is on by default. The user-facing controls:

| Flag | Adds |
|------|------|
| default build | Trait, registry, classical policies, `first_candidate`, stub ML predictors (`xgb_stub`, `mlp_stub` return 0.5) |
| `EVICTION_MODELS=ON` | The trained 16-tree XGBoost (retrained in #989 on the 8-scenario dataset) and the int8 MLP |
| `DISABLE_EVICTION=ON` | Compiles the eviction framework out entirely |
| `EVICTION_DEFAULT_POLICY=<name>` | Chooses the compiled-in default policy (`lru`, `lfu`, `arc`, `slm`, `cacheus`, ...) |
| `WEIGHT_PAGER=ON` | `slm pager`: SLM weights paged through the weight pool, for measurements ([below](#slm-weight-pager-1534)). OFF in production images, ON in the test kernels. Needs eviction |

No platform turns `EVICTION_MODELS` on by default (`Makefile`,
`EVICTION_MODELS ?= OFF`), so a default image selecting `xgboost` or
`mlp` scores every candidate 0.5. The D1 benchmark images were built
with `EVICTION_MODELS=ON` (see `results.md`). The binary-size cost of
each configuration has not been measured since the model was cut to 16
trees.

`EVICTION_MODELS=ON` requires eviction to stay enabled. CMake enforces
that dependency at configure time: setting `ENABLE_EVICTION_MODELS=ON`
with `DISABLE_EVICTION=ON` aborts with a `FATAL_ERROR`
(`CMakeLists.txt`, the `ENABLE_EVICTION_MODELS` option).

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

> **Promoting an XGBoost model to the baked-in default?** See
> [`eviction-xgboost-graduation.md`](eviction-xgboost-graduation.md):
> this section covers the mechanical import; the graduation doc covers
> the promotion rule, blob-path experimentation, equivalence checks and
> the on-device baked-path check.

The trained models live in the sibling `slm-os-page-sim` project.
Its export pipeline is run first, then the files are staged into the
runtime:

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
   the optional `mlp_policy_f32.rs` (used by cross-check tests and the
   GPU pipeline) from the sibling's `data/export/` into
   `runtime/src/mm/eviction/generated/`.
2. **Rewrites** the sibling's `use crate::mm::eviction_policy::*` path
   to the runtime's `use crate::mm::eviction::policy::*`, and
   substitutes `(expr).exp()` with `libm::expf(expr)` so the code is
   `no_std`-safe. A second comment line is prepended recording the
   import timestamp.
3. **Validates** that `pub fn xgb_predict`, `pub fn mlp_predict`, and
   the MLP weight constants (`W_L1`, `W_L2`, `W_L3`, `W_OUT`) are
   present. Missing required symbols abort the import; missing optional
   ones print a warning.

`--source <path>` overrides the default source directory
(`~/projects/slm-os-page-sim/data/export/`). A compile-time guard
(`runtime/src/mm/eviction/generated/mod.rs`) compares the generated
file's `GENERATED_FEATURE_NAMES` with the runtime's `FEATURE_NAMES` and
stops the build on any difference in count, name or order.

---

## Runtime Layout

```
runtime/src/mm/eviction/
├── mod.rs              # init(), public re-exports (gated on `ai_eviction`)
├── policy.rs           # EvictionPolicy trait, BlockMeta, PoolType,
│                       # BlockFeatures = [f32; 27]
├── registry.rs         # make_policy_by_name, per-pool active policies
│                       # (default LruPolicy), FirstCandidatePolicy,
│                       # select_victim / score / update_feedback helpers
├── lru.rs              # LruPolicy
├── lfu.rs              # LfuPolicy
├── slm_heuristic.rs    # SlmHeuristicPolicy
├── arc.rs              # ARCPolicy (see the note under Classical Policies)
├── features.rs         # extract_features: 15 per-block + 12 global features
├── xgboost.rs          # XGBoostPolicy: runtime blob if active, else
│                       # generated::xgb_predict
├── mlp.rs              # MlpPolicy: runtime blob if active, else
│                       # generated::mlp_predict; GPU dispatch (Jetson)
├── cacheus.rs          # CacheusSelector: weighted expert ensemble
├── tracker.rs          # EvictedContentTracker: feeds CACHEUS's
│                       # update_feedback when an evicted key returns
├── blob.rs             # runtime-blob parser (XGBoost, MLP, CACHEUS config)
├── store.rs            # staged / active / rollback slots per blob kind
├── runtime_xgboost.rs  # predictor for a runtime XGBoost blob
├── runtime_mlp.rs      # predictor for a runtime MLP blob
├── runtime_cacheus.rs  # CACHEUS configuration from a runtime blob
├── research.rs         # eviction-review-1 baselines (test builds only)
└── generated/
    ├── mod.rs          # selects stub vs real; feature-name guard
    ├── xgb_stub.rs     # xgb_predict(_) -> 0.5 when models are off
    ├── mlp_stub.rs     # mlp_predict(_) -> 0.5 when models are off
    ├── xgb_policy_generated.rs   # 16-tree if-else chain
    ├── mlp_policy_generated.rs   # int8-quantised MLP
    └── mlp_policy_f32.rs         # fp32 reference (cross-check tests,
                                  # GPU pipeline weights)
```

The replay used by `bench eviction-e2e`, `bench eviction` and the
review's harness is `runtime/src/mm/weight_cache.rs`.

### Classical Policies

| Policy | Behaviour |
|--------|-----------|
| `LruPolicy` (`lru`) | Picks the candidate with the smallest `last_access_time`; first-index tie break. `score()` returns inverse recency in [0, 1]. |
| `LfuPolicy` (`lfu`) | Picks the smallest `access_count`; LRU tie-break within the tied set. |
| `SlmHeuristicPolicy` (`slm`) | Priority cascade: workspace → inactive-model weights → global LRU. `set_active_inferences(map)` and `bump_active(id, delta)` feed the scheduler signal. |
| `ARCPolicy` (`arc`) | Modelled on Adaptive Replacement Cache (Megiddo & Modha, FAST 2003): four lists (T1, T2, B1, B2) with adaptive `p`, driven by `notify_access` / `notify_eviction`. |
| `FirstCandidatePolicy` (`first_candidate`) | Returns candidate 0. Kept as a trivial policy for tests and as a baseline; under the first-fit allocator it evicts the block loaded last. |

**The shipped `arc` is not ARC as published.** It receives only faults,
not hits, in the replay, and keys its ghost entries on slot ids rather
than block content
([#1528](https://github.com/SLM-OS/SLM-Operating-System/issues/1528)).
The review's `arc_ref` (test builds only, `research.rs`) is the
published algorithm.

`LruPolicy` is the default installed by `mm::eviction::init()`, unless
`EVICTION_DEFAULT_POLICY` names another.

### ML Policies

| Policy | Predictor | Size |
|--------|-----------|------|
| `XGBoostPolicy` (`xgboost`) | `generated::xgb_predict`: 16-tree if-else chain with sigmoid (the first 16 of 200 trees, #961; retrained in #989 on the 8-scenario dataset including `multimodel_skew`) | 16 trees, 809 splits |
| `MlpPolicy` (`mlp`) | `generated::mlp_predict`: int8-quantised MLP, 27→64→32→16→1, sigmoid | 4,417 parameters (4,417 bytes int8; 17,668 bytes fp32 for the GPU) |

Both score every candidate and evict the highest score (`argmax`,
first index on a tie). A runtime blob, when one is active, takes
precedence over the compiled-in model (see the #983 note under
[Deployment notes](#deployment-notes)).

### Feature vector

Both policies funnel their input through `features::extract_features`,
which mirrors the sibling's `FeatureExtractor` + `FeatureNormalizer`
pipeline. `eviction features` prints the names. 27 features per
candidate:

- **15 per-block features (0-14):** `recency_rank/(n-1)`,
  `frequency_rank/(n-1)`, `log1p(access_count)/log1p(1024)`,
  `time_since_access / 1s`, `time_since_load / 1s`, `ref_count`,
  `is_gpu_mapped`, `pool_type`, `is_dirty`, `layer_idx_norm`,
  `model_priority/7`, `model_active_inferences` (11, from the global
  active-inferences table, #122), `access_pattern` (12, threaded
  through `BlockMeta`, #979), `predicted_reuse_dist` (a
  sequential-branch heuristic), `eviction_cost`.
- **12 global features (15-26):** `weight_pool_util`,
  `workspace_pool_util`, `num_loaded_models` (17, from the model
  registry, #122), `total_gpu_mapped/n`, and eight that are **fixed at 0
  in every SLM-OS build** (`runtime/src/mm/eviction/features.rs:416-423`):
  19 `pending_loads`, 20 `avg_model_priority`, 21
  `max_deadline_pressure`, 22 `recent_fault_rate`, 23 `hot_swap_active`,
  24 `req_block_pool`, 25 `req_block_model_id`, 26 `req_block_priority`.

In page-sim training those eight were computed from the simulation, so
in the kernel the models see inputs they were not trained on. The
replay adds two more gaps: every block gets the same priority (4,
`HARNESS_PRIORITY` in `weight_cache.rs`) and none is GPU-mapped, so
`mixed_priority` and `gpu_contention` lose the property they are named
for. Populating every feature, with the kernel and the simulator
agreeing on each, is not scheduled: #1534 ended without new training.

**Time base.** The runtime measures time in nanoseconds; the simulator
uses a logical tick counter. Both `time_since_*` values are normalised
against `AI_HORIZON_NS` (1 s). Access-count normalisation uses a fixed
`log1p(1024)` denominator rather than a running max.

**Candidate order.** Two paths let the order of the candidate list
reach a learned policy's choice
([#1527](https://github.com/SLM-OS/SLM-Operating-System/issues/1527)):

1. **Ranks.** Recency and frequency ranks come from a stable sort
   (`features.rs:306-323`), so blocks with equal `last_access_time` or
   `access_count` are ranked in candidate order. On loops, scans and
   Zipf many blocks share a count; there, shuffling the candidate list
   moves the MLP's fault rate by up to 16.5 points on one trace.
2. **Score ties.** `argmax` keeps the first maximum. XGBoost's top score
   is tied in about 22 % of its in-distribution decisions, and shuffling
   the candidate list moves its fault rate by up to 30 points on one
   trace. The MLP's top score was tied in 1 of 596,231 audited decisions,
   so this path does not affect it.

LRU and Bélády are unchanged by the reversal and the shuffle the review tested, as an
order-free policy must be (eviction-review-1 §8).

### Extending the feature vector

Adding signals beyond the 27 slots needs a schema change on both sides:
`BlockFeatures` and `FEATURE_NAMES` in SLM-OS, the sibling's
`PER_BLOCK_FEATURES` / `GLOBAL_FEATURES`, a retrain of every model, and
a re-import. The compile-time guard above catches a count, name or
order mismatch between the generated files and the runtime. Candidate
kernel-side signals noted in April 2026 (per-CPU utilisation, active
task count, deadline urgency, GPU queue depth) were never wired; the
first step would be to fill the eight zero slots.

### CACHEUS Adaptive Ensemble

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
| `CacheusSelector::ml_only()` (`cacheus`) | XGBoost + int8 MLP | The shipped configuration |
| `CacheusSelector::all_5()` (`cacheus_all5`) | LRU + LFU + SLM-Heuristic + XGBoost + MLP | Ablation experiments |

`ml_only` and its constants were chosen by the sibling's Phase 5 sweep
(`scripts/tune_cacheus.py`, 2026-04-11), which scored the candidates on
the seven page-sim scenarios of that date, the ones held out from
the models' training rows among them. No page-sim scenario is held out
for CACHEUS. Out of distribution it follows its XGBoost expert and loses
with it (eviction-review-1 §2.3, §5.1).

Tuning constants: `CACHEUS_DEFAULT_LR = 0.4`,
`CACHEUS_DEFAULT_WINDOW = 200` (`cacheus.rs`). Accessors (`weights`,
`expert_names`, `expert_faults`, `expert_decisions`, `history_len`)
feed `eviction stats` and `eviction trajectory`.

### Eviction-Feedback Tracker

`EvictedContentTracker` records a `ContentKey`
(`pool_type`, `model_id`, `layer_idx`) alongside the evicted
`block_id` and the eviction timestamp. When the allocator later
admits a new block with the same key, `probe_on_alloc` reports a hit
and clears the entry; the allocator integration funnels this back
into `update_feedback(_, true)` so CACHEUS learns the eviction was
bad. Entries older than `EVICTION_FEEDBACK_WINDOW_NS` (200 ms
default) are drained as "good" evictions and trigger
`update_feedback(_, false)`.

The tracker is separate from CACHEUS so it can also drive future
non-CACHEUS feedback paths (e.g. a traced ARC variant). `probe_and_report_fault`
and `drain_and_report_good` are the one-call-does-both wrappers called
invokes from the allocator's slow path.

### Allocator Integration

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
`share`d or pinned in the window (an inference on another CPU) keeps its
generation, so `is_evictable` is re-checked as well; freeing it would
consume the sharer's reference. A block is evictable when it has a single
reference and no pin. An inference pins its blocks, because after a swap or
unload its own reference is the only one left (#1694). A stale victim is dropped and the
policy is consulted again over the rest, up to 4 times, after which
the allocation is simply retried. Only a reclaim that actually freed a
slot counts in `evictions_total` and reaches `notify_eviction`.
Before #1066 the generation was re-read live, so neither check could
fire. `update_feedback` routes by the pool encoded in `block_id` bits
24+, so workspace feedback reaches the workspace policy.
Host tests: `mm::model_mem::eviction_tests` (stale, shared and
exhausted victims) and
`mm::weight_cache::tests::classical_policy_fault_rates_match_reference_table`,
which replays the E2E traces and pins the classical rows of the
`bench eviction-e2e` table.

`mm::eviction::generated::MODELS_AVAILABLE` is a `const bool` callers
can check to decide whether to fall back to a classical policy when
the real weights are not present.


### Decision latency

`bench eviction-decide [--cands N] [--iters N] [--policy p] [--file f]`
(#1525) times individual `select_victim` decisions per policy over 16
fixed candidate sets (seed `0x5EED_1442`), with the feature clock and
global inputs pinned: 1,000 warm-up decisions, then 20,000 timed ones
(5,000 at 256 candidates). The timer floor (32 ns on the Jetson, 19 ns
on the Pi 5) is printed and included in each sample. It also times the
fill of one 2 MB block, the cost of a fault. Measured on 2026-12-14
(image `03949483`, jetson-nano-1 UEFI-direct and pi-5-2; raw output in
[`evidence/eviction-review-1/decide/`](evidence/eviction-review-1/decide/)),
p50 / p99 in ns:

| candidates | board | first_candidate | lru | lfu | arc | slm | xgboost | mlp | cacheus |
|---|---|---|---|---|---|---|---|---|---|
| 8 | jetson-nano-1 | 32 / 32 | 32 / 32 | 32 / 64 | 288 / 352 | 352 / 416 | 2,688 / 2,784 | 2,752 / 2,848 | 5,888 / 6,080 |
| 8 | pi-5-2 | 19 / 38 | 37 / 56 | 55 / 74 | 592 / 593 | 667 / 686 | 4,462 / 4,574 | 4,593 / 4,704 | 9,833 / 10,204 |
| 64 | jetson-nano-1 | 32 / 32 | 96 / 128 | 96 / 128 | 1,504 / 1,600 | 1,888 / 1,952 | 18,080 / 18,496 | 18,144 / 18,560 | 37,344 / 38,144 |
| 64 | pi-5-2 | 19 / 38 | 148 / 149 | 204 / 223 | 2,889 / 2,982 | 3,555 / 3,575 | 31,592 / 32,130 | 31,685 / 32,259 | 65,000 / 66,148 |
| 256 | jetson-nano-1 | 32 / 32 | 352 / 416 | 384 / 416 | 5,632 / 5,920 | 6,144 / 6,208 | 95,360 / 97,984 | 95,424 / 97,952 | 193,888 / 198,368 |
| 256 | pi-5-2 | 19 / 38 | 481 / 500 | 723 / 796 | 10,574 / 11,259 | 11,926 / 11,963 | 157,630 / 161,297 | 157,556 / 161,222 | 320,445 / 329,334 |

XGBoost and the MLP cost about 280 ns (Jetson) and 490 ns (Pi 5) per
candidate; the 16-tree XGBoost
prediction alone is about 270 ns on the Pi 5 (`bench xgb-equiv-evict
--baked`, see [Open issues](#open-issues)), and the rest is feature
extraction. CACHEUS runs both experts,
so it costs about twice as much. A 2 MB fill (p50) takes 1.22 ms on the
Jetson and 2.80 ms on the Pi 5 as a RAM copy, and 5.23 ms on the Pi 5
as a read through littlefs over RAM; no SD or NVMe reload was measured,
because the VFS has no raw block read.

**Break-even.** Each eviction serves one fault, so a learned policy
pays for its decisions only if it cuts faults by at least
1 − (fill + d_simple) / (fill + d_learned). At 64 candidates against a
RAM-copy fill that is 1.1-1.5 % for XGBoost and the MLP and 2.3-3.0 %
for CACHEUS; at 256 candidates it rises to 5.3-7.3 % and 10.3-13.8 %.
Which measured wins clear it is in
[`results.md`](results.md#eviction-quality).

`rust_eviction_bench_latency_ns(name, iterations)`, the older average
over a canned 8-candidate set, still runs in `test_bench_all_policies`
on every `make test` as a sanity cap (10 ms per call); its QEMU numbers
are not a hardware figure. The May 2026 hardware tables it produced
timed the 200-tree model and are in
[`archive/investigations/eviction-history-2026.md`](archive/investigations/eviction-history-2026.md).

### Storage-backed eviction: end-to-end replay (#979)

The production inference engine holds a model's weights resident
(`engine.rs` reads `weight_base + offset`) and never faults, so SLM-OS
does not demand-page weights today
([#980](https://github.com/SLM-OS/SLM-Operating-System/issues/980)).
`bench eviction-e2e` exercises a real eviction-and-reload cycle instead
by replaying access traces through the real pools and the active
eviction policy:

```
bench eviction-e2e [--policy <p>|--all] [--counts] [--weight-mb N]
                   [--workspace-mb N] [--block-kb N]
                   [--read --file <path>]
```

The traces are exported from `slm-os-page-sim` by
`scripts/export_eviction_trace.py` and embedded via `include_bytes!`
(`runtime/src/mm/eviction_trace.bin`, 8 scenarios, seed 42). Each
access carries the simulator's `(model_id, layer_idx, pool_type)`
identity and its `access_pattern`; a residency miss runs a real
`alloc_weights` / `alloc_workspace` (evicting a victim chosen by the
active policy when the pool is full), and with `--read` a real
`vfs_pread` of the block's bytes from storage. Pools default to the
simulator's cache size (64 weight + 32 workspace blocks, 128 / 64 MB).
`--counts` prints exact fault counts.

**What "fault%" means here.** A *fault* is a **residency miss in the
fixed-capacity weight/workspace pool**: the requested `(model_id,
layer_idx, pool)` block was not held in the pool, so the active policy
evicts a victim and the block is brought back in.
`fault% = faults / accesses`; lower is better. This is
**cache-residency accounting, not MMU/demand paging**: the block's
bytes are always in RAM. The miss path marks the block resident
regardless of `--read`; `--read` only governs whether real bytes are
`vfs_pread` into the slot, which affects latency, not fault counts. A
100 % fault rate means every access missed, as in `adversarial`, a
cyclic scan of 65 distinct blocks through a 64-slot pool, where LRU
evicts exactly the block needed next on every step.

Two fidelity points let the ML policies see the trace's structure:

- **`access_pattern` is threaded through `BlockMeta`**, so the
  `predicted_reuse_dist` feature uses the simulator's 4-branch
  heuristic (SEQUENTIAL/BURST/STRIDED/RANDOM) instead of collapsing to
  recency.
- **Feature time runs on a logical tick** (`SIM_TICK_NS =
  AI_HORIZON_NS / 1000` per access, via `set_clock_override` +
  `set_eviction_times`), so a tight replay loop does not drive
  `time_since` to 0. Since #1522 the replay also pins the loaded-model
  count and active inferences, so the result does not depend on board
  state.

The harness reinitialises the pool and the tracker and resets the
active policy at the start of every scenario (#981), so stateful
policies (CACHEUS weights, ARC ghost lists) start each scenario from the
same state. Fault counts are deterministic and platform-independent:
pi-5-2, jetson-nano-1 and the host replay give the same numbers
(eviction-review-1 §3).

**Result, and what it measures.** The D1 benchmark images
(`EVICTION_MODELS=ON`, 2026-12-06/07) gave, identically on six boots:

| policy | single_inference | multi_model | hot_swap | burst_load | mixed_priority | gpu_contention | adversarial | multimodel_skew |
|--------|---:|---:|---:|---:|---:|---:|---:|---:|
| lru (`slm` gives the same) | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 75 |
| lfu | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 50 |
| arc | 79 | 81 | 75 | 46 | 76 | 72 | 5 | 59 |
| first_candidate | 55 | 69 | 69 | 66 | 56 | 66 | 4 | 51 |
| xgboost | 55 | 69 | 67 | 32 | 51 | 67 | 2 | 62 |
| mlp | 55 | 69 | 69 | 32 | 56 | 66 | 4 | 98 |
| cacheus | 55 | 69 | 67 | 32 | 50 | 67 | 2 | 59 |

**These are training-set scores** (for the MLP, on five of the eight
scenarios; adversarial and multimodel_skew postdate its training data,
and gpu_contention matches no training seed; a training trace here is a
trace in the generated training dataset, and one of the MLP's five,
hot_swap, is a scenario whose rows were left out of its fitting). Six of page-sim's eight generators
draw no random numbers, so every seed gives the same trace, and seven of
the eight embedded traces are byte-identical to a training trace
(eviction-review-1 §2.2). On new instances the MLP is within 0.0005 of
first_candidate's fault rate on five of eight scenarios, and the
learned policies beat the best simple policy on four, by up to about 7
points; none of the four was held out from the models' training or
tuning. The MLP and first_candidate agree here because both evict the
newest block (see [Status](#status-of-the-learned-policies)); the
MLP's 98 % on `multimodel_skew` is the same rule on a frequency-skewed
trace, which its training data predates.

What the table does show about the classical policies:

- **LRU / SLM heuristic** are pure recency here (the replay feeds the
  SLM heuristic no priority or active-inference signal) and fail where
  recency is the wrong signal: 100 % on the adversarial loop, 75 % on
  skew.
- **LFU** ties LRU on the uniform sweeps and wins on frequency skew
  (50 % against 75 %).
- **`arc`** resists the adversarial loop (5 %) and helps on burst_load,
  mixed_priority and skew; it is not ARC as published (#1528).

**The simulator disagrees in places.** Page-sim's Python simulator,
which gives the models every feature, puts the retrained XGBoost at the
optimum on `multimodel_skew` (50.6 %); the kernel replay of the same
trace gives 62.7 %
([#1530](https://github.com/SLM-OS/SLM-Operating-System/issues/1530)).
Its ARC degenerates to LRU on the loop and skew traces where the
kernel's adapts. The two implementations' numbers are not mixed.

**Research harness (#1531).** Host tests in `weight_cache.rs` replay
external trace files (EVT1) through the same path, with test-only
baselines in `research.rs`: `random`, `clock`, `arc_ref` (published
ARC, keyed on block content and fed every access), `load_mru` (evict
the newest load), Bélády's optimum, and a `Permuted` wrapper
(`<policy>@rev`, `<policy>@shuf`) that reverses or shuffles the
candidate list. Their checks against hand-computed traces and an
independent simulator, and the commands, are in
[`evidence/eviction-review-1/MANIFEST.md`](evidence/eviction-review-1/MANIFEST.md).

**Real traces.** `slm trace` (#1526) records every weight-tensor read
and KV-cache access of a forward pass; the review converted Qwen2.5-1.5B
and Llama-3.2-1B decode traces to 2 MiB block accesses and replayed
them at four cache sizes. The MLP matched "evict the newest load" on all
eight points and XGBoost was below the best simple policy on two of
eight. They are access sequences, not paging: SLM-OS keeps the whole
model resident (#980). Detail in
[`results.md`](results.md#eviction-quality).

### SLM weight pager (#1534)

With `WEIGHT_PAGER=ON`, `slm pager on <MB>` makes prompts on the CPU path
read every weight from the 2 MB weight pool instead of the loaded model
(`runtime/src/slm/pager.rs`). All loaded models share the pool. It exists
to measure eviction policies on real accesses with real refill costs; it
saves no memory, because the loaded copy stays.

- **Block.** One pool block holds one 2 MB piece of a GGUF file. The first
  read fills it; a full pool evicts with the active policy (`eviction
  policy weight <name>`).
- **Fill.** From the loaded model in RAM, or with `sd` from the same file
  on the boot FAT partition (Pi 5). The file's place on the card is looked
  up once, and reads go to the block device, not through FatFs. A file of
  another size is refused. The first fill of each block is compared with
  the loaded model, with `--verify-all` every fill.
- **Reads.** A matrix is multiplied in runs of whole rows inside one block;
  a row across a border is copied together first. One block is pinned at a
  time. The embedding reads one row. The output has the same bits as
  without the pager, at any pool size and thread count.
- **Errors.** A block that can't be read, differs from the loaded model or
  finds no victim ends the prompt with no further token. The error is
  printed and counted.
- **Counting.** An access is a run of reads in one block, also across
  tensors and tokens; it is a hit or a fault. A replay of the recorded
  trace that joins such runs gives the same numbers.

`slm pager stats` prints one line:

```
slm pager: state=on source=ram policy=LRU pool_blocks=448 resident=448 accesses=N hits=N faults=N evictions=N fill_bytes=N fill_ns=N fill_p50_ns=N fill_p99_ns=N decide_ns=N straddle_rows=N verified=N verify_fail=N errors=N
```

`fill_ns` is the reading alone, without the policy's decision (`decide_ns`)
and the comparison. The percentiles are within 1/32. The counters stay
after `off`; `reset` empties the pool, zeroes them and resets the policy.
After a change of policy, `reset` gives a clean start.

Limits: no GPU path (`--gpu auto` runs on the CPU while the pager is on,
`--gpu on` is refused) and no KV paging. `on`, `off` and `reset` are
refused while a prompt runs or a session has a GPU program, and `on` while
an ONNX model is loaded; ONNX loads, `bench eviction-e2e` and pool resizes
are refused while it is on. Ctrl-C takes effect between two tokens. The
pool is one physically contiguous allocation of at most 1024 MB, rounded up
to a power of two by the page allocator. With `sd`, a model loaded after
`on` is refused at its first token.

**Traces.** In these images `slm trace save` writes SAT1 version 2, which
has the model's registry slot in each record; version 1 can't tell two
models apart. `scripts/slm-trace-to-evt.py <in.sat> <out.evt>` converts
both versions to EVT1: weights in pool 0 by (model, block), KV in pool 1.
Two sessions on one model share KV blocks there, since the trace has no
session.

**What it measured** (2026-12-24, five cold boots each on pi-5-2 and
jetson-nano-1, the Jetson with `clocks fixed`;
[results](evidence/eviction-pressure-1534/README.md)). Three models took
turns on the CPU path, sharing one pool:

- **If any one model fits the pool, nothing beats LRU by enough to matter
  while a fault is a RAM copy** (1.2 to 1.7 ms): LRU evicts 17 to 21
  blocks/s, and an optimal policy would save 0.3 to 0.4 % of the run (3.8 %
  on the worst recorded trace). LFU and `first_candidate` do badly there: 63
  to 88 % slower than without paging. A slower fill changes this: from the
  Pi 5's SD card an optimal policy would save 9.8 %, and one Jetson trace
  reaches 5 % at 1.7 ms per fault, near the 1.4 ms estimated for NVMe.
- **If the pool is a little under the largest model, it matters:** 437 to
  693 evictions/s, 71 to 91 % slower, and an optimal policy would save 54 %
  (Jetson) to 71 % (Pi 5) of the run against the best policy run on the
  boards.
- **The shipped `arc` would get much of that.** No board ran it; modelled
  offline it is the best shipped simple policy on eight or nine of ten traces
  in this pool, depending on timing. Against the best one an optimal policy
  would save about 15 % (Pi 5) and 10 to 32 % (Jetson, by trace) of the run
  (estimate).
- **A simple rule gets most of the rest on the Pi 5 without learning:** evict
  the blocks of idle models first, then the running model's most recently used
  ones. In offline replay it takes 88 % of that gain on the Pi 5. On the
  Jetson it is worse than `first_candidate` on one of five traces and, by the
  model, worse than `arc` on up to two more. It is not implemented in SLM-OS.
- **A rule that also knows the read order gets almost all of it on both
  boards:** idle models' blocks first, then the running model's block whose
  next use in its fixed read order is furthest away (blocks that hold only
  embedding rows count as furthest). In offline replay it
  closes at least 98 % of the gap between the best shipped policy and perfect
  eviction on all ten traces in this pool, so by the gate set in #1534 no
  policy is trained
  ([replay](evidence/eviction-pressure-1534/results/schedule-aware.md)). It is
  not implemented in SLM-OS, no board has run it, and its own run time is not
  measured; that is
  [#1857](https://github.com/SLM-OS/SLM-Operating-System/issues/1857).
- **A fault costs** 1.23 ms (Jetson) or 1.73 ms (Pi 5) from RAM, 671 ms from
  the Pi 5's SD card. On the Jetson the pager itself costs 17 to 18 % of
  request speed without any eviction.

### Deployment notes

- **A runtime model blob shadows the compiled-in predictor (#983).** A
  runtime blob takes precedence over the compiled-in model
  (`XGBoostPolicy`/`MlpPolicy::score_row` prefer the runtime cache;
  CACHEUS loads its config the same way). A stale or placeholder
  autoload blob therefore silently changes the policy. `store::activate`
  emits a `log_warn` whenever a runtime XGBoost / MLP / CACHEUS blob is
  activated while real models are compiled in (`MODELS_AVAILABLE`), at
  the single activation point that both boot autoload and the shell go
  through. Runtime model replacement is kept; the override is logged,
  not silent. Leftover blobs persisted in `0:/slmstore/autoload/` and
  `blob_autoload.conf` are removed with `eviction model clear <kind>`.
  The e2e figures above assume no runtime blob is active.
- **`--all` hung pi-5-1 partway through in November 2026**
  ([#1074](https://github.com/SLM-OS/SLM-Operating-System/issues/1074),
  open); on pi-5-2 `bench eviction-e2e --all --counts` completed on 3 of
  3 boots on 2026-12-14.
- **The replay needs the model memory to itself.** `bench eviction-e2e`
  resizes the model pools, so it is refused while an ONNX model is loaded
  (`model unload` first) or a pool block is in use (#1868). The pools keep
  the replay's size until a reboot; a model loaded afterwards has that much
  room. A model loaded while the replay runs (`model preload` works in the
  background) can have its weights evicted by it, as by any full pool, and its
  next inference then fails
  ([#1763](https://github.com/SLM-OS/SLM-Operating-System/issues/1763)).
- **`bench eviction` is deterministic since #1522.** It runs on logical
  ticks of 1 ms per access with pinned globals; before the fix XGBoost
  gave 214 faults on some boots and 108 on others (#1442). The fixed
  counts are lru 164, lfu 97, arc 286, slm 164, xgboost 124, mlp 101,
  cacheus 124, identical on three boots each of pi-5-2 and
  jetson-nano-1
  ([`hw-1442/MANIFEST.md`](evidence/eviction-review-1/hw-1442/MANIFEST.md)).

### GPU dispatch (Jetson)

On the Jetson the `mlp` policy, and CACHEUS's MLP expert, can score
candidates on the GA10B GPU. `ga10b_cold_pipelines.c` builds the
eviction pipeline on SLM-OS's own GPU channel at boot (#1092), with a
fixed batch of 64 rows (`GA10B_CP_EVICT_BATCH`,
`kernel/gpu/nvidia/ga10b_cold_pipelines.h`), and `MlpPolicy` reaches it
through the `slm_gpu_run_eviction_batch` FFI (#1020). Design and op
graph: [`design/gpu-policy-models.md`](design/gpu-policy-models.md).
`nvgpu cold check` compares the pipeline's output with the CPU
reference. **No GPU eviction latency or GPU-served ratio has been
measured on this channel**
([#1358](https://github.com/SLM-OS/SLM-Operating-System/issues/1358)):
the figures from the former kexec boot (0.25 ms per 64-row dispatch, and
the boot-reliability runs) are in
[`archive/investigations/eviction-history-2026.md`](archive/investigations/eviction-history-2026.md).
The Pi 5 has no GPU path for eviction.

A decision is offered to the GPU only when **all** of the following
hold; otherwise, and on any dispatch failure, every candidate is scored
on the CPU:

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
  pipeline's sigmoid range); a NaN or out-of-range batch from a bad
  readback is discarded and the expert scores on the CPU, so it cannot
  pin or swamp the weighted vote. Discarded batches (also wrong-length
  or blob-stale ones, for `mlp` too) show as `scores rejected` next to
  the `ok` count in `eviction stats`, since the dispatch itself
  counted them as `ok`.
- `EVICTION_MODELS=ON` with no runtime MLP blob active. The pipeline
  holds the compiled-in fp32 weights, so GPU routing is skipped when
  the CPU fallback would score with a different model (the 0.5 stub,
  or an `eviction model load mlp` blob).

**Batched dispatch (#1020).** One dispatch scores a decision's whole
candidate set. The pipeline is built for a fixed batch of 64 rows;
SLM-OS writes one 27-feature
row per candidate and reads back one score per candidate, and the GPU
computes the unused rows and ignores them. No new shaders were needed:
GEMM takes M = batch, add-bias-ReLU takes the batch on `blockIdx.z`,
and sigmoid is element-wise. Either every candidate is scored on the
GPU or, on any failure, every candidate is scored on the CPU; one
argmax never mixes fp32 GPU and int8 CPU scores, and a non-finite GPU
score counts as a failure. A decision with more candidates than the
batch goes to the CPU and is counted as `oversize`; it does
not count toward the #552 circuit breaker, since nothing reached the
GPU. The same holds when the build has no eviction pipeline (#1870); that
answer also starts the 50 ms window below, so in such a build most
fallbacks are counted as `rate-limited`. Every dispatch still passes the 50 ms rate limiter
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
breaker, GA10B fault). Counts recorded before #1020 are per
candidate, not per decision. A second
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

### Memory overhead

Runtime heap (order-of-magnitude estimate, not measured):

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
  integer-encoded values; `expert_weights_bp: [u32; 5]` is an
  example. Every `make test` run with eviction enabled exercises the
  CACHEUS, MLP and feature-extraction checks of
  `rust_eviction_run_tests` while QEMU's timer preempts.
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
  whole `ModelAllocator`; the caches are coherent across CPUs on the
  Pi 5 and the Jetson (#1193, ADR 0007), so it is not an
  eviction-specific concern.

### Shell Command

`eviction` is a shell command modelled on `sched` (`help eviction` has
the full text):

```
eviction                                 Show summary + per-pool policy
eviction policy                          List policies + per-pool config
eviction policy <name>                   Set both pools to <name>
eviction policy weight <name>            Set weight pool only (#120)
eviction policy workspace <name>         Set workspace pool only (#120)
eviction stats                           Decisions, fallbacks, latency
eviction stats gpu-reset                 Zero the GPU dispatch counters
eviction trajectory [N]                  Last N CACHEUS weight snapshots
eviction features                        Feature-name introspection
eviction model status                    Runtime blob status (per kind)
eviction model load <kind> <path>        Stage a runtime blob from VFS
eviction model activate <kind>           Activate the staged blob
eviction model rollback <kind>           Roll back to the previous payload
eviction model clear <kind>              Clear staged + active for a kind
eviction model autoload status|set|clear  Boot-time autoload config
eviction demo | pressure                 Drive pool pressure (#194)
```

Policy names: `lru`, `lfu`, `arc`, `slm`, `xgboost`, `mlp`, `cacheus`,
`cacheus_all5`, `first_candidate` (`registry.rs`). Lua exposes the same
through `slm.eviction_policy`, `slm.eviction_stats` (safe surface) and
`slm.eviction_set_policy`, `slm.eviction_model_*` (admin only). Benches:
`bench eviction`, `bench eviction-e2e`, `bench eviction-decide` and
`bench xgb-equiv-evict [--baked]`.

The shell layer lives in `kernel/src/shell_sys.c` (`cmd_eviction`) and
calls into four Rust FFI entry points (`rust_eviction_policy_name`,
`_policy_list`, `_policy_set`, `_get_stats`). Weights cross the FFI in
basis points (0..10000) so the kernel's `-mgeneral-regs-only` C code
stays clear of float arithmetic.

### Public FFI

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
| `rust_eviction_snapshot_count() -> i32` | Count of blocks the active policy would see via `snapshot_evictable_blocks` (allocated AND `ref_count ≤ 1`). Returns `-1` when the feature is off. Used by the snapshot filter test. |


### Test Coverage

`kernel/tests/test_eviction.c` registers the **Eviction Policy Tests**
Unity suite (47 `RUN_TEST` entries at the time of writing) alongside
`test_suite_model_mem`. Its groups include:

- **Tracking-field FFI** (always run):
  - Alloc seeds `load_time`, `last_access_time`, and `access_count = 1`
  - Touch bumps `access_count` and advances `last_access_time`
  - `set_metadata`, `set_gpu_mapped`, `set_dirty` round-trip through the
    getters; invalid handles return documented sentinels; `free()`
    clears tracking; `share()`-ref releases preserve tracking on the
    primary handle.
- **Eviction subsystem** (skip cleanly when feature is off):
  - `rust_eviction_enabled()` returns a valid boolean
  - `rust_eviction_selftest()` returns `0`
  - `rust_eviction_run_tests()` returns `0`
  - `rust_eviction_snapshot_count()` honours the evictable-block filter
    (excludes free blocks and pinned blocks with `ref_count > 1`;
    re-admits them on ref drop; returns to baseline on free)
- **Allocator integration** (skip cleanly when feature is off):
  - `test_alloc_evicts_when_full_weights` — eviction path doesn't
    crash when the fill does not reach pool exhaustion
  - `test_alloc_evicts_after_total_fill` — fully drain the workspace
    pool, next alloc evicts (`evictions_total += 1`, new handle valid)
  - `test_alloc_oom_when_all_pinned` — drain + share every block,
    next alloc returns a null handle (no evictable candidates)
  - `test_pool_stats_reports_evictions` — `evictions_total` field is
    readable on both pool-stats snapshots
- **Shell FFI** (always run):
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
- **Workload stress** (skip cleanly when feature off):
  - `test_memory_pressure_no_leak` — 4-round workspace workload that
    exceeds pool capacity several times over; final `allocated_blocks`
    is 0 and `free_blocks` returns to the pre-test baseline.
  - `test_policy_swap_mid_workload` — LRU → XGBoost → CACHEUS during
    live alloc pressure; name remains valid and no leaks.
- **Latency sanity cap** (skips when feature off):
  - `test_bench_all_policies` runs `rust_eviction_bench_latency_ns`
    against every registered policy, prints the QEMU numbers to the
    test log, and asserts each stays under 10 ms per call. It is a
    sanity cap, not a hardware figure; hardware figures come from
    `bench eviction-decide`.
- **GPU toggle matrix and `bench eviction-decide`**: `test_eviction_gpu_*`
  (see [GPU dispatch](#gpu-dispatch-jetson)) and a check that the
  decide bench lists every policy.

The SLM weight pager has its own tests: `runtime/src/slm/pager_tests.rs`
(host: same logit bits as without it, faults against an offline replay,
pins, slot reuse, read errors, a killed prompt),
`kernel/tests/test_slm_pager.c` (the shell verb, two models, the SD path on
a RAM disk) and `scripts/tests/test-slm-trace-to-evt.py`.

`rust_eviction_run_tests()` itself contains 182 `check!` sites
(`runtime/src/lib.rs`; some are models-only, such as the int8-vs-f32
cross-check and the Python-parity smoke cases). The groups, with the
counts recorded in April 2026:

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
- **ML policies** (10 always + 1 gated): `extract_features` shape
  and rank-distinctness, `XGBoostPolicy` / `MlpPolicy` produce valid
  indices and finite scores in [0, 1], victim matches argmax of scores
  for both, and — only under `EVICTION_MODELS=ON` — int8 MLP vs
  float32 MLP decision agreement (≥ 85% across 7 candidate groups).
- **CACHEUS + tracker** (15): initial uniform weights, weights
  sum to 1 after update, reset restores uniform, min_weight floor
  protects experts after many penalties, `ml_only` / `all_5`
  constructors produce the expected experts, default tuning
  (`lr=0.4`, `window=200`) matches Phase 5, CACHEUS installs and
  selects via the registry, tracker stores / probes / consumes / FIFO-
  evicts / drains entries correctly.
- **workload + feedback** (8, with 3 gated on models): CACHEUS
  adaptation on asymmetric feedback (bad-expert weight drops),
  feedback-loop probe hit fires `update_feedback(_, true)`, probe miss
  fires nothing, window-expiry drain fires `update_feedback(_, false)`,
  rapid-swap stress leaves a valid active policy. Under
  `EVICTION_MODELS=ON`, three Python-parity smoke cases exercise
  the XGBoost + MLP loaded code path.

All suites pass under `make test` on the three supported configs:
`DISABLE_EVICTION=ON`, default build, and `EVICTION_MODELS=ON`.

---

## Open issues

- ☐🎫 The schedule-aware rule in the kernel, validated on the boards; so
  far it exists only in offline replay —
  [#1857](https://github.com/SLM-OS/SLM-Operating-System/issues/1857).
- ☐🎫 Learned policies break ties by candidate slot order (stable-sort
  ranks; first-index argmax, which matters for XGBoost) —
  [#1527](https://github.com/SLM-OS/SLM-Operating-System/issues/1527).
- ☐🎫 The shipped `ARCPolicy` sees only faults and keys on slot ids, so
  it is not ARC as published —
  [#1528](https://github.com/SLM-OS/SLM-Operating-System/issues/1528).
- ☐🎫 The kernel's XGBoost gives 62.7 % on `multimodel_skew` where
  page-sim's reaches the optimum (50.6 %) —
  [#1530](https://github.com/SLM-OS/SLM-Operating-System/issues/1530).
- ✅ `model_mem`'s slot generation had 8 bits, so a handle that went stale
  256 reuses ago validated again; it has 32 bits now —
  [#1524](https://github.com/SLM-OS/SLM-Operating-System/issues/1524).
- ⏸️🎫 Promote XGBoost from opt-in to the default eviction policy —
  [#953](https://github.com/SLM-OS/SLM-Operating-System/issues/953).
  The review answers it for now: XGBoost loses to the best simple
  policy on every out-of-distribution point. Promotion follows #1534's
  rule (see
  [`eviction-xgboost-graduation.md`](eviction-xgboost-graduation.md#when-to-graduate)),
  not a comparison with LRU on the e2e traces.
- ☐🎫 Demand-paged weights during live inference, which would make
  eviction matter for real inference —
  [#980](https://github.com/SLM-OS/SLM-Operating-System/issues/980).
- ☐🎫 GPU eviction latency and GPU-served ratio on the UEFI-direct cold
  channel —
  [#1358](https://github.com/SLM-OS/SLM-Operating-System/issues/1358).
- ☐🎫 `bench eviction-e2e --all` hung pi-5-1 mid-run (completed on
  pi-5-2 on 2026-12-14) —
  [#1074](https://github.com/SLM-OS/SLM-Operating-System/issues/1074).
- ☐🎫 Continuous eviction-quality evaluation in the sibling repo —
  [slm-os-page-eviction#2](https://github.com/SLM-OS/slm-os-page-eviction/issues/2).

Closed: XGBoost on-device equivalence (#932, `bench xgb-equiv-evict`)
and the runtime blob envelope (#448). The 16-tree baked predictor
matched the trainer on 1000/1000 corpus vectors at about 270 ns per
prediction on pi-5-2 after the #989 retrain (commit `2b0b5124`);
[#961](https://github.com/SLM-OS/SLM-Operating-System/issues/961), the
< 1 µs target, was closed on that per-prediction figure. A
whole decision, with feature extraction for every candidate, costs more
(see [Decision latency](#decision-latency)).

---

## History

Earlier versions of this document stated results that the review has
since re-read. They are kept here, dated, so that older references make
sense:

- **"The learned policies win the in-distribution sweeps" (2026-05-22
  and 2026-11-02).** The e2e table showed XGBoost, the MLP and CACHEUS
  below LRU, LFU and ARC on most scenarios. Those were scores on the
  training traces (see the e2e section); the 2026-05-22 table is in the
  archive file below.
- **"The retrained K = 16 XGBoost hits Bélády-optimal on
  `multimodel_skew`" (#989, 2026-05-26).** True in page-sim's Python
  simulator, with every feature populated. The kernel replay of the same
  trace gives 62.7 % against LFU's and Bélády's 50.6 % (#1530).
- **"CACHEUS `ml_only` wins the sibling Phase 5 sweep at 0.212 mean
  normalised fault rate, against 0.427 for `all_5`" (2026-04).** A
  simulator score on scenarios the sweep also tuned on; no scenario was
  held out.
- **"The dominant feature (76 % of XGBoost gain) is
  `predicted_reuse_dist`."** A statistic of the pre-retrain sibling
  model; not re-derived for the shipped 16-tree model.
- **"XGBoost lands at 4-22 µs per decision and misses the < 1 µs
  target" (2026-05-17).** Measured with the 200-tree model. The
  16-tree prediction is about 270 ns; a 64-candidate decision is about
  18 µs on the Jetson.
- **GPU dispatch on the former Jetson kexec boot (2026-10-29 to
  2026-11-02):** 0.25 ms per 64-row dispatch after #1036, the
  boot-reliability runs and their root cause (#1029). Not re-measured
  on UEFI-direct (#1358).

The May 2026 latency tables, the kexec-era GPU measurements and the
2026-05-22 e2e table are in
[`archive/investigations/eviction-history-2026.md`](archive/investigations/eviction-history-2026.md).
The original Phase AI-Eviction TODO is
`docs/archive/todos/TODO - PHASE AI-Eviction.md`.

---

## References

- Eviction benchmark review:
  [`archive/structural/eviction-review-1.md`](archive/structural/eviction-review-1.md),
  evidence in [`evidence/eviction-review-1/`](evidence/eviction-review-1/).
- Results summary: [`results.md`](results.md#eviction-quality).
- Sibling reference crate: `slm-os-page-sim/slm_os_integration/`
  (zero-dependency Rust port of the Python simulator, parity-tested).
- Python simulator: `slm-os-page-sim/src/simulator/`, the source of the
  workload traces, feature extraction and training data. Its split
  (`src/training/dataset.py`) holds `hot_swap` and `gpu_contention` out
  of the training rows.
- Online-learning status: [`eviction-online-retraining.md`](eviction-online-retraining.md).

*Last updated: 25 December 2026*
