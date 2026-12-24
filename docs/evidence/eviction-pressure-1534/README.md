# Eviction pressure, step 0 of #1534: results

Does SLM-OS have a memory-pressure scenario in which the choice of eviction policy
matters for real inference? **Yes: several models sharing a weight pool.** How much it
matters depends on the pool and on what a fault costs:

- **Pool a little under the largest model:** it matters already at the 1.2 to 1.7 ms of
  the RAM copy measured here. The policies run on the boards differ by about 3 times in
  faults, and an optimal policy would save 54 to 71 % of the best of those runs. Most of
  that is within reach of the shipped `arc`, which no board ran: against it, or
  `first_candidate` where that is better, an optimal policy would save 11 to 17 % of the
  run on each of the ten recorded traces (estimate).
- **Any one model fits:** at that RAM-copy cost nothing beats LRU by enough to matter
  (at most 3.8 % of the run on any trace). This is about time, not fault counts: on the
  Jetson LRU makes 1.1 to 3 times the faults of an optimal policy. A slower fill hardly
  leaves room for a new policy either: from the Pi's SD card an optimal one would save
  9.8 % against LRU, but about 5 % against the best shipped policy (4.5 to 5.8 % by trace,
  estimate).

**Corrected 2026-12-24:** the first version used wrong figures for `arc`. Three
conclusions changed: [Correction](#correction-2026-12-24-the-arc-figures).

Measured 2026-12-24 (UTC) on pi-5-2 and jetson-nano-1: n=5 cold boots each, no failed
boot. Every Jetson figure was taken with `clocks fixed`, checked before and after each
arm. The Pi 5 has no such command; its prompts run at 2.4 GHz.

Method: [METHOD.md](METHOD.md), written before the counted runs; its later changes, with
reasons: [LOG.md](LOG.md). Files: [MANIFEST.md](MANIFEST.md).

## The scenario

Three models are loaded and take turns on the CPU path, 12 requests in a fixed random
order. Their weights are read through one 2 MB block pool (`slm pager`).

| | Pool | |
|---|---|---|
| **switch** | Jetson 1024 MB, Pi 128 MB | any one model fits, all three do not |
| **over** | Jetson 896 MB, Pi 96 MB | a little under the largest model |

Jetson: Qwen2.5-1.5B, Llama-3.2-1B, SmolLM2-135M, 6 threads. Pi: SmolLM2-135M three
times as separate models, 1 thread (this board holds no larger model that fits, and with
one thread the speed doesn't depend on its supply's throttling at 3 or more threads).

## Results

Whole-request speed is generated tokens over the full request time, so it includes the
blocks read back before the first token. It is the fair comparison: after a change of
model, all reloading happens before decode starts. "Change" is against `resident` (no
pager). J/token is wall energy, prompt processing included. Mean of 5 boots; spreads and
tests are in [results/pi-5-2.md](results/pi-5-2.md) and
[results/jetson-nano-1.md](results/jetson-nano-1.md).

### pi-5-2

| Arm | Faults/s | Evictions/s | Faults per forward pass | Request tok/s | Change | Decode tok/s | J/token |
|---|---|---|---|---|---|---|---|
| resident | - | - | - | 21.73 | | 50.11 | 0.302 |
| fit, lru (no eviction) | 2.5 | 0 | 0.2 | 21.52 | −0.9 %, not shown | 50.07 | 0.306, not shown |
| **switch**, lru | 22.0 | 21.0 | 0.5 | 20.72 | **−4.6 %** | 49.99 | 0.316 |
| switch, lfu | 504 | 504 | 92 | 2.59 | −88 % | 5.45 | 2.108 |
| switch, first_candidate | 504 | 503 | 93 | 2.57 | −88 % | 5.40 | 2.126 |
| **over**, lru | 438 | 437 | 45 | 4.62 | **−79 %** | 10.34 | 1.230 |
| over, lfu | 514 | 513 | 112 | 2.17 | −90 % | 4.56 | 2.518 |
| over, first_candidate | 519 | 519 | 122 | 2.00 | −91 % | 4.19 | 2.718 |
| switch, lru, from the SD card | 1.4 | 1.1 | 0.5 | 1.25 | −94 % | 49.84 | 3.612 |

### jetson-nano-1 (`clocks fixed`)

| Arm | Faults/s | Evictions/s | Faults per forward pass | Request tok/s | Change | Decode tok/s | J/token |
|---|---|---|---|---|---|---|---|
| resident | - | - | - | 6.56 | | 18.89 | 2.636 |
| fit, lru, Qwen only | 5.5 | 0 | 0.9 | 4.32 | −18.4 % (of 5.30) | 12.90 | 3.832 |
| fit, lru, Llama + SmolLM2 (n=3) | 6.8 | 0 | - | 11.98 | −16.7 % (of 14.37) | 30.88 | 1.391 |
| **switch**, lru | 22.0 | 17.2 | 1.9 | 5.23 | **−20.3 %** | 15.65 | 3.145 |
| switch, lfu | 446 | 442 | 70 | 2.40 | −63 % | 6.56 | 5.880 |
| switch, first_candidate | 460 | 455 | 74 | 2.32 | −65 % | 6.30 | 6.049 |
| over, lru | 694 | 693 | 341 | 0.76 | −88 % | 2.25 | 17.180 |
| over, lfu | 683 | 681 | 307 | 0.83 | −87 % | 2.42 | 15.798 |
| **over**, first_candidate | 529 | 526 | 106 | 1.87 | **−71.5 %** | 5.05 | 7.319 |

Bold: the best policy run at each pool size; `arc` was not run. Faults per forward pass are
those of the first run of the 12 requests, which starts with an empty pool (675 passes on the Pi, 739 on
the Jetson, prompt tokens included). Later runs of `switch-lru` start warm: 353 instead of
355 faults on the Pi, 927 instead of 1412 on the Jetson. The J/token of the two Jetson
`fit` rows is for their own requests only (longer or shorter answers from other models), so
it does not compare with `resident` or with each other.

- **On the Jetson most of the `switch`, lru slowdown is the pager, not eviction.** With
  everything resident the pager alone costs 17 to 18 %, because a matrix is multiplied in
  one piece per 2 MB block. On the Pi with one thread that cost is not shown.
- **A fault costs 1.733 ms on the Pi and 1.233 ms on the Jetson,** all work included:
  the slope of request time on faults (r² 0.9999 and 1.0000). From the SD card it is
  671 ms.
- **Of the policies run, the best changes with the pool size and the board.** LRU is best
  in `switch` on both and in `over` on the Pi; evicting the lowest slot, which acts like
  evict-newest in a loop, is best in `over` on the Jetson. In offline replay the shipped
  `arc` beats both in `over` on nine of the ten traces.

## The pass criteria

1. **Same text in every arm:** yes, all requests of all boots.
2. **Fault counts equal an offline replay:** yes, 35 of 35 arms on the Pi and 30 of 30 on
   the Jetson ([Pi](results/replay-pi-5-2.txt), [Jetson](results/replay-jetson-nano-1.txt)).
3. **Meaningful rate, at least 1 eviction per second and per token:** yes in every RAM
   arm. `switch-lru-sd` misses it at 1.1/s and 0.9 per token, because each fault takes
   0.67 s.
4. **Eviction can matter, over 5 % of the run between the best simple policy and
   Belady:**

| | Best policy run | Its faults | Belady | To gain (measured, seed 1) | Best shipped simple policy | Its faults | To gain (estimate, seed 1) | All five seeds (modelled) |
|---|---|---|---|---|---|---|---|---|
| Pi switch | lru | 355 | 318 | 0.4 % | arc | 335 | **0.2 %: no** | 0.1 % |
| Jetson switch | lru | 1412 | 1283 | 0.3 % | lru, arc | 1412 | **0.3 %: no** | 0.0 to 0.3 % |
| Pi over | lru | 30430 | 2426 | 70.7 % | arc | 5105 | **18.7 %: yes** | 15 to 17 % |
| Jetson over | first_candidate | 78313 | 13541 | 54.1 % | arc | 23660 | **15.5 %: yes** | 11 to 16 % |
| Pi switch, from SD | lru | 355 | 318 | 9.8 %, at 1.25 tok/s | arc | 335 | **4.8 %: just under** | 4.5 to 5.8 % |

The estimate takes the measured run, replaces its faults by `arc`'s at the same cost per
fault, and compares with Belady. No board ran `arc`. The faults of each recorded trace in
`switch`, and the cost per fault from which an optimal policy would save 5 % of the run
against the best shipped simple policy:

| Trace | Jetson: lru | arc | Belady | 5 % from | Pi: lru | arc | Belady | 5 % from |
|---|---|---|---|---|---|---|---|---|
| seed 1 | 1412 | 1412 | 1283 | 48 ms | 355 | 335 | 318 | 4.3 s |
| seed 2 | 979 | 578 | 574 | never | 204 | 206 | 191 | 358 ms |
| seed 3 | 1392 | 963 | 957 | never | 255 | 257 | 242 | 4.2 s |
| seed 4 | 1890 | 1487 | 1356 | 56 ms | 254 | 245 | 229 | 274 ms |
| seed 5 | 1958 | 672 | 647 | never | 204 | 206 | 191 | 388 ms |

"Never": Belady avoids under 5 % of the faults, so no fill is slow enough. Measured or
estimated costs to compare: Jetson RAM 1.2 ms, NVMe about 1.4 ms (estimate); Pi RAM 1.7 ms,
SD 671 ms. Modelled shares and break-even costs use the length of the traced run, which is
longer than an untraced one, so the shares are too low and the break-even costs too high.
For seed 1 the untraced run gives 44 instead of 48 ms on the Jetson and 3.0 instead of
4.3 s on the Pi. In the smaller pool the break-even costs are at most 0.5 ms on every trace
([Jetson](results/seeds-jetson-nano-1.md), [Pi](results/seeds-pi-5-2.md)).

## What this says about learned eviction

- **There is some room beyond the shipped policies, in `over` only.** On the Pi a
  hand-written rule takes most of it. `model_aware` evicts idle models' blocks first, then
  the running model's most recently used block except the last two. It is an offline
  yardstick, not in SLM-OS. In `over` it takes 88 to 90 % of the gain beyond `arc` on the
  Pi.
- **On the Jetson `model_aware` is little better than `arc`.** It takes 7 to 29 % of the
  gain on four of five traces. On seed 2 it faults more than `first_candidate` (36331
  against 27415; Belady 18100) and than `arc` (31895). That trace is nearly one model alone
  in a pool too small for it: 98 % of its accesses are Qwen's. The rule and its "two" were
  chosen on seed 1.
- **So a learned policy has to beat the shipped `arc` and the best such rule, not only LRU
  and LFU.** It needs to know which model a block belongs to and which model is running. The
  present policies and the learned policies' inputs have neither.
- **`over` is a bad place to be even with perfect eviction.** At Belady's count the run
  still pays for 2426 (Pi) or 13541 (Jetson) faults, and any memory saved comes at that
  price.

## Correction, 2026-12-24: the `arc` figures

**What was wrong.** The `arc` column of the seed tables, and with it "best simple policy",
used `refsim.py`'s ARC, which is the algorithm as published. The `arc` that SLM-OS ships
behaves differently: it sees only faults and keys its lists on pool slots, not on blocks
([#1528](https://github.com/SLM-OS/SLM-Operating-System/issues/1528)). In the smaller pool
it is far better here.

**How it was found.** For #1534's training gate the ten traces were replayed through the
shipped policy code, with the runtime host test `eviction_review_eval`. Its `lru`, `lfu`
and `first_candidate` counts equal step 0's on every trace; its `arc` counts do not. The
new counts are in [results/shipped-policies.csv](results/shipped-policies.csv).

**Faults of `arc`, old (published ARC) and new (shipped):**

| Trace | Pi switch, old | new | Pi over, old | new | Jetson switch, old | new | Jetson over, old | new |
|---|---|---|---|---|---|---|---|---|
| seed 1 | 357 | 335 | 30332 | 5105 | 1714 | 1412 | 251439 | 23660 |
| seed 2 | 206 | 206 | 28678 | 4979 | 993 | 578 | 359092 | 31895 |
| seed 3 | 257 | 257 | 30113 | 5073 | 1788 | 963 | 110214 | 10922 |
| seed 4 | 256 | 245 | 28132 | 4735 | 2209 | 1487 | 261724 | 24671 |
| seed 5 | 206 | 206 | 29392 | 4746 | 2153 | 672 | 189399 | 17989 |

**Figures that follow from it:**

| | Old | New |
|---|---|---|
| Optimal policy would save, `over`, by trace | Pi 65 to 66 %, Jetson 11 to 74 % | Pi 15 to 17 %, Jetson 11 to 16 % |
| The same, `over`, seed 1 | Pi 70.7 %, Jetson 54.1 % (still right against the best policy *run*) | Pi 18.7 %, Jetson 15.5 % (estimate) |
| The same, `switch`, by trace | Pi 0.1 to 0.3 %, Jetson 0.3 to 3.8 % | Pi 0.1 %, Jetson 0.0 to 0.3 % |
| The same, `switch` from SD, seed 1 | 9.8 % (still right against LRU) | 4.8 % (estimate) |
| Lowest fill cost for 5 %, `switch` | Jetson 1.7 ms, Pi 56 ms | Jetson 48 ms, Pi 274 ms |
| `model_aware`'s share of the gain, `over` | Pi 99 %, Jetson 71 to 97 % on four of five | Pi 88 to 90 %, Jetson 7 to 29 % on four of five |

**Conclusions that change:**

1. **The room for a better policy is much smaller** when the pool is under the largest
   model: 11 to 17 % of the run, not 11 to 74 %. It is still over the 5 % criterion on
   every trace.
2. **"A slower fill makes policy matter when any one model fits" no longer holds clearly.**
   From the Pi's SD card the gain is about 5 % instead of 9.8 %. The statement that one
   Jetson trace gets there near the cost of NVMe is withdrawn; it holds only against LRU.
3. **`model_aware` is not the bar on the Jetson.** There it is little better than the
   shipped `arc`, so "a hand-written rule takes most of the gain" now holds for this rule
   on the Pi only.

**What does not change:** every measured figure (speed, energy, faults per second, cost of
a fault), the 65 board arms that equal the replay, Belady's counts, and the main answer:
policy matters when several models share a pool a little under the largest one, and with a
RAM copy it does not when any one model fits.

## Limits

- **`arc` was replayed, not run on a board.** The replay goes through the shipped policy
  code, but its speed and decision cost in the pager are not measured.
- **The fill is a copy from RAM.** The loaded model stays in memory, so nothing is saved.
  The Jetson has no block driver at runtime (ADR 0002). From NVMe a block would take about
  1.4 ms to read (*estimate*: UEFI read 1.04 GiB in 780 ms), so about the cost of the
  copy.
- **CPU path only.** The GPU program maps whole models and can't take a fault, and Jetson
  prompts normally use the GPU. There, block eviction doesn't apply.
- **Under ADR 0019 the kernel would see less.** It maps a model into the process, so a
  missing block is an MMU fault and a hit is invisible. This pager tells LRU and LFU about
  every use of a block. LRU's and LFU's figures here are therefore a best case, and so are
  `arc`'s and `model_aware`'s, which order blocks by their last use. `first_candidate`
  and "which model is running" need no hit information.
- **The requests are synthetic:** a random order of models, short prompts, no think time.
  Two of the five Jetson traces (seeds 2 and 5) happen to contain no request for Llama, so
  only two models take turns in them.
- **The Pi's three tenants are one model three times.**
- `over-lru-sd` ran once, in a trial boot, and is not counted: one 4-token request took
  1076 s for 1582 faults.
- Boots 1 and 2 have no `fit2-lru` arm and no counters per request (LOG.md, 9).

## Image

The counted boots ran `9b8524955`. Two changes to the image followed from the critic's
first round (the trace names the model when it is started in the middle of a pass; the
KV rollback after a failed step only runs with the pager on) and `main` was merged in. The
final image, `72619dbd3`, was booted once on each board: same text, same fault counts
(`final-image/`).
