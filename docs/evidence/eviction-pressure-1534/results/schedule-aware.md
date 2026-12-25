# Schedule-aware rule, replayed offline (#1534 training gate)

**Result: the rule closes at least 98 % of the gap between the best shipped policy and perfect eviction on all ten traces in the pool just under the largest model** (Pi 48 blocks, Jetson 448). [The gate](https://github.com/SLM-OS/SLM-Operating-System/issues/1534) asks for 90 % there, so by the gate no eviction policy is trained.

The rule:

1. Evict the idle models' blocks first, least recently used first.
2. If there are none, evict the running model's block whose next use is furthest away in its fixed read order.
3. A block that holds only embedding rows, and that the output layer doesn't read, has no place in that order. It counts as furthest away; among several, the least recently used goes first.

**The Jetson result depends on point 3,** which the gate leaves open. Ranked as nearest (needed soonest) instead, those blocks pile up as they do under idle-models-first, and the rule falls below 90 % on every Jetson trace. The Pi counts are the same either way.

| Jetson trace, 448 blocks | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|
| Faults, ranked as furthest (the rule) | 13598 | 18108 | 6336 | 14194 | 10067 |
| Faults, ranked as nearest | 20710 | 31447 | 8341 | 20647 | 13557 |
| Closes, ranked as furthest (the rule) | 99.3 % | 99.9 % | 99.9 % | 99.5 % | 100.0 % |
| Closes, ranked as nearest | 7.7 % | −43.3 % | 79.8 % | 48.0 % | 79.6 % |

On trace 2, "nearest" is worse than the best shipped policy.

**Which models point 3 applies to.** If the output layer also reads the embedding blocks (tied weights), their next use is known. The traces, the model files and the code agree:

| Model | Boards | The output layer reads | Embedding blocks |
|---|---|---|---|
| SmolLM2-135M | Pi and Jetson | the whole embedding matrix, at the end of every pass (tied) | all in the fixed order, so the replay uses their known next use; point 3 never applies |
| Llama-3.2-1B | Jetson | the same (tied) | the same |
| Qwen2.5-1.5B | Jetson | its own `output.weight` | read only for the current token's row; no pass reads that row's bytes again. Two blocks also hold other tensors and are in the fixed order; the rest hold only embedding rows |

So point 3 applies only to Qwen's embedding-only blocks, 15 to 29 per trace. When one is read again, that is typically 14 to 18 of Qwen's passes later (median by trace). "Furthest" uses no knowledge of the future: which block comes next depends on the token. The Pi runs only SmolLM2, which is why its counts don't change.

The result does not hang on the shipped policies' exact counts. The rule reaches 90 % as long as the best shipped policy has at least the number of faults in column "90 % from". In that pool every count obtained here is at least 1.5 times as high, at every timing tried for `arc`.

**Limits.** Offline replay, refills from RAM, CPU path only. The rule is not in SLM-OS, no board has run it, and its own run time is not measured. It needs the position within the pass. The weight pager has that, but under ADR 0019 the kernel sees only faults and would have to infer it from the faulting block, which is not tested.

Below is the output of `tools/schedule_aware.py`, `tools/tight_pool.py` and `tools/why_idle_first.py`; the first explains the columns.

- **`arc`** is modelled with time passing ([arc-timed.csv](arc-timed.csv)), at the nominal timing; "range" is over its other timings. Until 2026-12-24 the table held the counts of a host test whose clock stands still ([Correction](../README.md#correction-2026-12-24-the-arc-figures)).
- **The other shipped policies** are in [kernel-policies.csv](kernel-policies.csv): the shipped code, run by the same host test (`eviction_review_eval`, features `slm,ai_eviction_models`, workspace pool 32, seed 1). `lru`, `lfu` and `first_candidate` don't depend on the clock; `lfu` is counted by the tool. `slm` ran without its active-model signal.
- **The learned policies' counts (`xgboost`, `mlp`, `cacheus`, `cacheus_all5`) are not a board's.** Their inputs see a simulated clock of 1 ms per access. That matters a lot: a first run on traces without the K/V accesses, so with fewer ticks, gave `xgboost` 64834 faults instead of 15483 on Pi trace 1. The two `cacheus` policies also learn from blocks faulted back within 200 ms, and that clock stands still in the test, as it did for `arc`.

## Pi 5

Read order per model, over all passes of all traces:

| Model slot | Traces | Passes | Reads per pass without the embedding row | Distinct orders | Distinct embedding blocks |
|---|---|---|---|---|---|
| 0 | 5 | 1360 | 272 | 1 | 14 |
| 1 | 5 | 1242 | 272 | 1 | 14 |
| 2 | 5 | 661 | 272 | 1 | 12 |

64 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes | range | 90 % from |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| pi-seed1 | 355 | 62222 | 62664 | 6308 | 625 cacheus_all5 | 331 | 331 | 318 | lru | 64.9% | 64.9% | 64.9% | 448 |
| pi-seed2 | 204 | 38048 | 38227 | 204 | 295 cacheus_all5 | 204 | 204 | 191 | lru | 0.0% | 0.0% | 0.0% | 321 |
| pi-seed3 | 255 | 53932 | 54108 | 255 | 423 cacheus_all5 | 255 | 255 | 242 | lru | 0.0% | 0.0% | 0.0% | 372 |
| pi-seed4 | 254 | 77819 | 77970 | 6992 | 359 cacheus_all5 | 242 | 242 | 229 | lru | 48.0% | 48.0% | 48.0% | 359 |
| pi-seed5 | 204 | 35718 | 35954 | 204 | 309 cacheus_all5 | 204 | 204 | 191 | lru | 0.0% | 0.0% | 0.0% | 321 |

48 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes | range | 90 % from |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| pi-seed1 | 30430 | 75647 | 82604 | 5040 | 8201 cacheus_all5 | 2732 | 2474 | 2426 | arc | 88.3% | 98.2% | 98.2% | 2906 |
| pi-seed2 | 28744 | 46159 | 47575 | 4646 | 7837 cacheus_all5 | 2461 | 2216 | 2171 | arc | 88.3% | 98.2% | 98.2% | 2621 |
| pi-seed3 | 30189 | 62560 | 63091 | 4915 | 8267 cacheus_all5 | 2630 | 2361 | 2316 | arc | 87.9% | 98.3% | 98.3% | 2766 |
| pi-seed4 | 28209 | 83052 | 85142 | 4607 | 7280 cacheus_all5 | 2467 | 2225 | 2178 | arc | 88.1% | 98.1% | 98.1% | 2648 |
| pi-seed5 | 29458 | 47233 | 47978 | 4758 | 8258 cacheus_all5 | 2524 | 2253 | 2217 | arc | 87.9% | 98.6% | 98.6% | 2577 |

## Jetson

Read order per model, over all passes of all traces:

| Model slot | Traces | Passes | Reads per pass without the embedding row | Distinct orders | Distinct embedding blocks |
|---|---|---|---|---|---|
| 0 | 5 | 2517 | 338 | 1 | 36 |
| 1 | 3 | 405 | 146 | 1 | 30 |
| 2 | 5 | 943 | 272 | 1 | 14 |

512 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes | range | 90 % from |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| jetson-seed1 | 1412 | 51386 | 54810 | 1412 | 1618 cacheus_all5 | 1334 | 1334 | 1283 | lru | 60.5% | 60.5% | 60.5% | 1793 |
| jetson-seed2 | 979 | 2740 | 3940 | 813 | 618 cacheus_all5 | 574 | 574 | 574 | cacheus_all5 | 100.0% | 100.0% | 100.0% | 574 |
| jetson-seed3 | 1392 | 103958 | 134640 | 3345 | 1130 cacheus_all5 | 962 | 962 | 957 | cacheus_all5 | 97.1% | 97.1% | 97.1% | 1007 |
| jetson-seed4 | 1890 | 87863 | 93524 | 1718 | 3306 cacheus_all5 | 1407 | 1407 | 1356 | arc | 85.9% | 85.9% | 85.9% | 1866 |
| jetson-seed5 | 1958 | 150489 | 4332 | 12926 | 839 cacheus | 665 | 665 | 647 | cacheus | 90.6% | 90.6% | 90.6% | 827 |

448 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes | range | 90 % from |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| jetson-seed1 | 251745 | 226771 | 78313 | 21304 | 53593 cacheus | 22948 | 13598 | 13541 | arc | -21.2% | 99.3% | 99.3% to 99.5% | 14111 |
| jetson-seed2 | 359323 | 285307 | 27415 | 34762 | 27888 mlp | 36331 | 18108 | 18100 | first_candidate | -95.7% | 99.9% | 99.9% | 18180 |
| jetson-seed3 | 110310 | 155581 | 161716 | 16297 | 46872 cacheus_all5 | 9575 | 6336 | 6330 | arc | 67.4% | 99.9% | 99.9% to 100.0% | 6390 |
| jetson-seed4 | 262031 | 255511 | 117009 | 26652 | 117115 mlp | 23871 | 14194 | 14135 | arc | 22.2% | 99.5% | 99.3% to 99.6% | 14725 |
| jetson-seed5 | 189618 | 150489 | 30316 | 34486 | 27202 cacheus | 15894 | 10067 | 10060 | cacheus | 66.0% | 100.0% | 99.9% to 100.0% | 10130 |

## Why idle-models-first loses on Jetson trace 2

Trace 2 is almost only Qwen (model 0): 772 of 823 passes, two changes of model. Few blocks belong to an idle model, so the second half of the rule decides. The pool is 22 blocks smaller than the 470 Qwen reads in every pass, so about 22 faults per pass can't be avoided.

- **Main cause: embedding blocks pile up.** A block that holds only embedding rows is read now and then, when a token needs one of its rows, and ages in between. Idle-models-first evicts recently used blocks, so it rarely picks these once they have aged. At the end 23 of them sit in the pool, which about doubles the shortage. Without the embedding reads its faults per pass fall from 49.1 to 26.9.
- **Smaller cause: re-reads.** 101 of Qwen's blocks are read, left and read again in one pass, and the rule sometimes evicts one in between. Without these too, 22.7 are left, about the minimum.

`first_candidate` has neither problem (24.0 faults per pass). Idle-models-first has the same weakness in Qwen's passes on the other four traces, but there `first_candidate` faults more over the whole trace, because it leaves idle models' blocks in the pool. The tables for all five traces, each for the model with the most passes (on trace 3 that is SmolLM2, which fits the pool, so its table doesn't show the weakness):

jetson-seed1.sat.xz, 448 blocks. Passes by model: {0: 540, 2: 109, 1: 90}; changes of model: 3
Model 0: 470 blocks in 707 block reads per pass; 101 blocks are read, left and read again in the same pass

Model 0 alone, faults per pass:

| Second half of the rule | Recorded reads | No re-reads | No embedding rows | Neither | Embedding-only blocks in the pool at the end |
|---|---|---|---|---|---|
| used last, but the last 2 (idle-models-first) | 46.4 | 38.9 | 27.2 | 23.0 | 22 |
| used last | 53.9 | 40.1 | 30.9 | 22.9 | 21 |
| loaded last (what first_candidate does) | 24.2 | 24.2 | 23.8 | 23.8 | 0 |
| next use furthest away (schedule-aware) | 23.6 | 23.6 | 22.9 | 22.9 | |

Whole trace, faults: first_candidate 78313, idle models first, then used last but 2 22948, idle models first, then loaded last 13935, schedule-aware 13598

jetson-seed2.sat.xz, 448 blocks. Passes by model: {0: 772, 2: 51}; changes of model: 2
Model 0: 470 blocks in 707 block reads per pass; 101 blocks are read, left and read again in the same pass

Model 0 alone, faults per pass:

| Second half of the rule | Recorded reads | No re-reads | No embedding rows | Neither | Embedding-only blocks in the pool at the end |
|---|---|---|---|---|---|
| used last, but the last 2 (idle-models-first) | 49.1 | 41.2 | 26.9 | 22.7 | 23 |
| used last | 60.3 | 42.2 | 32.0 | 22.6 | 28 |
| loaded last (what first_candidate does) | 24.0 | 24.0 | 23.6 | 23.6 | 0 |
| next use furthest away (schedule-aware) | 23.3 | 23.3 | 22.6 | 22.6 | |

Whole trace, faults: first_candidate 27415, idle models first, then used last but 2 36331, idle models first, then loaded last 18591, schedule-aware 18108

jetson-seed3.sat.xz, 448 blocks. Passes by model: {1: 155, 2: 336, 0: 236}; changes of model: 4
Model 2: 51 blocks in 174 block reads per pass; 36 blocks are read, left and read again in the same pass

Model 2 alone, faults per pass:

| Second half of the rule | Recorded reads | No re-reads | No embedding rows | Neither | Embedding-only blocks in the pool at the end |
|---|---|---|---|---|---|
| used last, but the last 2 (idle-models-first) | 0.2 | 0.2 | 0.2 | 0.2 | 0 |
| used last | 0.2 | 0.2 | 0.2 | 0.2 | 0 |
| loaded last (what first_candidate does) | 0.2 | 0.2 | 0.2 | 0.2 | 0 |
| next use furthest away (schedule-aware) | 0.2 | 0.2 | 0.2 | 0.2 | |

Whole trace, faults: first_candidate 161716, idle models first, then used last but 2 9575, idle models first, then loaded last 6490, schedule-aware 6336

jetson-seed4.sat.xz, 448 blocks. Passes by model: {0: 562, 2: 122, 1: 160}; changes of model: 5
Model 0: 470 blocks in 707 block reads per pass; 101 blocks are read, left and read again in the same pass

Model 0 alone, faults per pass:

| Second half of the rule | Recorded reads | No re-reads | No embedding rows | Neither | Embedding-only blocks in the pool at the end |
|---|---|---|---|---|---|
| used last, but the last 2 (idle-models-first) | 48.4 | 42.2 | 27.0 | 22.9 | 21 |
| used last | 58.0 | 42.2 | 31.3 | 22.8 | 25 |
| loaded last (what first_candidate does) | 24.2 | 24.2 | 23.8 | 23.8 | 0 |
| next use furthest away (schedule-aware) | 23.5 | 23.5 | 22.8 | 22.8 | |

Whole trace, faults: first_candidate 117009, idle models first, then used last but 2 23871, idle models first, then loaded last 14547, schedule-aware 14194

jetson-seed5.sat.xz, 448 blocks. Passes by model: {2: 325, 0: 407}; changes of model: 7
Model 0: 470 blocks in 707 block reads per pass; 101 blocks are read, left and read again in the same pass

Model 0 alone, faults per pass:

| Second half of the rule | Recorded reads | No re-reads | No embedding rows | Neither | Embedding-only blocks in the pool at the end |
|---|---|---|---|---|---|
| used last, but the last 2 (idle-models-first) | 42.7 | 37.2 | 27.5 | 23.2 | 16 |
| used last | 53.8 | 38.3 | 32.7 | 23.1 | 20 |
| loaded last (what first_candidate does) | 24.5 | 24.5 | 24.1 | 24.1 | 0 |
| next use furthest away (schedule-aware) | 23.9 | 23.9 | 23.2 | 23.1 | |

Whole trace, faults: first_candidate 30316, idle models first, then used last but 2 15894, idle models first, then loaded last 10316, schedule-aware 10067

448 blocks. Reloads by when the block was needed again:

| Trace | Policy | Faults | First loads | Same pass | Next pass of the model | Later | Idle models' share of the pool at a fault | Median faults per pass, most-run model |
|---|---|---|---|---|---|---|---|---|
| jetson-seed1 | first_candidate | 78313 | 927 | 25951 | 51263 | 172 | 84% | 23 |
| jetson-seed1 | idle first | 22948 | 927 | 3497 | 18494 | 30 | 2% | 41 |
| jetson-seed1 | schedule | 13598 | 927 | 201 | 12298 | 172 | 4% | 22 |
| jetson-seed2 | first_candidate | 27415 | 550 | 7144 | 19471 | 250 | 33% | 23 |
| jetson-seed2 | idle first | 36331 | 550 | 5887 | 29855 | 39 | 0% | 47 |
| jetson-seed2 | schedule | 18108 | 550 | 287 | 17021 | 250 | 0% | 22 |
| jetson-seed3 | first_candidate | 161716 | 919 | 53807 | 106931 | 59 | 97% | 0 |
| jetson-seed3 | idle first | 9575 | 919 | 1408 | 7234 | 14 | 3% | 0 |
| jetson-seed3 | schedule | 6336 | 919 | 80 | 5278 | 59 | 4% | 0 |
| jetson-seed4 | first_candidate | 117009 | 930 | 36766 | 79141 | 172 | 89% | 23 |
| jetson-seed4 | idle first | 23871 | 930 | 3622 | 19283 | 36 | 2% | 41 |
| jetson-seed4 | schedule | 14194 | 930 | 206 | 12886 | 172 | 4% | 22 |
| jetson-seed5 | first_candidate | 30316 | 541 | 403 | 29245 | 127 | 11% | 73 |
| jetson-seed5 | idle first | 15894 | 541 | 2514 | 12801 | 38 | 1% | 38 |
| jetson-seed5 | schedule | 10067 | 541 | 154 | 9245 | 127 | 2% | 22 |

## Request speed, tight pool, trace 1

### Pi 5

Compute time of the 12 requests (s), from each measured arm without its faults: over-lru 15.91, over-lfu 15.32, over-first_candidate 15.21; resident (no pager) 14.59

| Arm | Estimated from | Request tok/s, estimated | Measured | Error |
|---|---|---|---|---|
| over-lru | over-lfu | 4.658 | 4.618 | +0.9% |
| over-lru | over-first_candidate | 4.666 | 4.618 | +1.0% |
| over-lfu | over-lru | 2.156 | 2.165 | -0.4% |
| over-lfu | over-first_candidate | 2.167 | 2.165 | +0.1% |
| over-first_candidate | over-lru | 1.993 | 2.002 | -0.4% |
| over-first_candidate | over-lfu | 2.000 | 2.002 | -0.1% |

Energy per fault 9.0 mJ, energy of the 12 requests without faults 115 J (resident 96 J); fit errors -0.0%, +0.0%, -0.0%

| Policy | Faults | Request tok/s | Of no pager | J/token | |
|---|---|---|---|---|---|
| resident (no pager) | - | 21.73 | 100 % | 0.302 | measured |
| over-lru | 30430 | 4.62 | 21% | 1.230 | measured |
| over-lfu | 75647 | 2.17 | 10% | 2.518 | measured |
| over-first_candidate | 82604 | 2.00 | 9% | 2.718 | measured |
| shipped arc, modelled, nominal | 5040 | 12.86 to 13.24 | 59% to 61% | 0.506 | estimate |
| idle first | 2732 | 15.35 to 15.89 | 71% to 73% | 0.440 | estimate |
| schedule-aware | 2474 | 15.69 to 16.26 | 72% to 75% | 0.433 | estimate |
| Belady | 2426 | 15.76 to 16.33 | 73% to 75% | 0.431 | estimate |

### Jetson

Compute time of the 12 requests (s), from each measured arm without its faults: over-lru 51.92, over-lfu 52.32, over-first_candidate 51.11; resident (no pager) 42.09

| Arm | Estimated from | Request tok/s, estimated | Measured | Error |
|---|---|---|---|---|
| over-lru | over-lfu | 0.761 | 0.762 | -0.1% |
| over-lru | over-first_candidate | 0.763 | 0.762 | +0.2% |
| over-lfu | over-lru | 0.833 | 0.832 | +0.1% |
| over-lfu | over-first_candidate | 0.835 | 0.832 | +0.4% |
| over-first_candidate | over-lru | 1.859 | 1.869 | -0.5% |
| over-first_candidate | over-lfu | 1.854 | 1.869 | -0.8% |

Energy per fault 15.7 mJ, energy of the 12 requests without faults 790 J (resident 728 J); fit errors +0.1%, -0.1%, +0.0%

| Policy | Faults | Request tok/s | Of no pager | J/token | |
|---|---|---|---|---|---|
| resident (no pager) | - | 6.56 | 100 % | 2.636 | measured |
| over-lru | 251745 | 0.76 | 12% | 17.180 | measured |
| over-lfu | 226771 | 0.83 | 13% | 15.798 | measured |
| over-first_candidate | 78313 | 1.87 | 29% | 7.319 | measured |
| shipped arc, modelled, nominal | 21304 | 3.51 to 3.57 | 54% to 54% | 4.076 | estimate |
| shipped arc, modelled, lowest | 21298 | 3.51 to 3.57 | 54% to 54% | 4.076 | estimate |
| shipped arc, modelled, highest | 26176 | 3.26 to 3.31 | 50% to 50% | 4.353 | estimate |
| idle first | 22948 | 3.42 to 3.48 | 52% to 53% | 4.170 | estimate |
| schedule-aware | 13598 | 4.00 to 4.07 | 61% to 62% | 3.637 | estimate |
| Belady | 13541 | 4.00 to 4.07 | 61% to 62% | 3.634 | estimate |
