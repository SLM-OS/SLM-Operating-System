# Eviction benchmark review 1 (2026-12-14)

The review asks two questions about SLM-OS's learned page-eviction policies:

1. Do they fault less than simple policies, on workloads that can tell policies apart?
2. Does their decision cost pay for itself?

The policies under review are XGBoost, the eviction MLP and the CACHEUS ensemble, with the SLM heuristic alongside. The method was fixed before any result was seen:

- every baseline is checked against a hand-computed or independently simulated trace;
- held-out and out-of-distribution results are reported apart from in-distribution ones;
- a policy is called **better** only where a 95 % interval of its fault-rate difference against the best simple policy excludes zero.

Shipped policies and weights were not changed or retuned. A negative answer is a valid outcome.

**Review.** A blind critic (a separate Fable 5.2 session) checked this report against the method. It recomputed Bélády on its own traces, cross-checked every baseline with its own simulator, re-ran the replay and the statistics, and read the real traces against the GGUF tensor layout.

- **Round 1: FAIL, 12 defects.** Among them: held-out labels, duplicate page-sim instances, the MLP mechanism, and an undisclosed feature shift.
- **Round 2: PASS.** It left five minor residuals, fixed in this version.

The Dissent (§12) records what round 1 changed.

Evidence, generators and raw output are under [`docs/evidence/eviction-review-1/`](../../evidence/eviction-review-1/), and [`MANIFEST.md`](../../evidence/eviction-review-1/MANIFEST.md) lists every run with its build, board, seeds and command. This document edits no user-facing doc: §9 proposes wording for the owner to accept or not.

## Contents

1. Verdict
2. Audit: the eight scenarios, first_candidate, training and test
3. #1442: the non-determinism and its fix
4. Method: baselines, workloads, statistics
5. Results by workload family
6. Real traces from SLM-OS inference
7. Decision cost on hardware and break-even
8. The candidate-order control
9. Proposed wording (README research section, batch 6 docs, results.md)
10. Issues filed
11. Board changes
12. Dissent

## 1. Verdict

**The learned policies do not beat simple eviction in general.** On every out-of-distribution workload from the caching literature they fault more than the best simple policy at that point (15 of 15 points, every interval excludes zero). On some they fault more than random eviction does:

- loops larger than the cache;
- scan pollution;
- Zipf at three skews;
- recency/frequency phase shifts;
- mixed working sets.

**In distribution they win four scenarios, three of them by a little.** In distribution means fresh, distinct instances of the project's own scenario generators, at new seeds with jittered parameters, none equal to a training trace.

- Better than the best simple policy (interval excluding zero):
  - **burst_load:** XGBoost, the MLP and CACHEUS, about 7 points of fault rate below random eviction (the best simple policy there). This is the one large win.
  - **adversarial:** XGBoost and CACHEUS, 0.8 points below load_mru.
  - **hot_swap:** XGBoost and CACHEUS, 2.4-2.8 points below first_candidate.
  - **mixed_priority:** the MLP, 0.13 points below first_candidate.
- Of these, burst_load and adversarial survive a Bonferroni correction; hot_swap and mixed_priority do not.
- Elsewhere there is no difference, or the learned policy is worse. The MLP's mean fault rate is within 0.0005 of first_candidate's on five of the eight scenarios. On multimodel_skew all four learned policies are worse than LFU, and the MLP faults on 98 % of accesses.

**No learned win comes from a scenario held out from everything.** hot_swap and gpu_contention were left out of the training rows (`TEST_SCENARIOS`), but the shipped models were not tuned without them:

- XGBoost's tree count (K = 16) was chosen on all eight scenarios.
- CACHEUS's learning rate, window and expert pool were swept on the seven scenarios that existed on 2026-04-11, hot_swap and gpu_contention among them.
- Only for the MLP are the two scenarios held out as far as the training repository shows. There the MLP shows no difference from first_candidate.

So the hot_swap wins are in-distribution results for tuned models, not generalization (§2.3).

**The MLP behaves as "evict the most recently loaded block".**

- It picks that block in 99.7 % of its decisions on the page-sim instances, and in 100 % on the real traces. The newest block alone holds its top score; the top score was tied in 1 of 596,231 audited decisions (§2.2).
- first_candidate makes the same choice by another route: the allocator is first-fit, so once the pool is full, candidate 0 is the block loaded last.
- That is why the two match on five of eight scenarios and on the real traces. They are the same policy, reached once by training and once by accident.
- Candidate order is not how the MLP gets there. Shuffling the list moves the MLP's fault rate by at most 0.73 points on the scenario traces. On loops, scans and Zipf it moves more, up to 16.5 points, through tied ranks in its input features (§8).

**On real inference traces the pattern repeats.** These are the Qwen2.5-1.5B and Llama-3.2-1B decode traces captured on jetson-nano-1, replayed at 25, 50, 75 and 90 % of their working sets (§6). There is one trace per point, so no intervals and no verdicts:

- The MLP's fault rate equals load_mru's ("evict the newest load") on all eight. first_candidate equals it to four decimal places on five and exactly on one.
- XGBoost is below the best simple policy on two of eight: Qwen at 50 % (0.456 against 0.486) and at 90 % (0.074 against 0.076). It is above on six, by up to 0.17.
- CACHEUS is below on one of eight, and the SLM heuristic on none.
- The best simple policy changes with the cache size: ARC or arc_ref at 25 % and on Llama at 50 %, load_mru or first_candidate everywhere else.
- At 25-50 % the best policy at each size is 4 to 16 points above Bélády.

**Decision cost is not the obstacle; fault quality is.** Against a 2 MB fault fill (1.2 ms on the Jetson, 2.8 ms on the Pi 5), at the 64-block weight pool:

- XGBoost or the MLP must save about 1.1-1.5 % of faults to pay for their decisions, and CACHEUS 2.3-3.0 %.
- burst_load clears that even at the interval's conservative end (about 9 %).
- XGBoost clears it at the conservative end on adversarial (2.5 %) and hot_swap (1.9 %).
- CACHEUS clears it on adversarial and hot_swap by the point estimate only.
- The MLP's mixed_priority gain (0.24 %) does not clear it at all.
- The losses need no cost model.

**The replay does not give the models every feature they were trained with** (§4.4). Eight of the 27 inputs are hard-wired to zero in the kernel's feature extractor, in every SLM-OS build, not only in this replay. The replay also gives every block the same priority and no GPU mapping, so mixed_priority and gpu_contention lose the property they are named for. This applies to every kernel-side figure in the project, including the shipped e2e bench.

In plain language: the shipped MLP is a fixed "evict the newest block" rule. XGBoost and CACHEUS are rules tuned on the project's own eight scenarios. On fresh instances of those scenarios they sometimes beat the best simple policy, and by a useful margin on one. Away from them they are worse than LRU, LFU or random.

## 2. Audit

### 2.1 The eight scenarios

The scenarios come from slm-os-page-sim `src/simulator/workload.py`. Its docstrings are quoted in the "pattern" column. The "should favour" column states what the trace structure rewards. The "measured best simple" column comes from the train-exact table in §5.2, which uses the kernel's embedded traces (weight pool 64 blocks, workspace 32).

| scenario | pattern (generator) | should favour | measured best simple | Bélády |
|---|---|---|---|---|
| single_inference | "Sequential layer sweep repeated for multiple inference passes", workspace per inference | a loop larger than the cache: evict-newest (MRU) | first_candidate 55.7 % | 55.4 % |
| multi_model | "Multiple models with interleaved concurrent inference" | interleaved loops: MRU | first_candidate 69.8 % | 58.4 % |
| hot_swap | "Model hot-swap mid-run": old model, then a new one | loop, then a phase change: MRU with adaptation | first_candidate 69.3 % | 62.5 % |
| burst_load | baseline inference plus "periodic bursts" of extra allocations | scan resistance: never keep burst blocks | random 41.1 % | 31.9 % |
| mixed_priority | high- and low-priority models concurrently, deadline pressure | priority-aware eviction; the replay carries no priority (§4.4) | first_candidate 56.3 % | 44.3 % |
| gpu_contention | "GPU-mapped block constraints" | keep GPU-mapped blocks; the replay carries no GPU flag (§4.4) | first_candidate 66.9 % | 64.0 % |
| adversarial | "Cyclic scan over pool_size + 1 blocks (defeats LRU)" | MRU (LRU faults on every access) | random 4.2 % (first_candidate 4.3 %) | 2.8 % |
| multimodel_skew | a hot model's working set reused, plus one-shot scans of cold models | frequency: LFU | LFU 50.6 % (= Bélády) | 50.6 % |

Six of the eight are loops of one form or another. That is why one fixed position, evicting the newest block, fits most of them.

### 2.2 Why first_candidate matches the MLP on 6 of 8

**The candidate order is slot order.** `evict_and_retry` (`runtime/src/mm/model_mem.rs:896`) builds the candidate list with `snapshot_pool_candidates`, a walk of the pool's slots from 0 upward. `MemoryPool::alloc` (`model_mem.rs:276-300`) is first-fit. It puts a new block in the lowest free slot and stamps `load_time = last_access_time = now`, `access_count = 1`.

**first_candidate is "evict the newest block".**

- `FirstCandidatePolicy` (`runtime/src/mm/eviction/registry.rs:156-166`) returns 0.
- Once the pool is full, the only free slot is the one just evicted, slot 0, so the next load goes back into slot 0, and the next eviction takes it again.
- After its first decision the policy therefore always evicts the block loaded last, and the other 63 slots stay frozen.

[`audit/first_candidate_excerpt.txt`](../../evidence/eviction-review-1/audit/first_candidate_excerpt.txt) shows it on the embedded single_inference trace. It is written by the ignored test `audit_first_candidate_excerpt` in `runtime/src/mm/weight_cache.rs`. An excerpt:

```
decision 0: 64 candidates; newest load tick 82, oldest last-access tick 4
*   0    0     2     0         4         4     1  <- LRU
   63   63     2    63        82        82     1  <- newest load
decision 1: 64 candidates; newest load tick 83, oldest last-access tick 5
*   0    0     2    64        83        83     1  <- newest load
    1    1     2     1         5         5     1  <- LRU
decision 200: 64 candidates; newest load tick 414, oldest last-access tick 248
*   0    0     2   134       414       414     1  <- newest load
```

(columns: `*` victim, index, slot, model, layer, load tick, last-access tick, count)

Decision 0 evicts the LRU block. Every later decision evicts the block loaded one tick before. The test `first_candidate_evicts_the_most_recently_loaded_block` asserts this on all eight embedded scenarios, for both pools. It also asserts that a probe policy doing exactly that gets first_candidate's fault count.

The research baseline `load_mru` makes the same choice from `load_time`, with no reference to slot order. It equals first_candidate on:

- 6 of the 8 train-exact traces (largest difference 39 faults);
- 62 of 80 page-sim instances (largest difference 49 faults).

**Why the MLP matches it: the MLP also evicts the newest block, chosen from its features.** The ignored test `audit_learned_decisions` (`runtime/src/mm/weight_cache.rs`, PR #1532) wraps a learned policy in a probe. The probe scores each candidate list through the policy's own `score()`, the same path `select_victim` takes, and records what the victim was. [`results/learned-decisions.md`](../../evidence/eviction-review-1/results/learned-decisions.md) (raw: `results/learned-decisions.csv`):

<!--DECISIONS-->

The MLP's top score was tied in 1 of 596,231 audited decisions, and in 99-100 % of its decisions the newest block alone holds it (92 % on scans). So the MLP chooses "the newest block" from its features, through its `time_since_load` input (`features.rs:370`). It does not get there by falling through to candidate 0. first_candidate reaches the same victim because first-fit puts the newest block at candidate 0. That is why the two policies match. Index 0 is only a third of the MLP's choices on the page-sim instances, and almost none on the families and real traces, where the newest block sits elsewhere in the list.

**Candidate order still reaches the learned policies, through two channels.**

1. **Ranks.** `extract_features` (`runtime/src/mm/eviction/features.rs:306-323`) ranks recency and frequency with a stable sort, so equal `last_access_time` or `access_count` values get ranks in candidate order. On loops, scans and Zipf many blocks share an access count, so a permuted list changes the MLP's inputs and occasionally its choice.
2. **Score ties.** `argmax` (`runtime/src/mm/eviction/mlp.rs:150`) keeps the first maximum. This almost never matters for the MLP: its top score was tied in 1 of 596,231 decisions. XGBoost's top score is tied in 22 % of decisions on the page-sim and train-exact traces, where its choice therefore depends on order.

**The candidate-order control** (§8) measures both channels:

- Reversing or shuffling the list changes LRU and Bélády on 0 of 133 traces, as for any order-free policy. A shuffle changes first_candidate on 131 of 133.
- On the page-sim and train-exact traces a shuffle moves the MLP by at most 0.73 points of fault rate on any trace. It moves XGBoost by up to 30 points: this is the tie channel.
- On loops, scans and Zipf a shuffle moves the MLP by up to 16.5 points on one trace: this is the rank channel. On loops and scans the shuffle lowers the MLP's total faults (by 14 % and 19 %).
- The counts of traces that changed (107 of 133 reversed, 89 shuffled, for the MLP) say nothing about size; the largest change per group is in §8.

**The embedded traces are the training traces.** [`audit/trace_overlap.txt`](../../evidence/eviction-review-1/audit/trace_overlap.txt), from `audit/trace_overlap.py`, shows:

- six of page-sim's eight generators draw no random numbers, so every seed gives the same trace;
- the kernel's embedded e2e traces (seed 42) are byte-identical to the training traces for those six;
- multi_model matches training seed 42;
- gpu_contention matches no training seed.

So `bench eviction-e2e`, the source of the "7 of 8" headline, replays the training generators' own traces for seven of its eight scenarios. For XGBoost, trained on the current dataset, that headline is a training-set score. For the MLP it is a training-set score on five: its training data predates the change that gave adversarial eviction decisions, and multimodel_skew (§2.3).

### 2.3 Training and test

The split is quoted from `johnjezl/slm-os-page-sim` at `485e2c2`:

- `src/training/dataset.py:20-21`: `# Held-out scenarios for the test set (unseen workloads)` / `TEST_SCENARIOS = {"hot_swap", "gpu_contention"}`.
- `train_val_test_split` (`dataset.py:94-125`): "Test set: all rows from held-out scenarios (hot_swap, gpu_contention). Train/val: remaining rows, split by eviction_id (not by row)". Seeds come from `scripts/generate_dataset.py:89`, `[42, 123, 456, 789, 1337][:num_seeds]`.
- `scripts/train_all.py:68-80`: XGBoost and the MLP are both trained on `train_data` from that split, with validation for early stopping. The 5-fold `cross_validate_xgb` reports AUC only; it saves no model.

Training, selection and tuning per model. A scenario is held out only if it reached neither the training rows nor any choice of the shipped configuration:

- **MLP.** Exported in `fae478e` (2026-04-11), before page-sim `24b947e` (2026-05-23).
  - That commit added multimodel_skew. It also changed adversarial's `pool_size` from 32 to 64: at 32 the scan fit in the 64-block pool, so adversarial produced no eviction decisions to train on. `data/traces/eviction_events.pre989.parquet` has no adversarial rows. **Both are out of distribution for the MLP.**
  - Its training excluded hot_swap and gpu_contention through the split above. No later selection step is visible in the repository, so **these two are held out for the MLP**, as far as the repository shows.
  - The shipped int8 weights could not be regenerated bit for bit: two retrains from the repository (plain and DAgger) gave different weights. The exact training run is therefore not reproducible.
- **XGBoost.** Retrained in #989 on the regenerated 8-scenario dataset ("CV mean AUC 0.988", `train_all.py`'s output), so its training rows exclude hot_swap and gpu_contention.
  - The shipped model keeps the first 16 of 200 trees. K = 16 was chosen with `scripts/benchmark_xgb_kprune.py`, which evaluates every scenario (`all_scenario_names()`, line 121; #961, `docs/eviction.md` around line 1178).
  - Its K-sweep (`data/results/kprune_retrained/kprune_pivot.csv`) moves hot_swap from 0.484 at K = 200 to 0.258 at K = 16. The two scenarios were therefore **used for model selection: not held out**.
- **CACHEUS.** The shipped CACHEUS is `ml_only` (`registry.rs:128`): an online weighting of two experts, XGBoost and the MLP.
  - Its learning rate 0.4 and window 200 (`cacheus.rs:58-59`, "from the sibling Phase 5 sweep") and its expert pool won `scripts/tune_cacheus.py`. That script sweeps them over `all_scenario_names()` (lines 250-303). The sweep outputs (`data/results/cacheus_hyperparam_sweep.csv`, `cacheus_pool_comparison.csv`) date from 2026-04-11 and cover the seven scenarios of that time: hot_swap and gpu_contention, but not multimodel_skew, and adversarial only in its old pool-32 form, which produced no evictions.
  - **No page-sim scenario is held out for it:** hot_swap and gpu_contention were in its sweep, and adversarial and multimodel_skew reach it through its XGBoost expert, trained on both.

| page-sim scenario | MLP | XGBoost | CACHEUS |
|---|---|---|---|
| hot_swap, gpu_contention | held out | training: held out; K selection: used | tuned on |
| adversarial | out of distribution (no training rows) | trained | old form only (no evictions) |
| multimodel_skew | out of distribution (added later) | trained (#989) | not in the sweep |
| the other four | trained | trained | tuned on |

The labels used in this review:

| label | traces | what it tests |
|---|---|---|
| `train-exact` | the 8 embedded e2e traces (seed 42) | training data: no generalization claim |
| `id-new-instance` | page-sim's other 6 scenarios, 10 new seeds (2001-2010), parameters jittered per seed | unseen instances of training scenarios (for the MLP, adversarial and multimodel_skew are out of distribution) |
| `id-heldout-scenario` | hot_swap and gpu_contention, the same way | held out for the MLP only (table above) |
| `ood-literature` | 5 families × 3 points × 10 seeds (1001-1010) | out of distribution |
| `ood-real` | Qwen and Llama decode traces from jetson-nano-1 | out of distribution, real |

The `id-new-instance` traces were needed because a new seed alone reproduces the training trace for six of the eight generators (§2.2). Each instance therefore also draws the generator's keyword parameters (model sizes, inference counts, tick spacing, burst sizes) from a neighbourhood of the defaults. The draws come from `random.Random(f"{scenario}/{seed}")`. An instance whose access records equal a training trace (default parameters, any training seed) or an earlier instance is redrawn from the same stream. All 80 instances are distinct, and none is a training trace: `records_sha256` in `results/pagesim.index.json`. Six were redrawn. The first evaluation had no such check, and its mixed_priority instances had collapsed to 4 distinct traces (two equal to the training trace). The critic's round 1 found this; the page-sim results in §5.2 are from the corrected set. The code is [`generators/gen_pagesim.py`](../../evidence/eviction-review-1/generators/gen_pagesim.py).

## 3. #1442: non-determinism in `bench eviction`

**Cause.** `bench eviction` (`rust_eviction_workload_compare`) stamped candidates with step numbers 0-368. `extract_features` measured them against the board's uptime in nanoseconds. The f32 cast of `(uptime - step) / 1e9` erases the per-candidate differences once uptime is large, so which candidates tied on recency depended on when the bench ran. Reproduced on the host before the fix:

| uptime | xgboost | cacheus |
|---|---|---|
| 0 s | 124 | 124 |
| 5 s | 108 | 163 |
| 60 s | 214 | 160 |
| 1000 s | 214 | 160 |

The bench also read live globals: pool utilisation, the loaded-model count and the active-inference table.

**Fix:** [PR #1522](https://github.com/SLM-OS/SLM-Operating-System/pull/1522), merged as `11ffd8be`.

- `bench eviction` runs on logical ticks of 1 ms per access, using the existing feature-clock override, with real `load_time` stamps.
- A `PinnedGlobals` guard fixes the model count, active inferences and utilisation for the replay.
- The e2e replay pins the model count and active inferences. Its pool utilisation is already a function of the replay alone.
- `bench eviction-e2e --counts` prints exact fault counts.
- Shipped policies and weights are unchanged. New `bench eviction` counts: lru 164, lfu 97, arc 286, slm 164, xgboost 124, mlp 101, cacheus 124. MLP moved from 164 to 101 because the recency features are now visible to it.

**Bar met.** One image was booted 3 times on pi-5-2 and 3 times on jetson-nano-1. Uptimes and preceding work varied, up to a loaded Qwen session on the Jetson. Every `bench eviction` row and every `bench eviction-e2e --all --counts` cell was identical across the 6 boots, across both boards, and to the host tests `counts_do_not_depend_on_uptime_or_boot_state` and `cacheus_replay_does_not_depend_on_replay_speed`. See [`hw-1442/MANIFEST.md`](../../evidence/eviction-review-1/hw-1442/MANIFEST.md). `make test` and CI (124 checks) passed before the merge.

The e2e table did not move with the fix. The kernel-side multimodel_skew figures quoted in docs-refresh-1 §10 (XGBoost 62 %, CACHEUS 59 %) are what the fixed code gives as well; the pre-fix code on the host gives the same counts. The 50.6 % that `docs/results.md` shows for XGBoost there is the Python simulator's, a different implementation, as that page already says.

## 4. Method

### 4.1 Policies and baselines

Every policy runs through the kernel's own replay: `mm::weight_cache`, real `model_mem` pools, real `evict_and_retry`, each policy's real `select_victim`. Host tests build the same Rust code. The research baselines live in `runtime/src/mm/eviction/research.rs`, which is `#[cfg(test)]` and so never in an image:

| name | what | why |
|---|---|---|
| lru, lfu, arc, slm | shipped classical policies, unchanged | |
| first_candidate | shipped, evicts candidate 0 | |
| xgboost, mlp, cacheus | shipped learned policies, unchanged | under review |
| clock | second-chance CLOCK | baseline requested |
| random | uniform victim, SplitMix64 seeded per trace | baseline requested |
| arc_ref | ARC (Megiddo & Modha 2003, Fig. 4) keyed on block content and fed every access | the shipped `ARCPolicy` never receives hits in the replay, and keys its ghost entries on slot ids, so it is not ARC as published; both are reported |
| load_mru | evict the most recently loaded block | audit only (§2.2) |
| belady | evict the block whose next use is farthest away (OPT) | lower bound |

**Checks** ([`results/check_baselines.txt`](../../evidence/eviction-review-1/results/check_baselines.txt), from `check_baselines.py`):

- `reference/refsim.py` is an independent Python simulator with its own LRU, LFU, CLOCK, ARC, MRU-by-load and OPT. The replay gives each pool its own policy instance, so refsim runs on each pool's own subsequence at that pool's capacity.
  - Pool 0 must equal the CSV's `weight_faults`, and the sum of both pools its `faults`, for lru, lfu, clock, arc_ref, load_mru and belady.
  - Every trace of every set was checked, two-pool traces included: 2,952 comparisons (families 1,800, page-sim 960, train-exact 96, real 96), 0 mismatches.
  - The first version of this check skipped two-pool traces; the critic's round 1 found that.
- No policy beats Bélády on any trace (0 of 246).
- `reference/hand_traces.md` computes three small traces (H1-H3) by hand, and the test `belady_matches_hand_computed_traces` asserts them.
- The critic computed six more traces independently, three of their OPT counts by hand. The harness's lru, lfu, clock, arc_ref and belady give exactly the critic's counts on all six.
- A defect found and fixed during this check: the replay keyed residency on handles. `ModelHandle`'s 8-bit generation wraps after 256 reuses of a slot, so a stale handle validated again and the replay counted false hits for LFU and load_mru. Residency is now keyed on slots (`slot_owner` in `weight_cache.rs`), and LFU (4191) and load_mru (5145) then matched refsim. The allocator bug itself is #1524.

### 4.2 Workloads

**Literature families** ([`generators/gen_families.py`](../../evidence/eviction-review-1/generators/gen_families.py)) use C = 64 blocks and L = 12,000 accesses. There are 10 seeds per point (1001-1010). Each trace is drawn from Python's `random.Random(f"{family}/{param}/{seed}")`:

- **loop:** cyclic over r·C blocks in a seed-permuted order, plus 3 % cold accesses; r ∈ {1.1, 1.5, 3.0}.
- **scan:** a 48-block hot set, interrupted every 512 accesses by a scan of S one-shot blocks; S ∈ {32, 64, 128}.
- **zipf:** i.i.d. Zipf(α) over 512 blocks; α ∈ {0.7, 1.0, 1.3}.
- **phase:** alternating phases of P accesses, recency (a sliding 48-block window) then frequency (Zipf over 256 plus one-shot blocks); P ∈ {1000, 3000, 6000}.
- **mixed:** three interleaved tenants, a 40-block loop, Zipf(0.9) over 200 blocks, and one-shot blocks; shares ∈ {(.5,.3,.2), (.3,.5,.2), (.4,.3,.3)}.

**Page-sim instances** are described in §2.3. The cache matches the e2e bench: 64 weight blocks and 32 workspace blocks.

**Real traces** are described in §6.

### 4.3 Statistics

[`analyze.py`](../../evidence/eviction-review-1/analyze.py) works per parameter point:

1. The **best simple policy** is the one with the lowest mean fault rate over the point's seeds, among lru, lfu, arc, arc_ref, clock, random, first_candidate and load_mru. Choosing it from the same data biases the comparison slightly in the simple policies' favour; with 10 seeds and large gaps this does not change a verdict.
2. For each learned policy, the per-seed difference (learned minus best simple, in fault rate) is taken, paired by seed.
3. The report gives the mean, the SD, and a two-sided 95 % t interval with n − 1 = 9 degrees of freedom. `analyze.py` computes t from the incomplete beta function; it was checked against tables (2.2622 at 9 df, 2.7764 at 4 df).
4. **better** or **worse** means the interval excludes zero. The Bonferroni column repeats the test at 0.05 divided by the number of comparisons in the set (60 for families, 32 for page-sim).

The train-exact and real sets have one trace per point, so they carry no interval and no verdict.

### 4.4 What the replay feeds the models

The learned policies take 27 features per candidate (`features.rs`, `FEATURE_NAMES`). Several of them do not carry in the kernel what they carried in training:

| feature | in page-sim training | in the kernel |
|---|---|---|
| 19-26: `pending_loads`, `avg_model_priority`, `max_deadline_pressure`, `recent_fault_rate`, `hot_swap_active`, `req_block_pool`, `req_block_model_id`, `req_block_priority` | computed from the simulation | hard-wired 0 (`features.rs:416-423`), in every build |
| `model_priority` | per model (mixed_priority's "critical" model is high) | 4 for every block (`HARNESS_PRIORITY`, `weight_cache.rs:52`); EVT1 has no priority field |
| `is_gpu_mapped`, `total_gpu_mapped` | set for gpu_contention's blocks | never set; EVT1 has no GPU flag |
| `model_active_inferences`, `num_loaded_models` | from the simulation | pinned to 0 by the replay (#1522) |

The first row applies to every kernel-side figure in the project: the shipped e2e bench, `bench eviction`, and live eviction on a board. The other rows apply to the replay. They make mixed_priority and gpu_contention look, to the models, like their unprioritised, unmapped counterparts. The page-sim simulator evaluates the same models with all features present. That is one candidate cause of the simulator and kernel disagreeing (#1530).

## 5. Results by workload family

Each table gives the mean fault rate over 10 seeds; **bold** marks the best simple policy. Then come paired differences against it, with intervals. The full output, including the train-exact difference rows, is [`results/analysis.md`](../../evidence/eviction-review-1/results/analysis.md); per-trace rows are `results/{families,pagesim,train}.csv`.

### 5.0 Headline: pooled over each split

Each row pools every trace in its split, so points with more traces weigh more. The difference is against each point's own best simple policy, and the interval is over traces. The per-point tables below carry the verdicts.

<!--HEADLINE-->

<!--FAMILIES-->

### 5.2 In distribution (page-sim instances) and training traces

<!--PAGESIM-->

Where a learned policy is better than the best simple policy (interval excludes zero), the gain relative to the best simple policy's fault rate. "Conservative end" is the interval bound nearest zero.

| point | best simple | policy | gain (point) | gain (conservative end) | Bonferroni | held out for this policy? |
|---|---|---|---|---|---|---|
| burst_load | random 0.4030 | xgboost | 17.7 % | 9.0 % | yes | no (trained) |
| burst_load | | mlp | 17.8 % | 9.0 % | yes | no (trained) |
| burst_load | | cacheus | 17.4 % | 8.9 % | yes | no (tuned on) |
| adversarial | load_mru 0.2353 | xgboost | 3.4 % | 2.5 % | yes | no (trained) |
| adversarial | | cacheus | 3.5 % | 2.5 % | yes | no (tuned on) |
| hot_swap | first_candidate 0.6745 | xgboost | 4.2 % | 1.9 % | no | no (K selected on it) |
| hot_swap | | cacheus | 3.6 % | 1.4 % | no | no (tuned on) |
| mixed_priority | first_candidate 0.5357 | mlp | 0.24 % | 0.06 % | no | no (trained) |

The mixed_priority row is a parameter sweep, not random replicates. The generator draws no random numbers and the only jittered parameter is `num_inferences`, so the ten instances are ten of its eleven admissible values (3-14 without the default 5). The MLP is ahead of first_candidate by 1-6 faults on odd counts and equal on even ones. The interval is arithmetically valid, but it describes that sweep, not sampling uncertainty. The gain (0.24 %) is too small to matter either way.

The MLP's held-out results (hot_swap and gpu_contention) show no difference from first_candidate. Its out-of-distribution page-sim results are a tie with load_mru on adversarial and a loss on multimodel_skew (+0.50).

## 6. Real traces from SLM-OS inference

**Capture.** [PR #1526](https://github.com/SLM-OS/SLM-Operating-System/pull/1526) adds `slm trace`, a recorder in the SLM forward pass:

- every weight tensor read, as `tensor_info_and_bytes` resolves it (file offset and length);
- every KV-cache append and view (`slm/kv_cache.rs`), by layer and byte range.

Capture setup, on jetson-nano-1 (UEFI-direct, image `03949483` = main `11ffd8be` plus the bench and trace branches):

- **Models:** Qwen2.5-1.5B-Instruct Q4_K_M and Llama-3.2-1B-Instruct Q4_K_M, from the NVMe ESP.
- **Session:** CPU path, ctx 2048, temperature 0.7, seed 1.
- **Prompt (same for both):** "Explain in a short paragraph how an operating system decides which memory pages to evict when RAM is full."
- **Length:** 96 generated tokens.

The full console log, with model and file hashes, is [`real/capture-log.txt`](../../evidence/eviction-review-1/real/capture-log.txt). The SAT1 files are committed as captured.

| model | records | weight reads | per token | KV appends (K) | distinct 2 MiB weight blocks | KV blocks | block accesses after conversion |
|---|---|---|---|---|---|---|---|
| qwen2.5-1.5b | 65,846 | 49,494 | 339 tensors (28 × 12 + 3) | 4,088 = 146 positions × 28 layers | 531 | 28 | 128,481 |
| llama-3.2-1b | 33,971 | 23,667 | 147 tensors | 2,576 = 161 positions × 16 layers | 383 | 32 | 109,319 |

The per-token tensor counts and the append counts are what the architectures dictate. That is the check that these are real forward passes, not synthetic sequences.

**Conversion** is done by [`real/sat_to_evt.py`](../../evidence/eviction-review-1/real/sat_to_evt.py):

- A weight read becomes accesses to the 2 MiB blocks its byte range covers: model 1, weight pool, `layer = offset // 2 MiB`.
- K and V become blocks of their byte ranges: models 2 and 3, workspace pool.
- Consecutive repeats of the same block are collapsed into one access.
- Each trace is replayed with both pools sized at 25, 50, 75 and 90 % of its distinct blocks.

**Caveat.** SLM-OS does not demand-page weights today (#980). The model sits whole in memory, so these traces are what the forward pass would ask a 2 MiB pager for, not faults that happened. They are real access sequences, not real paging.

<!--REAL-->

## 7. Decision cost on hardware and break-even

**Bench.** [PR #1525](https://github.com/SLM-OS/SLM-Operating-System/pull/1525) adds `bench eviction-decide [--cands N] [--iters N] [--file PATH]`:

- 16 fixed candidate sets (seed `0x5EED_1442`) with pinned globals and feature clock;
- 1,000 warm-up decisions, then 20,000 (5,000 at 256 candidates) individually timed decisions per policy;
- the timer floor is printed and included in each sample: 32 ns on the Jetson, 19 ns on the Pi 5.

The fault cost is the fill of one 2 MB block, which is the e2e bench's block size:

- a memcpy from RAM, 32 samples;
- on the Pi 5, also a read of 2 MB through the VFS from a 4 MiB file in `/mnt/files`.

`/mnt/files` is littlefs over a RAM image of `0:/slmstore/files.lfs`: `kernel/drivers/persistent_lfs_store.c:176` serves reads with `memcpy` from `priv->data`. So that figure is littlefs cost, not SD-card cost. The VFS offers no raw SD read path (the boot FAT is not mounted), so an SD-backed fault was not measured. Raw output: [`decide/jetson-nano-1.txt`](../../evidence/eviction-review-1/decide/jetson-nano-1.txt), [`decide/pi-5-2.txt`](../../evidence/eviction-review-1/decide/pi-5-2.txt).

Decision latency, p50 / p99 in ns:

| candidates | board | first_candidate | lru | lfu | arc | slm | xgboost | mlp | cacheus |
|---|---|---|---|---|---|---|---|---|---|
| 8 | jetson-nano-1 | 32 / 32 | 32 / 32 | 32 / 64 | 288 / 352 | 352 / 416 | 2,688 / 2,784 | 2,752 / 2,848 | 5,888 / 6,080 |
| 8 | pi-5-2 | 19 / 38 | 37 / 56 | 55 / 74 | 592 / 593 | 667 / 686 | 4,462 / 4,574 | 4,593 / 4,704 | 9,833 / 10,204 |
| 64 | jetson-nano-1 | 32 / 32 | 96 / 128 | 96 / 128 | 1,504 / 1,600 | 1,888 / 1,952 | 18,080 / 18,496 | 18,144 / 18,560 | 37,344 / 38,144 |
| 64 | pi-5-2 | 19 / 38 | 148 / 149 | 204 / 223 | 2,889 / 2,982 | 3,555 / 3,575 | 31,592 / 32,130 | 31,685 / 32,259 | 65,000 / 66,148 |
| 256 | jetson-nano-1 | 32 / 32 | 352 / 416 | 384 / 416 | 5,632 / 5,920 | 6,144 / 6,208 | 95,360 / 97,984 | 95,424 / 97,952 | 193,888 / 198,368 |
| 256 | pi-5-2 | 19 / 38 | 481 / 500 | 723 / 796 | 10,574 / 11,259 | 11,926 / 11,963 | 157,630 / 161,297 | 157,556 / 161,222 | 320,445 / 329,334 |

Fill, 2 MB (p50 / p99):

- jetson-nano-1, RAM copy: 1,215,744 / 1,221,184 ns.
- pi-5-2, RAM copy: 2,796,241 / 2,799,055 ns.
- pi-5-2, littlefs-over-RAM read: 5,232,556 / 5,247,111 ns.

XGBoost and the MLP cost about 280 ns (Jetson) and 490 ns (Pi 5) per candidate. That matches the ~270 ns per prediction in `docs/eviction.md`. Feature extraction is the rest. CACHEUS runs its experts, so it costs about twice as much.

**Break-even method** ([`breakeven.py`](../../evidence/eviction-review-1/breakeven.py)):

- Each eviction decision serves one fault, so a run with F faults costs F × (fill + d), where d is the decision time.
- A learned policy l beats a simple policy s only if F_l (fill + d_l) < F_s (fill + d_s).
- Its fault count must therefore be lower by at least 1 − (fill + d_s)/(fill + d_l).
- The simple policy here is the cheapest of first_candidate, lru and lfu.
- A RAM-copy fill is the cheapest fault there is, so these thresholds are the strictest case for the learned policies. A slower fault (NVMe, SD, a network fetch) makes the decision proportionally cheaper.

<!--BREAKEVEN-->

**Against the measured differences** (64 candidates, the weight pool of §5.2; thresholds 1.1-1.5 % for XGBoost and the MLP, 2.3-3.0 % for CACHEUS):

| point | policy | gain (point / conservative end) | clears? |
|---|---|---|---|
| burst_load | XGBoost, MLP, CACHEUS | 17.4-17.8 % / 8.9-9.0 % | yes, at both ends |
| adversarial | XGBoost | 3.4 % / 2.5 % | yes, at both ends |
| hot_swap | XGBoost | 4.2 % / 1.9 % | yes, at both ends |
| adversarial | CACHEUS | 3.5 % / 2.5 % | by the point estimate; at the conservative end on the Pi 5 (threshold 2.3 %) but not on the Jetson (3.0 %) |
| hot_swap | CACHEUS | 3.6 % / 1.4 % | by the point estimate only |
| mixed_priority | MLP | 0.24 % / 0.06 % | no |

Everywhere else the learned policies fault as much as or more than the best simple policy, and pay the decision cost on top.

## 8. The candidate-order control

`research.rs`'s `Permuted` wrapper (`<policy>@rev`, `<policy>@shuf`) reverses or shuffles the candidate list before the inner policy sees it, and maps the answer back. An order-free policy is unchanged. The run used seeds 1001-1003 of every family point (45 traces), all 80 page-sim instances and the 8 train-exact traces: 133 traces, with the job list in [`results/perm.manifest.tsv`]. The page-sim traces of the control are the first page-sim set (`traces-pagesim-r0`), before duplicate instances were removed; for an order control that does not matter. The order-free rows (lru@rev, belady@rev, belady@shuf) are in `results/perm-order-free.csv`. The job list is in [`results/perm.manifest.tsv`](../../evidence/eviction-review-1/results/perm.manifest.tsv) ([`results/perm.csv`](../../evidence/eviction-review-1/results/perm.csv), [`analyze_perm.py`](../../evidence/eviction-review-1/analyze_perm.py)). The test `permuted_candidates_change_only_order_dependent_policies` pins the LRU, Bélády and first_candidate rows.

<!--PERM-->

How to read it:

- **LRU and Bélády** are unchanged on all 133 traces under both permutations, as order-free policies must be.
- **first_candidate** reversed is still "evict a fixed slot". Under first-fit that slot still holds the newest block, so it differs only slightly, mostly in the first decisions. Shuffled, it is random eviction: 131 of 133 traces change, by up to 52 points.
- **The MLP** moves by at most 0.37 points on the train-exact traces and 0.73 on the page-sim instances, with totals within 0.2 %. It moves more on loops, scans and Zipf, by up to 16.5 points on one trace. That comes through the order-dependent rank features (§2.2): its top score is almost never tied (1 of 596,231 decisions), so argmax order plays no real part.
- **XGBoost** is the order-sensitive one in distribution: +8.1 % total on train-exact and +5.8 % on page-sim when shuffled, up to 30 points on one trace. Its top score is tied in 22 % of those decisions, and argmax gives a tie to the first candidate. On the families it is nearly order-free.
- **CACHEUS** follows its experts.

## 9. Proposed wording

These are proposals; the owner decides. Each replaces the named passage, and none of those files were edited.

**README, "Research: learned kernel policies", second paragraph:**

> The measurements so far are negative for learned eviction. On workloads from the caching literature (loops, scans, Zipf, phase shifts, mixed working sets) every learned eviction policy faults more than the best simple policy at each point, in some cases more than random eviction. On fresh instances of the project's own training scenarios they beat the best simple policy on four of eight: by about 7 points of fault rate on one (burst_load), and by under 3 on the others. None of those wins is on a scenario the model was not trained or tuned on. The eviction MLP behaves as a fixed "evict the most recently loaded block" rule, which is also what the trivial first_candidate policy does under the first-fit allocator. Real decode traces from Qwen and Llama show the same picture. A decision costs 18 µs (XGBoost, MLP) to 37 µs (CACHEUS) per 64 candidates on the Jetson; where a win exists that cost is paid back. The scheduler results cannot separate the policies from noise on deadline misses. The CPU scheduler MLP takes 30 µs per decision on the Jetson.

**README results table, row "Learned page eviction":**

> | Learned page eviction | worse than the best simple policy on all 15 out-of-distribution workload points; better on 4 of 8 in-distribution scenarios (by 0.1-7 points, none held out), equal or worse on the rest | — | [policies](docs/results.md#learned-kernel-policies) |

**`docs/results.md`, the eviction "What these show" list (lines 404-427):**

- Replace the first two bullets with:

  > - On the eight embedded traces the learned policies fault less than LRU, LFU and ARC on seven. Seven of those traces are the training traces themselves (eviction-review-1 §2.2), so this is a training-set score.
  > - A trivial policy matches most of it. `first_candidate` evicts the block loaded last (first-fit refills slot 0), and the eviction MLP chooses the same block from its features in over 99 % of decisions.
  > - On fresh instances of the same scenarios the learned policies beat the best simple policy only on burst_load, adversarial, hot_swap and (MLP) mixed_priority, by 0.1 to 7 points, and none of these scenarios was held out from their training or tuning. On the literature families they lose everywhere. See `docs/archive/structural/eviction-review-1.md`.

- Replace "The traces are synthetic … No real workload trace has been replayed." with:

  > Real decode traces (Qwen2.5-1.5B, Llama-3.2-1B, captured with `slm trace`) have been replayed at four cache sizes: <!--REALLINE-->

- Replace the #1442 bullet with:

  > `bench eviction` is deterministic since #1522 (identical on 6 boots across two boards).

**Batch 6 documents:**

- **`docs/fact-sheets/ai-eviction.md` and `docs/eviction.md`.** Wherever the learned policies are said to "win the in-distribution sweeps" (e.g. `eviction.md` around line 514), add:

  > The e2e traces are the training traces (seed 42, deterministic generators); on new instances the MLP is within 0.0005 of first_candidate's fault rate on five of eight scenarios, and the learned policies beat the best simple policy on four, by at most 7 points; none of the four was held out from the models' training or tuning (eviction-review-1).

- **`docs/eviction.md` around line 1184.** Next to "the retrained K=16 hits Belady-optimal on `multimodel_skew`", add:

  > in page-sim's Python simulator; the kernel replay of the same trace gives 62.7 % against LFU's and Bélády's 50.6 % (eviction-review-1 §3).

- **`docs/eviction.md`, feature section, and `docs/fact-sheets/ai-eviction.md`.** Add:

  > In the kernel, 8 of the 27 features (19-26: pending loads, average priority, deadline pressure, recent fault rate, hot-swap flag, and the requesting block's pool, model and priority) are fixed at 0. The models were trained with them populated.

- **`docs/eviction-xgboost-graduation.md`.** In the promotion criteria (#953), add:

  > Promotion needs a better-than-best-simple result with an interval excluding zero on held-out and out-of-distribution traces, not a comparison with LRU on the e2e traces.

## 10. Issues filed

<!--ISSUES-->

## 11. Board changes

| board | changes | state at release |
|---|---|---|
| pi-5-2 | Test images in `kernel_2712.img`, with the original kept as `kernel_2712.img.pre-evr1`; restored afterwards (sha256 `7218fe57…`). A 4 MiB temporary file in `/mnt/files` was created and deleted. | off, as at claim. Power-on boots the original SLM-OS kernel to `slmos>`. |
| jetson-nano-1 | UEFI-direct session boots (SESSION.efi, BootNext), cleared afterwards. **Kept:** `\slmos\models\llama-3.2-1b-instruct-q4_k_m.gguf` on the NVMe ESP (sha256 `6f85a640…`). | on, at SD Linux, as at claim. Power-on falls through BootOrder to SD Linux; SLMOS.efi, BootOrder and Boot000D are unchanged. |

Both were released through labctl custody with fingerprints.

## 12. Dissent

<!--DISSENT-->
