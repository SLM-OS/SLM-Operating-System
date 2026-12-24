# Schedule-aware rule, replayed offline (#1534 training gate)

Output of `tools/schedule_aware.py`, `tools/why_idle_first.py` and `tools/tight_pool.py`. No board was used.

`kernel-policies.csv`: weight faults of the shipped policy code on the same traces, from the runtime host test `mm::weight_cache::tests::eviction_review_eval` (features `slm,ai_eviction_models`, workspace pool 32, seed 1). `slm` ran without its active-model signal. `mlp` and `cacheus` were not finished on some roomy-pool Jetson traces.

## Pi 5

Read order per model, over all passes of all traces:

| Model slot | Traces | Passes | Reads per pass without the embedding row | Distinct orders | Distinct embedding blocks |
|---|---|---|---|---|---|
| 0 | 5 | 1360 | 272 | 1 | 14 |
| 1 | 5 | 1242 | 272 | 1 | 14 |
| 2 | 5 | 661 | 272 | 1 | 12 |

64 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes |
|---|---|---|---|---|---|---|---|---|---|---|---|
| pi-seed1 | 355 | 62222 | 62664 | 335 | 55517 cacheus | 331 | 331 | 318 | arc | 23.5% | 23.5% |
| pi-seed2 | 204 | 38048 | 38227 | 206 | 40354 mlp | 204 | 204 | 191 | lru | 0.0% | 0.0% |
| pi-seed3 | 255 | 53932 | 54108 | 257 | 47405 cacheus | 255 | 255 | 242 | lru | 0.0% | 0.0% |
| pi-seed4 | 254 | 77819 | 77970 | 245 | 54750 xgboost | 242 | 242 | 229 | arc | 18.8% | 18.8% |
| pi-seed5 | 204 | 35718 | 35954 | 206 | 34719 xgboost | 204 | 204 | 191 | lru | 0.0% | 0.0% |

48 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes |
|---|---|---|---|---|---|---|---|---|---|---|---|
| pi-seed1 | 30430 | 75647 | 82604 | 5105 | 63536 cacheus | 2732 | 2474 | 2426 | arc | 88.6% | 98.2% |
| pi-seed2 | 28744 | 46159 | 47575 | 4979 | 50352 mlp | 2461 | 2216 | 2171 | arc | 89.7% | 98.4% |
| pi-seed3 | 30189 | 62560 | 63091 | 5073 | 62095 cacheus | 2630 | 2361 | 2316 | arc | 88.6% | 98.4% |
| pi-seed4 | 28209 | 83052 | 85142 | 4735 | 65849 xgboost | 2467 | 2225 | 2178 | arc | 88.7% | 98.2% |
| pi-seed5 | 29458 | 47233 | 47978 | 4746 | 45578 cacheus | 2524 | 2253 | 2217 | arc | 87.9% | 98.6% |

## Jetson

Read order per model, over all passes of all traces:

| Model slot | Traces | Passes | Reads per pass without the embedding row | Distinct orders | Distinct embedding blocks |
|---|---|---|---|---|---|
| 0 | 5 | 2517 | 338 | 1 | 36 |
| 1 | 3 | 405 | 146 | 1 | 30 |
| 2 | 5 | 943 | 272 | 1 | 14 |

512 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes |
|---|---|---|---|---|---|---|---|---|---|---|---|
| jetson-seed1 | 1412 | 51386 | 54810 | 1412 | 44639 xgboost (1 of 3 run) | 1334 | 1334 | 1283 | arc | 60.5% | 60.5% |
| jetson-seed2 | 979 | 2740 | 3940 | 578 | 906 cacheus | 574 | 574 | 574 | arc | 100.0% | 100.0% |
| jetson-seed3 | 1392 | 103958 | 134640 | 963 | 132113 xgboost (1 of 3 run) | 962 | 962 | 957 | arc | 16.7% | 16.7% |
| jetson-seed4 | 1890 | 87863 | 93524 | 1487 | 163139 xgboost (1 of 3 run) | 1407 | 1407 | 1356 | arc | 61.1% | 61.1% |
| jetson-seed5 | 1958 | 150489 | 4332 | 672 | 1098 xgboost (2 of 3 run) | 665 | 665 | 647 | arc | 28.0% | 28.0% |

448 blocks, faults:

| Trace | lru | lfu | first_candidate | arc | best learned | idle first | schedule | Belady | best in the kernel | idle first closes | schedule closes |
|---|---|---|---|---|---|---|---|---|---|---|---|
| jetson-seed1 | 251745 | 226771 | 78313 | 23660 | 69020 xgboost | 22948 | 13598 | 13541 | arc | 7.0% | 99.4% |
| jetson-seed2 | 359323 | 285307 | 27415 | 31895 | 27888 mlp | 36331 | 18108 | 18100 | first_candidate | -95.7% | 99.9% |
| jetson-seed3 | 110310 | 155581 | 161716 | 10922 | 154939 cacheus | 9575 | 6336 | 6330 | arc | 29.3% | 99.9% |
| jetson-seed4 | 262031 | 255511 | 117009 | 24671 | 117115 mlp | 23871 | 14194 | 14135 | arc | 7.6% | 99.4% |
| jetson-seed5 | 189618 | 150489 | 30316 | 17989 | 27456 cacheus | 15894 | 10067 | 10060 | arc | 26.4% | 99.9% |

## Why idle-models-first loses on Jetson trace 2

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
| jetson-seed3 | idle first | 9575 | 919 | 1408 | 7183 | 65 | 3% | 0 |
| jetson-seed3 | schedule | 6336 | 919 | 80 | 5227 | 110 | 4% | 0 |
| jetson-seed4 | first_candidate | 117009 | 930 | 36766 | 79141 | 172 | 89% | 23 |
| jetson-seed4 | idle first | 23871 | 930 | 3622 | 19232 | 87 | 2% | 41 |
| jetson-seed4 | schedule | 14194 | 930 | 206 | 12835 | 223 | 4% | 22 |
| jetson-seed5 | first_candidate | 30316 | 541 | 403 | 29242 | 130 | 11% | 73 |
| jetson-seed5 | idle first | 15894 | 541 | 2514 | 12648 | 191 | 1% | 38 |
| jetson-seed5 | schedule | 10067 | 541 | 154 | 9092 | 280 | 2% | 22 |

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
| shipped arc | 5105 | 12.80 to 13.18 | 59% to 61% | 0.508 | estimate |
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
| shipped arc | 23660 | 3.39 to 3.44 | 52% to 52% | 4.210 | estimate |
| idle first | 22948 | 3.42 to 3.48 | 52% to 53% | 4.170 | estimate |
| schedule-aware | 13598 | 4.00 to 4.07 | 61% to 62% | 3.637 | estimate |
| Belady | 13541 | 4.00 to 4.07 | 61% to 62% | 3.634 | estimate |
