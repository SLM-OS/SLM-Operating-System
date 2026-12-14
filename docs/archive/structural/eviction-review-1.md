# Eviction benchmark review 1 (2026-12-14)

The review asks two questions about SLM-OS's learned page-eviction policies:

1. Do they fault less than simple policies, on workloads that can tell policies apart?
2. Does their decision cost pay for itself?

The policies under review are XGBoost, the eviction MLP and the CACHEUS ensemble, with the SLM heuristic alongside. The method was fixed before any result was seen:

- every baseline is checked against a hand-computed or independently simulated trace;
- held-out and out-of-distribution results are reported apart from in-distribution ones;
- a policy is called **better** only where a 95 % interval of its fault-rate difference against the best simple policy excludes zero.

Shipped policies and weights were not changed or retuned. A negative answer is a valid outcome.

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

**In distribution they win a few cells, by a little.** In distribution means fresh instances of the project's own scenario generators, with the training scenarios at new seeds and jittered parameters.

- Better than the best simple policy, interval excluding zero:
  - XGBoost on 3 of 8 points: adversarial, burst_load, hot_swap;
  - CACHEUS on 3 of 8;
  - MLP on 2 of 8: burst_load, mixed_priority.
- The one large win is burst_load, about 7 points of fault rate below random eviction, the best simple policy there.
- Elsewhere the gain is under 3 points, or there is no difference: the MLP's mean fault rate is within 0.0005 of first_candidate's on five of the eight scenarios.
- All four learned policies are worse than LFU on multimodel_skew; the MLP faults on 98 % of accesses there.

**The MLP is, in large part, first_candidate.** first_candidate always evicts candidate 0. The allocator is first-fit, so slot 0 always holds the block loaded last, and first_candidate is an "evict the most recently loaded block" policy (§2.2). The MLP's ties resolve to candidate 0 too: permuting the candidate list changes the MLP's fault count on 107 of 133 traces and LRU's on none (§8).

**On real inference traces the pattern repeats.** These are the Qwen2.5-1.5B and Llama-3.2-1B decode traces captured on jetson-nano-1, replayed at 25, 50, 75 and 90 % of their working sets (§6). There is one trace per point, so no intervals and no verdicts:

- The MLP's fault rate equals load_mru's ("evict the newest load") on all eight. first_candidate equals it on four and is within 0.011 on the others.
- XGBoost is below the best simple policy on two of eight: Qwen at 50 % (0.456 against 0.486) and at 90 % (0.074 against 0.076). It is above on six, by up to 0.17.
- CACHEUS is below on one of eight, and the SLM heuristic on none.
- The best simple policy changes with the cache size: ARC or arc_ref at 25 % and on Llama at 50 %, load_mru or first_candidate everywhere else.
- At 25-50 % every policy stays 4 to 16 points above Bélády.

**Decision cost is not the obstacle; fault quality is.** Against a 2 MB fault fill (1.2 ms on the Jetson, 2.8 ms on the Pi 5):

- at the 64-block weight pool, XGBoost or the MLP must save about 1.1-1.5 % of faults, and CACHEUS 2.3-3.0 %, to pay for their decisions;
- the measured wins (burst_load 17 %, hot_swap 4 %, adversarial 3 %, mixed_priority 0.4 %) mostly clear that; mixed_priority does not;
- the losses need no cost model.

In plain language: the learned policies reproduce what their training traces reward. Where a trace looks like training, they match the trivial policy that happens to fit it and sometimes beat it by a little. Where it does not, they are worse than LRU, LFU or random.

## 2. Audit

### 2.1 The eight scenarios

The scenarios come from slm-os-page-sim `src/simulator/workload.py`. Its docstrings are quoted in the "pattern" column. The "should favour" column states what the trace structure rewards. The "measured best simple" column comes from the train-exact table in §5.2, which uses the kernel's embedded traces (weight pool 64 blocks, workspace 32).

| scenario | pattern (generator) | should favour | measured best simple | Bélády |
|---|---|---|---|---|
| single_inference | "Sequential layer sweep repeated for multiple inference passes", workspace per inference | a loop larger than the cache: evict-newest (MRU) | first_candidate 55.7 % | 55.4 % |
| multi_model | "Multiple models with interleaved concurrent inference" | interleaved loops: MRU | first_candidate 69.8 % | 58.4 % |
| hot_swap | "Model hot-swap mid-run": old model, then a new one | loop, then a phase change: MRU with adaptation | first_candidate 69.3 % | 62.5 % |
| burst_load | baseline inference plus "periodic bursts" of extra allocations | scan resistance: never keep burst blocks | random 41.1 % | 31.9 % |
| mixed_priority | high- and low-priority models concurrently, deadline pressure | priority-aware eviction (a feature the models see) | first_candidate 56.3 % | 44.3 % |
| gpu_contention | "GPU-mapped block constraints" | keep GPU-mapped blocks | first_candidate 66.9 % | 64.0 % |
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

**The ordering leaks into the learned policies in two places.**

1. **Ranks.** `extract_features` (`runtime/src/mm/eviction/features.rs:306-323`) computes the recency and frequency ranks with a stable sort, so candidates with equal `last_access_time` or `access_count` get ranks in candidate order, which is slot order. On a loop most blocks have `access_count` 1 or 2. Frequency rank is therefore mostly slot order.
2. **Argmax ties.** `argmax` (`runtime/src/mm/eviction/mlp.rs:150`) keeps the first maximum (`s > best_score`), so tied scores go to the lowest index. The kernel MLP quantizes its inputs to int8, so near-equal candidates score equal, and the tie goes to candidate 0, the newest block.

**The control** (§8) shows that this matters, rather than asserting it:

- reversing or shuffling the candidate list changes LRU and Bélády on 0 traces;
- it changes first_candidate on all of them under a shuffle;
- it changes the MLP on 107 of 133 (reversed) and 89 of 133 (shuffled).

On loops and scans a shuffle *lowers* the MLP's faults by 14-19 %: random tie-breaking does better there than taking the newest block.

**The embedded traces are the training traces.** [`audit/trace_overlap.txt`](../../evidence/eviction-review-1/audit/trace_overlap.txt), from `audit/trace_overlap.py`, shows:

- six of page-sim's eight generators draw no random numbers, so every seed gives the same trace;
- the kernel's embedded e2e traces (seed 42) are byte-identical to the training traces for those six;
- multi_model matches training seed 42;
- gpu_contention matches no training seed.

So `bench eviction-e2e`, the source of the "7 of 8" headline, replays training data for seven of its eight scenarios. That headline is a training-set score.

### 2.3 Training and test

The split is quoted from `johnjezl/slm-os-page-sim` at `485e2c2`:

- `src/training/dataset.py:20-21`: `# Held-out scenarios for the test set (unseen workloads)` / `TEST_SCENARIOS = {"hot_swap", "gpu_contention"}`.
- `train_val_test_split` (`dataset.py:94-125`): "Test set: all rows from held-out scenarios (hot_swap, gpu_contention). Train/val: remaining rows, split by eviction_id (not by row)". Seeds come from `scripts/generate_dataset.py:89`, `[42, 123, 456, 789, 1337][:num_seeds]`.
- `scripts/train_all.py:68-80`: XGBoost and the MLP are both trained on `train_data` from that split, with validation for early stopping. The 5-fold `cross_validate_xgb` reports AUC only; it saves no model.

Per model:

- **MLP.** The shipped MLP predates `multimodel_skew`, which was added to page-sim in `24b947e` (2026-05-23). The MLP export was verified in `fae478e` (2026-04-11). So the MLP never saw multimodel_skew, which is out of distribution for it. Its 98 % there (and 98.6 % on the new instances, §5.2) is consistent with that.
  - The shipped int8 weights could not be regenerated bit for bit: two retrains from the repository (plain and DAgger) gave different weights. Its exact training run is therefore not reproducible from the repository.
- **XGBoost.** It was retrained in #989 on the regenerated 8-scenario dataset. The issue reports "CV mean AUC 0.988", the output of `train_all.py`, which trains on the split above. So hot_swap and gpu_contention are held out for XGBoost too, provided the retrain used the repository's script. That run is not reproducible here either.
- **CACHEUS** is an online ensemble over LRU, LFU and the learned experts. It is held out wherever its experts are.

The labels used in this review:

| label | traces | what it tests |
|---|---|---|
| `train-exact` | the 8 embedded e2e traces (seed 42) | training data: no generalization claim |
| `id-new-instance` | page-sim's 6 training scenarios, 10 new seeds (2001-2010), parameters jittered per seed | in distribution, unseen instances |
| `id-heldout-scenario` | hot_swap and gpu_contention, the same way | held-out scenarios from the training generator |
| `ood-literature` | 5 families × 3 points × 10 seeds (1001-1010) | out of distribution |
| `ood-real` | Qwen and Llama decode traces from jetson-nano-1 | out of distribution, real |

The `id-new-instance` traces were needed because a new seed alone reproduces the training trace for six of the eight generators (§2.2). Each instance therefore also draws the generator's keyword parameters (model sizes, inference counts, tick spacing, burst sizes) from a neighbourhood of the defaults. The draws come from `random.Random(f"{scenario}/{seed}")`; the code is [`generators/gen_pagesim.py`](../../evidence/eviction-review-1/generators/gen_pagesim.py).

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

- `reference/refsim.py` is an independent Python simulator with its own LRU, LFU, CLOCK, ARC, MRU-by-load and OPT. It was run on every single-pool trace, and on two-pool traces per pool. It agrees exactly with the harness: 1,032 comparisons, 0 mismatches.
- No policy beats Bélády on any trace (0 of 238).
- `reference/hand_traces.md` computes five small traces by hand. The test `belady_matches_hand_computed_traces` asserts them.
- A defect found and fixed during this check: the replay keyed residency on handles. `ModelHandle`'s 8-bit generation wraps after 256 reuses of a slot, so a stale handle validated again and the replay counted false hits for LFU and load_mru. Residency is now keyed on slots (`slot_owner` in `weight_cache.rs`), and LFU (4191) and load_mru (5145) then matched refsim. The allocator bug itself is #1524.

### 4.2 Workloads

**Literature families** ([`generators/gen_families.py`](../../evidence/eviction-review-1/generators/gen_families.py)) use C = 64 blocks and L = 12,000 accesses. There are 10 seeds per point (1001-1010), each traced with Python's `random.Random(seed)`:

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

## 5. Results by workload family

Each table gives the mean fault rate over 10 seeds; **bold** marks the best simple policy. Then come paired differences against it, with intervals. The full output, including the train-exact difference rows, is [`results/analysis.md`](../../evidence/eviction-review-1/results/analysis.md); per-trace rows are `results/{families,pagesim,train}.csv`.

### 5.0 Headline: pooled over each split

Each row pools every trace in its split, so points with more traces weigh more. The difference is against each point's own best simple policy, and the interval is over traces. The per-point tables below carry the verdicts.

| set | split | traces | mean best-simple fault rate | policy | mean diff vs best simple | 95 % CI |
|---|---|---|---|---|---|---|
| families | ood-literature | 150 | 0.3696 | belady | -0.0577 | [-0.0667, -0.0487] |
| families | ood-literature | 150 | 0.3696 | cacheus | +0.2585 | [+0.2298, +0.2872] |
| families | ood-literature | 150 | 0.3696 | mlp | +0.1555 | [+0.1271, +0.1839] |
| families | ood-literature | 150 | 0.3696 | slm | +0.2269 | [+0.1874, +0.2664] |
| families | ood-literature | 150 | 0.3696 | xgboost | +0.2586 | [+0.2298, +0.2873] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | belady | -0.0748 | [-0.1025, -0.0471] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | cacheus | -0.0071 | [-0.0178, +0.0036] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | mlp | +0.0001 | [-0.0000, +0.0002] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | slm | +0.0807 | [+0.0651, +0.0963] |
| pagesim | id-heldout-scenario | 20 | 0.6720 | xgboost | -0.0090 | [-0.0207, +0.0027] |
| pagesim | id-new-instance | 60 | 0.4687 | belady | -0.0474 | [-0.0608, -0.0341] |
| pagesim | id-new-instance | 60 | 0.4687 | cacheus | +0.0191 | [-0.0052, +0.0435] |
| pagesim | id-new-instance | 60 | 0.4687 | mlp | +0.0715 | [+0.0201, +0.1229] |
| pagesim | id-new-instance | 60 | 0.4687 | slm | +0.2861 | [+0.2186, +0.3536] |
| pagesim | id-new-instance | 60 | 0.4687 | xgboost | +0.0200 | [-0.0034, +0.0435] |
| train | train-exact | 8 | 0.5175 | belady | -0.0551 | [-0.0967, -0.0136] |
| train | train-exact | 8 | 0.5175 | cacheus | -0.0117 | [-0.0549, +0.0315] |
| train | train-exact | 8 | 0.5175 | mlp | +0.0485 | [-0.0994, +0.1963] |
| train | train-exact | 8 | 0.5175 | slm | +0.2643 | [+0.0187, +0.5099] |
| train | train-exact | 8 | 0.5175 | xgboost | -0.0060 | [-0.0558, +0.0438] |

### 5.1 Out of distribution: literature families

#### loop

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| loop-1.1 | 10 | 0.9998 | 0.9997 | 0.2390 | 0.9997 | 0.9998 | 0.3359 | 0.1588 | **0.1587** | 0.9998 | 0.3721 | 0.2161 | 0.3721 | 0.1233 |
| loop-1.5 | 10 | 0.9998 | 0.9997 | 0.6421 | 0.9997 | 0.9998 | 0.6409 | 0.3876 | **0.3876** | 0.9998 | 0.5010 | 0.4277 | 0.5010 | 0.3619 |
| loop-3.0 | 10 | 0.9997 | 0.9994 | 0.9937 | 0.9994 | 0.9997 | 0.9496 | **0.6963** | 0.6963 | 0.9997 | 0.7243 | 0.7088 | 0.7233 | 0.6845 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| loop-1.1 | load_mru | slm | +0.8411 | 0.0180 | [+0.8282, +0.8540] | worse | worse |
| loop-1.1 | load_mru | xgboost | +0.2134 | 0.0271 | [+0.1940, +0.2328] | worse | worse |
| loop-1.1 | load_mru | mlp | +0.0573 | 0.0452 | [+0.0250, +0.0897] | worse | – |
| loop-1.1 | load_mru | cacheus | +0.2134 | 0.0271 | [+0.1940, +0.2328] | worse | worse |
| loop-1.5 | load_mru | slm | +0.6123 | 0.0098 | [+0.6053, +0.6193] | worse | worse |
| loop-1.5 | load_mru | xgboost | +0.1134 | 0.0105 | [+0.1059, +0.1209] | worse | worse |
| loop-1.5 | load_mru | mlp | +0.0401 | 0.0333 | [+0.0163, +0.0639] | worse | – |
| loop-1.5 | load_mru | cacheus | +0.1134 | 0.0105 | [+0.1059, +0.1209] | worse | worse |
| loop-3.0 | first_candidate | slm | +0.3034 | 0.0064 | [+0.2988, +0.3080] | worse | worse |
| loop-3.0 | first_candidate | xgboost | +0.0281 | 0.0060 | [+0.0238, +0.0323] | worse | worse |
| loop-3.0 | first_candidate | mlp | +0.0126 | 0.0143 | [+0.0023, +0.0228] | worse | – |
| loop-3.0 | first_candidate | cacheus | +0.0270 | 0.0069 | [+0.0221, +0.0319] | worse | worse |

#### mixed

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| mixed-30-50-20 | 10 | 0.7812 | 0.6577 | 0.7539 | **0.5237** | 0.7932 | 0.7412 | 0.6194 | 0.6167 | 0.7812 | 0.8643 | 0.6148 | 0.8643 | 0.3795 |
| mixed-40-30-30 | 10 | 0.8985 | 0.8150 | 0.8001 | **0.5117** | 0.9057 | 0.7916 | 0.6168 | 0.6155 | 0.8985 | 0.9019 | 0.6146 | 0.9019 | 0.4073 |
| mixed-50-30-20 | 10 | 0.8570 | 0.7289 | 0.5605 | **0.3685** | 0.8262 | 0.6884 | 0.4825 | 0.4734 | 0.8570 | 0.8531 | 0.4723 | 0.8531 | 0.3076 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| mixed-30-50-20 | arc_ref | slm | +0.2575 | 0.0140 | [+0.2475, +0.2675] | worse | worse |
| mixed-30-50-20 | arc_ref | xgboost | +0.3405 | 0.0143 | [+0.3303, +0.3508] | worse | worse |
| mixed-30-50-20 | arc_ref | mlp | +0.0911 | 0.0310 | [+0.0689, +0.1133] | worse | worse |
| mixed-30-50-20 | arc_ref | cacheus | +0.3405 | 0.0143 | [+0.3303, +0.3508] | worse | worse |
| mixed-40-30-30 | arc_ref | slm | +0.3868 | 0.0416 | [+0.3571, +0.4165] | worse | worse |
| mixed-40-30-30 | arc_ref | xgboost | +0.3901 | 0.0407 | [+0.3610, +0.4193] | worse | worse |
| mixed-40-30-30 | arc_ref | mlp | +0.1029 | 0.0518 | [+0.0658, +0.1400] | worse | worse |
| mixed-40-30-30 | arc_ref | cacheus | +0.3901 | 0.0407 | [+0.3610, +0.4193] | worse | worse |
| mixed-50-30-20 | arc_ref | slm | +0.4885 | 0.0101 | [+0.4813, +0.4957] | worse | worse |
| mixed-50-30-20 | arc_ref | xgboost | +0.4846 | 0.0069 | [+0.4797, +0.4896] | worse | worse |
| mixed-50-30-20 | arc_ref | mlp | +0.1039 | 0.0256 | [+0.0856, +0.1222] | worse | worse |
| mixed-50-30-20 | arc_ref | cacheus | +0.4846 | 0.0069 | [+0.4797, +0.4896] | worse | worse |

#### phase

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| phase-1000 | 10 | 0.5182 | 0.9135 | 0.5213 | **0.5020** | 0.5234 | 0.5947 | 0.9721 | 0.9723 | 0.5182 | 0.8922 | 0.9721 | 0.8922 | 0.4381 |
| phase-3000 | 10 | 0.5083 | 0.9332 | 0.5122 | **0.4713** | 0.5130 | 0.5844 | 0.9720 | 0.9722 | 0.5083 | 0.8774 | 0.9721 | 0.8774 | 0.4253 |
| phase-6000 | 10 | 0.5047 | 0.9329 | 0.5091 | **0.4549** | 0.5095 | 0.5803 | 0.9719 | 0.9722 | 0.5047 | 0.8704 | 0.9721 | 0.8704 | 0.4192 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| phase-1000 | arc_ref | slm | +0.0162 | 0.0025 | [+0.0144, +0.0179] | worse | worse |
| phase-1000 | arc_ref | xgboost | +0.3902 | 0.0057 | [+0.3861, +0.3943] | worse | worse |
| phase-1000 | arc_ref | mlp | +0.4701 | 0.0021 | [+0.4686, +0.4716] | worse | worse |
| phase-1000 | arc_ref | cacheus | +0.3902 | 0.0057 | [+0.3862, +0.3943] | worse | worse |
| phase-3000 | arc_ref | slm | +0.0370 | 0.0024 | [+0.0352, +0.0387] | worse | worse |
| phase-3000 | arc_ref | xgboost | +0.4061 | 0.0051 | [+0.4025, +0.4097] | worse | worse |
| phase-3000 | arc_ref | mlp | +0.5008 | 0.0043 | [+0.4977, +0.5039] | worse | worse |
| phase-3000 | arc_ref | cacheus | +0.4061 | 0.0051 | [+0.4025, +0.4097] | worse | worse |
| phase-6000 | arc_ref | slm | +0.0497 | 0.0013 | [+0.0488, +0.0507] | worse | worse |
| phase-6000 | arc_ref | xgboost | +0.4155 | 0.0069 | [+0.4105, +0.4204] | worse | worse |
| phase-6000 | arc_ref | mlp | +0.5172 | 0.0025 | [+0.5154, +0.5190] | worse | worse |
| phase-6000 | arc_ref | cacheus | +0.4155 | 0.0069 | [+0.4105, +0.4204] | worse | worse |

#### scan

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| scan-128 | 10 | 0.2680 | **0.1960** | 0.2680 | 0.1960 | 0.2680 | 0.3119 | 0.1975 | 0.1960 | 0.2680 | 0.1966 | 0.2339 | 0.1966 | 0.1960 |
| scan-32 | 10 | 0.1224 | **0.0627** | 0.0984 | 0.0627 | 0.1287 | 0.1446 | 0.0645 | 0.0627 | 0.1224 | 0.0640 | 0.1126 | 0.0640 | 0.0627 |
| scan-64 | 10 | 0.1907 | **0.1107** | 0.1907 | 0.1107 | 0.1907 | 0.2171 | 0.1123 | 0.1107 | 0.1907 | 0.1113 | 0.1568 | 0.1113 | 0.1107 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| scan-128 | lfu | slm | +0.0720 | 0.0000 | [+0.0720, +0.0720] | worse | worse |
| scan-128 | lfu | xgboost | +0.0006 | 0.0002 | [+0.0004, +0.0007] | worse | worse |
| scan-128 | lfu | mlp | +0.0379 | 0.0083 | [+0.0320, +0.0439] | worse | worse |
| scan-128 | lfu | cacheus | +0.0006 | 0.0002 | [+0.0004, +0.0007] | worse | worse |
| scan-32 | lfu | slm | +0.0597 | 0.0013 | [+0.0588, +0.0606] | worse | worse |
| scan-32 | lfu | xgboost | +0.0014 | 0.0012 | [+0.0005, +0.0022] | worse | – |
| scan-32 | lfu | mlp | +0.0500 | 0.0174 | [+0.0375, +0.0624] | worse | worse |
| scan-32 | lfu | cacheus | +0.0013 | 0.0011 | [+0.0005, +0.0021] | worse | – |
| scan-64 | lfu | slm | +0.0800 | 0.0000 | [+0.0800, +0.0800] | worse | worse |
| scan-64 | lfu | xgboost | +0.0006 | 0.0003 | [+0.0004, +0.0008] | worse | worse |
| scan-64 | lfu | mlp | +0.0461 | 0.0118 | [+0.0376, +0.0545] | worse | worse |
| scan-64 | lfu | cacheus | +0.0006 | 0.0003 | [+0.0004, +0.0008] | worse | worse |

#### zipf

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| zipf-0.7 | 10 | 0.6831 | **0.5989** | 0.6905 | 0.6158 | 0.6952 | 0.7192 | 0.6857 | 0.6849 | 0.6831 | 0.8446 | 0.6867 | 0.8447 | 0.4084 |
| zipf-1.0 | 10 | 0.4250 | **0.3490** | 0.4352 | 0.3675 | 0.4400 | 0.4842 | 0.4415 | 0.4244 | 0.4250 | 0.7697 | 0.4250 | 0.7699 | 0.2451 |
| zipf-1.3 | 10 | 0.1913 | **0.1520** | 0.1969 | 0.1633 | 0.2013 | 0.2380 | 0.2322 | 0.1978 | 0.1913 | 0.5793 | 0.2905 | 0.5793 | 0.1084 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| zipf-0.7 | lfu | slm | +0.0841 | 0.0084 | [+0.0781, +0.0901] | worse | worse |
| zipf-0.7 | lfu | xgboost | +0.2457 | 0.0075 | [+0.2404, +0.2510] | worse | worse |
| zipf-0.7 | lfu | mlp | +0.0878 | 0.0208 | [+0.0729, +0.1027] | worse | worse |
| zipf-0.7 | lfu | cacheus | +0.2458 | 0.0074 | [+0.2405, +0.2510] | worse | worse |
| zipf-1.0 | lfu | slm | +0.0759 | 0.0063 | [+0.0714, +0.0805] | worse | worse |
| zipf-1.0 | lfu | xgboost | +0.4207 | 0.0055 | [+0.4168, +0.4246] | worse | worse |
| zipf-1.0 | lfu | mlp | +0.0760 | 0.0211 | [+0.0609, +0.0911] | worse | worse |
| zipf-1.0 | lfu | cacheus | +0.4208 | 0.0058 | [+0.4167, +0.4250] | worse | worse |
| zipf-1.3 | lfu | slm | +0.0394 | 0.0036 | [+0.0368, +0.0419] | worse | worse |
| zipf-1.3 | lfu | xgboost | +0.4273 | 0.0079 | [+0.4217, +0.4329] | worse | worse |
| zipf-1.3 | lfu | mlp | +0.1386 | 0.0694 | [+0.0889, +0.1882] | worse | worse |
| zipf-1.3 | lfu | cacheus | +0.4273 | 0.0079 | [+0.4217, +0.4329] | worse | worse |

#### Verdict tally (95 % interval against the best simple policy)

| set | policy | better | no difference shown | worse | n = 1 |
|---|---|---|---|---|---|
| families | cacheus | 0 | 0 | 15 | 0 |
| families | mlp | 0 | 0 | 15 | 0 |
| families | slm | 0 | 0 | 15 | 0 |
| families | xgboost | 0 | 0 | 15 | 0 |
| pagesim | cacheus | 3 | 2 | 3 | 0 |
| pagesim | mlp | 2 | 5 | 1 | 0 |
| pagesim | slm | 0 | 0 | 8 | 0 |
| pagesim | xgboost | 3 | 3 | 2 | 0 |
| train | cacheus | 0 | 0 | 0 | 8 |
| train | mlp | 0 | 0 | 0 | 8 |
| train | slm | 0 | 0 | 0 | 8 |
| train | xgboost | 0 | 0 | 0 | 8 |

### 5.2 In distribution (page-sim instances) and training traces

#### id-heldout-scenario

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| gpu_contention | 10 | 0.7278 | 0.7278 | 0.7278 | 0.7278 | 0.7278 | 0.7275 | **0.6694** | 0.6694 | 0.7278 | 0.6798 | 0.6696 | 0.6797 | 0.6404 |
| hot_swap | 10 | 0.7776 | 0.7776 | 0.7369 | 0.7776 | 0.7776 | 0.7110 | **0.6745** | 0.6745 | 0.7776 | 0.6462 | 0.6745 | 0.6501 | 0.5540 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| gpu_contention | first_candidate | slm | +0.0583 | 0.0039 | [+0.0555, +0.0611] | worse | worse |
| gpu_contention | first_candidate | xgboost | +0.0103 | 0.0049 | [+0.0068, +0.0138] | worse | worse |
| gpu_contention | first_candidate | mlp | +0.0001 | 0.0003 | [-0.0001, +0.0003] | no difference shown | – |
| gpu_contention | first_candidate | cacheus | +0.0102 | 0.0046 | [+0.0069, +0.0135] | worse | worse |
| hot_swap | first_candidate | slm | +0.1031 | 0.0349 | [+0.0781, +0.1281] | worse | worse |
| hot_swap | first_candidate | xgboost | -0.0283 | 0.0217 | [-0.0438, -0.0128] | better | – |
| hot_swap | first_candidate | mlp | +0.0000 | 0.0000 | [+0.0000, +0.0000] | no difference shown | – |
| hot_swap | first_candidate | cacheus | -0.0244 | 0.0205 | [-0.0391, -0.0097] | better | – |

#### id-new-instance

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| adversarial | 10 | 1.0000 | 1.0000 | 0.4457 | 1.0000 | 1.0000 | 0.3966 | 0.2355 | **0.2353** | 1.0000 | 0.2273 | 0.2353 | 0.2270 | 0.2259 |
| burst_load | 10 | 0.4560 | 0.4512 | 0.4216 | 0.4512 | 0.4636 | **0.4030** | 0.5019 | 0.5019 | 0.4560 | 0.3317 | 0.3312 | 0.3330 | 0.3292 |
| mixed_priority | 10 | 0.8646 | 0.8646 | 0.7866 | 0.8646 | 0.8646 | 0.6976 | **0.5608** | 0.5608 | 0.8646 | 0.5669 | 0.5587 | 0.5601 | 0.4382 |
| multi_model | 10 | 0.7701 | 0.7701 | 0.7694 | 0.7701 | 0.7701 | 0.7617 | **0.6945** | 0.6945 | 0.7701 | 0.6962 | 0.6940 | 0.6950 | 0.6215 |
| multimodel_skew | 10 | 0.6381 | **0.4813** | 0.5556 | 0.4813 | 0.6694 | 0.6282 | 0.4913 | 0.4813 | 0.6381 | 0.6723 | 0.9846 | 0.6690 | 0.4813 |
| single_inference | 10 | 0.7997 | 0.7997 | 0.6542 | 0.7997 | 0.7997 | 0.5999 | **0.4372** | 0.4372 | 0.7997 | 0.4378 | 0.4372 | 0.4427 | 0.4314 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| adversarial | load_mru | slm | +0.7647 | 0.0968 | [+0.6955, +0.8339] | worse | worse |
| adversarial | load_mru | xgboost | -0.0080 | 0.0030 | [-0.0102, -0.0058] | better | better |
| adversarial | load_mru | mlp | +0.0000 | 0.0000 | [+0.0000, +0.0000] | no difference shown | – |
| adversarial | load_mru | cacheus | -0.0083 | 0.0032 | [-0.0106, -0.0060] | better | better |
| burst_load | random | slm | +0.0530 | 0.0590 | [+0.0108, +0.0952] | worse | – |
| burst_load | random | xgboost | -0.0712 | 0.0488 | [-0.1061, -0.0363] | better | better |
| burst_load | random | mlp | -0.0717 | 0.0495 | [-0.1071, -0.0363] | better | better |
| burst_load | random | cacheus | -0.0700 | 0.0479 | [-0.1042, -0.0358] | better | better |
| mixed_priority | first_candidate | slm | +0.3038 | 0.0289 | [+0.2831, +0.3244] | worse | worse |
| mixed_priority | first_candidate | xgboost | +0.0060 | 0.0313 | [-0.0164, +0.0284] | no difference shown | – |
| mixed_priority | first_candidate | mlp | -0.0022 | 0.0008 | [-0.0027, -0.0016] | better | better |
| mixed_priority | first_candidate | cacheus | -0.0008 | 0.0321 | [-0.0237, +0.0222] | no difference shown | – |
| multi_model | first_candidate | slm | +0.0757 | 0.0267 | [+0.0566, +0.0947] | worse | worse |
| multi_model | first_candidate | xgboost | +0.0018 | 0.0063 | [-0.0027, +0.0063] | no difference shown | – |
| multi_model | first_candidate | mlp | -0.0005 | 0.0008 | [-0.0010, +0.0001] | no difference shown | – |
| multi_model | first_candidate | cacheus | +0.0005 | 0.0060 | [-0.0038, +0.0048] | no difference shown | – |
| multimodel_skew | lfu | slm | +0.1569 | 0.1178 | [+0.0726, +0.2411] | worse | – |
| multimodel_skew | lfu | xgboost | +0.1910 | 0.0838 | [+0.1310, +0.2510] | worse | worse |
| multimodel_skew | lfu | mlp | +0.5033 | 0.0626 | [+0.4586, +0.5481] | worse | worse |
| multimodel_skew | lfu | cacheus | +0.1877 | 0.1121 | [+0.1075, +0.2680] | worse | worse |
| single_inference | first_candidate | slm | +0.3626 | 0.1713 | [+0.2400, +0.4851] | worse | worse |
| single_inference | first_candidate | xgboost | +0.0006 | 0.0082 | [-0.0053, +0.0065] | no difference shown | – |
| single_inference | first_candidate | mlp | +0.0000 | 0.0000 | [+0.0000, +0.0000] | no difference shown | – |
| single_inference | first_candidate | cacheus | +0.0055 | 0.0051 | [+0.0018, +0.0091] | worse | – |



#### train-exact

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| adversarial | 1 | 1.0000 | 1.0000 | 0.0584 | 1.0000 | 1.0000 | **0.0418** | 0.0432 | 0.0430 | 1.0000 | 0.0286 | 0.0430 | 0.0284 | 0.0284 |
| burst_load | 1 | 0.5406 | 0.5406 | 0.4631 | 0.5406 | 0.5627 | **0.4114** | 0.6697 | 0.6697 | 0.5406 | 0.3266 | 0.3229 | 0.3229 | 0.3192 |
| gpu_contention | 1 | 0.7277 | 0.7277 | 0.7277 | 0.7277 | 0.7277 | 0.7270 | **0.6690** | 0.6690 | 0.7277 | 0.6760 | 0.6690 | 0.6760 | 0.6396 |
| hot_swap | 1 | 0.7594 | 0.7594 | 0.7594 | 0.7594 | 0.7594 | 0.7470 | **0.6930** | 0.6930 | 0.7594 | 0.6722 | 0.6930 | 0.6738 | 0.6245 |
| mixed_priority | 1 | 0.8647 | 0.8647 | 0.7617 | 0.8647 | 0.8647 | 0.7030 | **0.5629** | 0.5629 | 0.8647 | 0.5102 | 0.5605 | 0.5018 | 0.4431 |
| multi_model | 1 | 0.8210 | 0.8210 | 0.8156 | 0.8210 | 0.8210 | 0.7937 | **0.6980** | 0.6980 | 0.8210 | 0.6951 | 0.6961 | 0.6912 | 0.5839 |
| multimodel_skew | 1 | 0.7500 | **0.5062** | 0.5977 | 0.5062 | 0.7500 | 0.6771 | 0.5164 | 0.5062 | 0.7500 | 0.6266 | 0.9857 | 0.5932 | 0.5062 |
| single_inference | 1 | 0.7905 | 0.7905 | 0.7905 | 0.7905 | 0.7905 | 0.7477 | **0.5572** | 0.5572 | 0.7905 | 0.5568 | 0.5572 | 0.5584 | 0.5535 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| adversarial | random | slm | +0.9582 | – | – | n = 1 | – |
| adversarial | random | xgboost | -0.0132 | – | – | n = 1 | – |
| adversarial | random | mlp | +0.0012 | – | – | n = 1 | – |
| adversarial | random | cacheus | -0.0134 | – | – | n = 1 | – |
| burst_load | random | slm | +0.1292 | – | – | n = 1 | – |
| burst_load | random | xgboost | -0.0849 | – | – | n = 1 | – |
| burst_load | random | mlp | -0.0886 | – | – | n = 1 | – |
| burst_load | random | cacheus | -0.0886 | – | – | n = 1 | – |
| gpu_contention | first_candidate | slm | +0.0587 | – | – | n = 1 | – |
| gpu_contention | first_candidate | xgboost | +0.0070 | – | – | n = 1 | – |
| gpu_contention | first_candidate | mlp | +0.0000 | – | – | n = 1 | – |
| gpu_contention | first_candidate | cacheus | +0.0070 | – | – | n = 1 | – |
| hot_swap | first_candidate | slm | +0.0664 | – | – | n = 1 | – |
| hot_swap | first_candidate | xgboost | -0.0208 | – | – | n = 1 | – |
| hot_swap | first_candidate | mlp | +0.0000 | – | – | n = 1 | – |
| hot_swap | first_candidate | cacheus | -0.0192 | – | – | n = 1 | – |
| mixed_priority | first_candidate | slm | +0.3018 | – | – | n = 1 | – |
| mixed_priority | first_candidate | xgboost | -0.0527 | – | – | n = 1 | – |
| mixed_priority | first_candidate | mlp | -0.0024 | – | – | n = 1 | – |
| mixed_priority | first_candidate | cacheus | -0.0611 | – | – | n = 1 | – |
| multi_model | first_candidate | slm | +0.1229 | – | – | n = 1 | – |
| multi_model | first_candidate | xgboost | -0.0029 | – | – | n = 1 | – |
| multi_model | first_candidate | mlp | -0.0020 | – | – | n = 1 | – |
| multi_model | first_candidate | cacheus | -0.0068 | – | – | n = 1 | – |
| multimodel_skew | lfu | slm | +0.2438 | – | – | n = 1 | – |
| multimodel_skew | lfu | xgboost | +0.1203 | – | – | n = 1 | – |
| multimodel_skew | lfu | mlp | +0.4794 | – | – | n = 1 | – |
| multimodel_skew | lfu | cacheus | +0.0870 | – | – | n = 1 | – |
| single_inference | first_candidate | slm | +0.2333 | – | – | n = 1 | – |
| single_inference | first_candidate | xgboost | -0.0004 | – | – | n = 1 | – |
| single_inference | first_candidate | mlp | +0.0000 | – | – | n = 1 | – |
| single_inference | first_candidate | cacheus | +0.0012 | – | – | n = 1 | – |

Where the learned policies are better than the best simple policy (interval excludes zero), relative to its fault rate:

| point | policy | reduction |
|---|---|---|
| burst_load (best simple: random 0.4030) | xgboost / mlp / cacheus | 17.7 % / 17.8 % / 17.4 % |
| hot_swap, held out (first_candidate 0.6745) | xgboost / cacheus | 4.2 % / 3.6 % |
| adversarial (load_mru 0.2353) | xgboost / cacheus | 3.4 % / 3.5 % |
| mixed_priority (first_candidate 0.5608) | mlp | 0.39 % |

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

### Set `real`: 8 traces, 8 points, 0 comparisons

#### real (split: ood-real)

| point | n | lru | lfu | arc | arc_ref | clock | random | first_candidate | load_mru | slm | xgboost | mlp | cacheus | belady |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| llama-3.2-1b@0.25 | 1 | 0.7688 | 0.6855 | **0.6426** | 0.6575 | 0.7688 | 0.7099 | 0.6990 | 0.6990 | 0.7688 | 0.7695 | 0.6990 | 0.7636 | 0.4834 |
| llama-3.2-1b@0.5 | 1 | 0.6122 | 0.3576 | 0.6110 | **0.3560** | 0.6122 | 0.5448 | 0.4555 | 0.4555 | 0.6122 | 0.5056 | 0.4555 | 0.5355 | 0.3095 |
| llama-3.2-1b@0.75 | 1 | 0.6078 | 0.3341 | 0.3091 | 0.6075 | 0.6114 | 0.3060 | 0.2223 | **0.2223** | 0.6078 | 0.2822 | 0.2223 | 0.2884 | 0.1556 |
| llama-3.2-1b@0.9 | 1 | 0.6078 | 0.3209 | 0.1271 | 0.6065 | 0.6109 | 0.1284 | **0.0874** | 0.0903 | 0.6078 | 0.1145 | 0.0903 | 0.1117 | 0.0641 |
| qwen2.5-1.5b@0.25 | 1 | 0.6398 | 0.5895 | 0.6398 | **0.5213** | 0.6398 | 0.6388 | 0.7511 | 0.7624 | 0.6398 | 0.6954 | 0.7624 | 0.6978 | 0.4798 |
| qwen2.5-1.5b@0.5 | 1 | 0.6352 | 0.5543 | 0.6362 | 0.5213 | 0.6352 | 0.5164 | 0.4863 | **0.4863** | 0.6352 | 0.4563 | 0.4863 | 0.4653 | 0.3204 |
| qwen2.5-1.5b@0.75 | 1 | 0.6307 | 0.5259 | 0.3204 | 0.5213 | 0.6335 | 0.2940 | **0.2101** | 0.2169 | 0.6307 | 0.2138 | 0.2169 | 0.2367 | 0.1618 |
| qwen2.5-1.5b@0.9 | 1 | 0.6296 | 0.4998 | 0.1308 | 0.6287 | 0.6332 | 0.1245 | 0.0755 | **0.0755** | 0.6296 | 0.0737 | 0.0755 | 0.0881 | 0.0666 |

Paired difference against the point's best simple policy (fault rate, policy minus best simple; negative = fewer faults):

| point | best simple | policy | mean diff | SD | 95 % CI | verdict | Bonferroni |
|---|---|---|---|---|---|---|---|
| llama-3.2-1b@0.25 | arc | slm | +0.1262 | – | – | n = 1 | – |
| llama-3.2-1b@0.25 | arc | xgboost | +0.1269 | – | – | n = 1 | – |
| llama-3.2-1b@0.25 | arc | mlp | +0.0564 | – | – | n = 1 | – |
| llama-3.2-1b@0.25 | arc | cacheus | +0.1209 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | slm | +0.2561 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | xgboost | +0.1496 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | mlp | +0.0995 | – | – | n = 1 | – |
| llama-3.2-1b@0.5 | arc_ref | cacheus | +0.1795 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | slm | +0.3855 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | xgboost | +0.0599 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | mlp | +0.0000 | – | – | n = 1 | – |
| llama-3.2-1b@0.75 | load_mru | cacheus | +0.0662 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | slm | +0.5204 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | xgboost | +0.0271 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | mlp | +0.0029 | – | – | n = 1 | – |
| llama-3.2-1b@0.9 | first_candidate | cacheus | +0.0243 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | slm | +0.1185 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | xgboost | +0.1741 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | mlp | +0.2412 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.25 | arc_ref | cacheus | +0.1766 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | slm | +0.1490 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | xgboost | -0.0300 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | mlp | +0.0000 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.5 | load_mru | cacheus | -0.0210 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | slm | +0.4206 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | xgboost | +0.0037 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | mlp | +0.0068 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.75 | first_candidate | cacheus | +0.0266 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | slm | +0.5541 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | xgboost | -0.0018 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | mlp | +0.0000 | – | – | n = 1 | – |
| qwen2.5-1.5b@0.9 | load_mru | cacheus | +0.0126 | – | – | n = 1 | – |

### Headline: pooled over each split

| set | split | traces | mean best-simple fault rate | policy | mean diff vs best simple | 95 % CI |
|---|---|---|---|---|---|---|
| real | ood-real | 8 | 0.3252 | belady | -0.0700 | [-0.1199, -0.0201] |
| real | ood-real | 8 | 0.3252 | cacheus | +0.0732 | [+0.0089, +0.1375] |
| real | ood-real | 8 | 0.3252 | mlp | +0.0509 | [-0.0202, +0.1219] |
| real | ood-real | 8 | 0.3252 | slm | +0.3163 | [+0.1678, +0.4648] |
| real | ood-real | 8 | 0.3252 | xgboost | +0.0637 | [-0.0007, +0.1281] |

### Tally (95 % CI verdicts)

| set | policy | better | no difference shown | worse | n = 1 |
|---|---|---|---|---|---|
| real | cacheus | 0 | 0 | 0 | 8 |
| real | mlp | 0 | 0 | 0 | 8 |
| real | slm | 0 | 0 | 0 | 8 |
| real | xgboost | 0 | 0 | 0 | 8 |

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

| board | fill | candidates | slm | xgboost | mlp | cacheus |
|---|---|---|---|---|---|---|
| jetson-nano-1 | 2 MB RAM copy (1.22 ms) | 8 | 0.03 % | 0.22 % | 0.22 % | 0.48 % |
| jetson-nano-1 | 2 MB RAM copy (1.22 ms) | 64 | 0.15 % | 1.46 % | 1.47 % | 2.98 % |
| jetson-nano-1 | 2 MB RAM copy (1.22 ms) | 256 | 0.50 % | 7.27 % | 7.28 % | 13.75 % |
| pi-5-2 | 2 MB RAM copy (2.80 ms) | 8 | 0.02 % | 0.16 % | 0.16 % | 0.35 % |
| pi-5-2 | 2 MB RAM copy (2.80 ms) | 64 | 0.13 % | 1.12 % | 1.12 % | 2.27 % |
| pi-5-2 | 2 MB RAM copy (2.80 ms) | 256 | 0.42 % | 5.34 % | 5.33 % | 10.28 % |
| pi-5-2 | 2 MB littlefs-over-RAM read (5.23 ms) | 8 | 0.01 % | 0.08 % | 0.09 % | 0.19 % |
| pi-5-2 | 2 MB littlefs-over-RAM read (5.23 ms) | 64 | 0.07 % | 0.60 % | 0.60 % | 1.23 % |
| pi-5-2 | 2 MB littlefs-over-RAM read (5.23 ms) | 256 | 0.23 % | 2.92 % | 2.92 % | 5.77 % |

Cell: the fault reduction against the cheapest simple policy (first_candidate, lru or lfu at that size) needed before the learned policy's own decision time is paid back.

**Against the measured differences** (64 candidates, the weight pool of §5.2): wherever the learned policies are better, the gain clears the break-even, except the MLP's 0.39 % on mixed_priority:

| point | gain | threshold |
|---|---|---|
| burst_load | 17.7 % | 1.1-1.5 % |
| hot_swap (XGBoost) | 4.2 % | 1.1-1.5 % |
| adversarial (XGBoost) | 3.4 % | 1.1-1.5 % |
| hot_swap (CACHEUS) | 3.6 % | 2.3-3.0 % |
| adversarial (CACHEUS) | 3.5 % | 2.3-3.0 % |

In those cells the decision cost does not cancel the win. Everywhere else the learned policies fault as much as or more than the best simple policy, and pay the decision cost on top.

## 8. The candidate-order control

`research.rs`'s `Permuted` wrapper (`<policy>@rev`, `<policy>@shuf`) reverses or shuffles the candidate list before the inner policy sees it, and maps the answer back. An order-free policy is unchanged. The run used seeds 1001-1003 of every family point (45 traces), all 80 page-sim instances and the 8 train-exact traces: 133 traces, with the job list in [`results/perm.manifest.tsv`](../../evidence/eviction-review-1/results/perm.manifest.tsv) ([`results/perm.csv`](../../evidence/eviction-review-1/results/perm.csv), [`analyze_perm.py`](../../evidence/eviction-review-1/analyze_perm.py)). The test `permuted_candidates_change_only_order_dependent_policies` pins the LRU, Bélády and first_candidate rows.

| group | traces | first_candidate@rev | first_candidate@shuf | lru@shuf | mlp@rev | mlp@shuf | xgboost@shuf | cacheus@shuf |
|---|---|---|---|---|---|---|---|---|
| train | 8 | -0.4 % (6/8 equal) | +14.9 % (0/8 equal) | +0.0 % (8/8 equal) | -0.1 % (1/8 equal) | -0.0 % (3/8 equal) | +8.1 % (0/8 equal) | +1.8 % (3/8 equal) |
| pagesim | 80 | -0.4 % (62/80 equal) | +20.6 % (2/80 equal) | +0.0 % (80/80 equal) | -0.1 % (20/80 equal) | -0.2 % (35/80 equal) | +5.8 % (10/80 equal) | +0.7 % (21/80 equal) |
| loop | 9 | -0.0 % (5/9 equal) | +54.7 % (0/9 equal) | +0.0 % (9/9 equal) | -0.3 % (0/9 equal) | -13.9 % (0/9 equal) | -0.0 % (6/9 equal) | +0.0 % (6/9 equal) |
| scan | 9 | -1.3 % (0/9 equal) | +80.2 % (0/9 equal) | +0.0 % (9/9 equal) | +17.3 % (0/9 equal) | -19.3 % (0/9 equal) | +0.0 % (9/9 equal) | +0.0 % (9/9 equal) |
| zipf | 9 | -4.2 % (0/9 equal) | +5.9 % (0/9 equal) | +0.0 % (9/9 equal) | +13.2 % (0/9 equal) | +8.3 % (1/9 equal) | -0.0 % (6/9 equal) | -0.0 % (6/9 equal) |
| phase | 9 | +0.0 % (0/9 equal) | -39.8 % (0/9 equal) | +0.0 % (9/9 equal) | +0.0 % (3/9 equal) | +0.0 % (5/9 equal) | +0.0 % (9/9 equal) | +0.0 % (9/9 equal) |
| mixed | 9 | -0.8 % (0/9 equal) | +27.0 % (0/9 equal) | +0.0 % (9/9 equal) | -0.0 % (2/9 equal) | +0.6 % (0/9 equal) | +0.0 % (9/9 equal) | +0.0 % (9/9 equal) |
| all | 133 | -0.8 % (73/133 equal) | +9.7 % (2/133 equal) | +0.0 % (133/133 equal) | +2.2 % (26/133 equal) | -1.4 % (44/133 equal) | +1.7 % (49/133 equal) | +0.2 % (63/133 equal) |

Cell: change in total faults when the candidate list is permuted (permuted minus original, relative to original), and the number of traces whose fault count did not change.

How to read it:

- **LRU** is unchanged on every trace, as an order-free policy must be.
- **first_candidate** reversed is still "evict a fixed slot". Under first-fit that slot still holds the newest block, so it differs only slightly, mostly in the first decisions. Shuffled, it is random eviction.
- **The MLP** changes on 107 of 133 traces when reversed and on 89 when shuffled. A shuffle *helps* it on loops (−13.9 %) and scans (−19.3 %): its ties were going to the newest block, and spreading them out does better there.
- **XGBoost and CACHEUS** produce fewer exact ties. They are order-sensitive on the page-sim traces (XGBoost +5.8 % shuffled) and nearly order-free on the families.

## 9. Proposed wording

These are proposals; the owner decides. Each replaces the named passage, and none of those files were edited.

**README, "Research: learned kernel policies", second paragraph:**

> The measurements so far are negative for learned eviction. On workloads from the caching literature (loops, scans, Zipf, phase shifts, mixed working sets) every learned eviction policy faults more than the best simple policy at each point, in some cases more than random eviction. On fresh instances of the project's own training scenarios they beat the best simple policy on a few, by up to 7 points of fault rate on one (burst_load) and by under 3 elsewhere. The MLP mostly reproduces a trivial "evict the newest block" policy, because ties in its scores go to the first candidate, and the allocator puts the newest block there. Real decode traces from Qwen and Llama show the same. A decision costs 18 µs (XGBoost, MLP) to 37 µs (CACHEUS) per 64 candidates on the Jetson; that is paid back where a win exists. The scheduler results cannot separate the policies from noise on deadline misses. The CPU scheduler MLP takes 30 µs per decision on the Jetson.

**README results table, row "Learned page eviction":**

> | Learned page eviction | worse than the best simple policy on all 15 out-of-distribution workload points; better on 2-3 of 8 in-distribution scenarios (by 0.4-7 points), equal or worse on the rest | — | [policies](docs/results.md#learned-kernel-policies) |

**`docs/results.md`, the eviction "What these show" list (lines 404-427):**

- Replace the first two bullets with:

  > - On the eight embedded traces the learned policies fault less than LRU, LFU and ARC on seven. Seven of those traces are the training traces themselves (eviction-review-1 §2.2), so this is a training-set score.
  > - A trivial policy matches most of it: `first_candidate` evicts the block loaded last (first-fit refills slot 0), and the MLP's tied scores resolve to the same block.
  > - On fresh instances of the same scenarios, the learned policies beat the best simple policy only on burst_load, hot_swap, adversarial and (MLP) mixed_priority, by 0.4 to 7 points. On the literature families they lose everywhere. See `docs/archive/structural/eviction-review-1.md`.

- Replace "The traces are synthetic … No real workload trace has been replayed." with:

  > Real decode traces (Qwen2.5-1.5B, Llama-3.2-1B, captured with `slm trace`) have been replayed at four cache sizes: > the MLP equals "evict the newest load" on all eight, XGBoost is below the best simple policy on two of eight (single traces, no intervals), and the best simple policy changes with the cache size (eviction-review-1 §6). Those traces are what a 2 MiB pager would be asked for; SLM-OS does not demand-page weights yet.

- Replace the #1442 bullet with:

  > `bench eviction` is deterministic since #1522 (identical on 6 boots across two boards).

**Batch 6 documents:**

- **`docs/fact-sheets/ai-eviction.md` and `docs/eviction.md`.** Wherever the learned policies are said to "win the in-distribution sweeps" (e.g. `eviction.md` around line 514), add:

  > The e2e traces are the training traces (seed 42, deterministic generators); on new instances the MLP is within 0.0005 of first_candidate's fault rate on five of eight scenarios, and the learned policies beat the best simple policy on four, by at most 7 points (eviction-review-1).

- **`docs/eviction.md` around line 1184.** Next to "the retrained K=16 hits Belady-optimal on `multimodel_skew`", add:

  > in page-sim's Python simulator; the kernel replay of the same trace gives 62.7 % against LFU's and Bélády's 50.6 % (eviction-review-1 §3).

- **`docs/eviction-xgboost-graduation.md`.** In the promotion criteria (#953), add:

  > Promotion needs a better-than-best-simple result with an interval excluding zero on held-out and out-of-distribution traces, not a comparison with LRU on the e2e traces.

## 10. Issues filed

Filed, not fixed, because each is outside the review's scope or would change shipped behaviour:

| issue | what |
|---|---|
| [#1524](https://github.com/SLM-OS/SLM-Operating-System/issues/1524) | `model_mem`: the 8-bit slot generation wraps, so a handle that went stale 256 reuses ago validates again. The replay is now keyed on slots; the allocator is unchanged. |
| [#1527](https://github.com/SLM-OS/SLM-Operating-System/issues/1527) | Learned eviction policies break ties by candidate slot order (stable-sort ranks, first-index argmax). |
| [#1528](https://github.com/SLM-OS/SLM-Operating-System/issues/1528) | The shipped `ARCPolicy` sees only faults and keys on slot ids, so in the replay it is not ARC. |
| [#1529](https://github.com/SLM-OS/SLM-Operating-System/issues/1529) | `docs/results.md` and `docs/eviction.md` still give `bench eviction` figures from before #1522. |
| [#1530](https://github.com/SLM-OS/SLM-Operating-System/issues/1530) | The kernel's XGBoost gives 62.7 % on multimodel_skew where page-sim's reaches the optimum (50.6 %). |

## 11. Board changes

| board | changes | state at release |
|---|---|---|
| pi-5-2 | Test images in `kernel_2712.img`, with the original kept as `kernel_2712.img.pre-evr1`; restored afterwards (sha256 `7218fe57…`). A 4 MiB temporary file in `/mnt/files` was created and deleted. | off, as at claim. Power-on boots the original SLM-OS kernel to `slmos>`. |
| jetson-nano-1 | UEFI-direct session boots (SESSION.efi, BootNext), cleared afterwards. **Kept:** `\slmos\models\llama-3.2-1b-instruct-q4_k_m.gguf` on the NVMe ESP (sha256 `6f85a640…`). | on, at SD Linux, as at claim. Power-on falls through BootOrder to SD Linux; SLMOS.efi, BootOrder and Boot000D are unchanged. |

Both were released through labctl custody with fingerprints.

## 12. Dissent

Where this review is weakest, stated against its own conclusions:

- **The "best simple policy" is chosen after the fact, per point.** A deployed system runs one policy and cannot pick the winner per workload. Against one fixed simple policy the learned ones look better. Against LRU, the shipped default, XGBoost has the lower mean fault rate on every page-sim point except multimodel_skew. The review's comparison answers "does learning beat the best simple choice", which is the question asked. It is not "does learning beat the default".
- **Two of the eight simple policies are not shipped.** `arc_ref` (published ARC) and `load_mru` are research baselines. arc_ref is the best simple policy on the mixed family. load_mru ties first_candidate wherever it is best. Without either, the mixed-family verdict is unchanged: XGBoost 0.86 against first_candidate 0.62.
- **The literature families measure feature-space mismatch as much as policy quality.** Every access in them is "model 2, layer k, access_pattern 0", with layer indices far outside anything in training. A learned policy given features it never saw is expected to fail. The families show that it does, not why.
- **The real traces are not paging.** SLM-OS holds the whole model in memory, so the traces are what a 2 MiB pager would be asked for at cache sizes the review chose. They come from one prompt, one sampler seed and 96 tokens each, on the CPU path. Decode reads every weight once per token, so a decode trace is a loop by construction, and loops favour "evict the newest". A prefill-heavy, multi-request or GPU trace could rank the policies differently.
- **Intervals rest on 10 seeds and a t approximation.** Fault-rate differences are bounded and sometimes identical across seeds (SD 0), where a t interval is degenerate. Under Bonferroni over each set's comparisons, the in-distribution "better" verdicts for hot_swap (XGBoost, CACHEUS) do not survive. The burst_load, adversarial and mixed_priority (MLP) verdicts do.
- **The fault cost is the cheapest fault there is.** A RAM copy, and on the Pi 5 a littlefs-over-RAM read, not an SD or NVMe read; the VFS has no raw block read. A real reload is slower, which makes the decision cost matter even less. Break-even is the strictest case for the learned policies, so it cannot overstate their cost.
- **Provenance is partly taken on trust.** The shipped MLP weights could not be regenerated bit for bit. That XGBoost held out hot_swap and gpu_contention rests on #989 having used `train_all.py`. If XGBoost did see those scenarios, its hot_swap win moves from held-out to in-distribution.
- **The reviewer changed the instrument.** The slot-owner fix in the replay changed two embedded e2e cells by 1 and 6 faults (gpu_contention: first_candidate 2869→2870, MLP 2864→2870). The independent simulator agrees with the fixed replay on every comparable trace. The fix is still the reviewer's own.
- **The permutation control is smaller than the main run.** It uses 3 seeds per family point, not 10. It is used for "does order matter", which needs one counterexample per policy. It is not used for effect sizes.
