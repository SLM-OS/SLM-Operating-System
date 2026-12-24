# Eviction pressure, step 0 of #1534: results

Does SLM-OS have a memory-pressure scenario in which the choice of eviction policy
matters for real inference? **Yes: several models sharing a weight pool.** How much it
matters depends on the pool and on what a fault costs:

- **Pool a little under the largest model:** it matters already at the 1.2 to 1.7 ms of
  the RAM copy measured here. An optimal policy would save 54 to 71 % of the measured runs
  (11 to 74 % over all ten recorded traces).
- **Any one model fits:** at that RAM-copy cost nothing beats LRU by enough to matter
  (at most 3.8 % of the run on any trace). This is about time, not fault counts: on the
  Jetson LRU makes 1.1 to 3 times the faults of an optimal policy. With a slower fill it
  can matter: it does when the Pi reads its SD card (9.8 %), and one Jetson trace gets
  there at 1.7 ms per fault, little above the 1.4 ms estimated for NVMe.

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

Bold: the best simple policy of each pool size. Faults per forward pass are those of the
first run of the 12 requests, which starts with an empty pool (675 passes on the Pi, 739 on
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
- **The best simple policy changes with the pool size and the board.** LRU is best in
  `switch` on both and in `over` on the Pi; evicting the lowest slot, which acts like
  evict-newest in a loop, is best in `over` on the Jetson.

## The pass criteria

1. **Same text in every arm:** yes, all requests of all boots.
2. **Fault counts equal an offline replay:** yes, 35 of 35 arms on the Pi and 30 of 30 on
   the Jetson ([Pi](results/replay-pi-5-2.txt), [Jetson](results/replay-jetson-nano-1.txt)).
3. **Meaningful rate, at least 1 eviction per second and per token:** yes in every RAM
   arm. `switch-lru-sd` misses it at 1.1/s and 0.9 per token, because each fault takes
   0.67 s.
4. **Eviction can matter, over 5 % of the run between the best simple policy and
   Belady:**

| | Best simple | Its faults | Belady | To gain (measured, seed 1) | All five seeds (modelled) |
|---|---|---|---|---|---|
| Pi switch | lru | 355 | 318 | **0.4 %: no** | 0.1 to 0.3 % |
| Jetson switch | lru | 1412 | 1283 | **0.3 %: no** | 0.3 to 3.8 % |
| Pi over | lru | 30430 | 2426 | **70.7 %: yes** | 65 to 66 % |
| Jetson over | first_candidate | 78313 | 13541 | **54.1 %: yes** | 11 to 74 % |
| Pi switch, from SD | lru | 355 | 318 | **9.8 %: yes**, at 1.25 tok/s | - |

The two "no" rows hold for a fill from RAM. The faults of each recorded trace in `switch`,
and the cost per fault from which an optimal policy would save 5 % of the run:

| Trace | Jetson: lru | Belady | 5 % from | Pi: lru | Belady | 5 % from |
|---|---|---|---|---|---|---|
| seed 1 | 1412 | 1283 | 48 ms | 355 | 318 | 56 ms |
| seed 2 | 979 | 574 | 9.6 ms | 204 | 191 | 358 ms |
| seed 3 | 1392 | 957 | 5.1 ms | 255 | 242 | 4.2 s |
| seed 4 | 1890 | 1356 | 7.2 ms | 254 | 229 | 84 ms |
| seed 5 | 1958 | 647 | **1.7 ms** | 204 | 191 | 388 ms |

Measured or estimated costs to compare: Jetson RAM 1.2 ms, NVMe about 1.4 ms (estimate);
Pi RAM 1.7 ms, SD 671 ms. Modelled shares and break-even costs use the length of the
traced run, which is longer than an untraced one, so the shares are too low and the
break-even costs too high. For seed 1 the untraced run gives 44 instead of 48 ms on the
Jetson and 39 instead of 56 ms on the Pi. In the smaller pool the break-even costs are under
0.5 ms on every trace
([Jetson](results/seeds-jetson-nano-1.md), [Pi](results/seeds-pi-5-2.md)).

## What this says about learned eviction

- **There is room, but a hand-written rule takes most of it.** `model_aware` evicts idle
  models' blocks first, then the running model's most recently used block except the last
  two. It is an offline yardstick, not in SLM-OS. In `over` it takes 99 % of the gain on
  the Pi in all five seeds, and 71 to 97 % on the Jetson in four of five. In `switch` on
  the Jetson it takes 60 to 100 %, so it is the bar there too if a slower fill makes that
  pool matter.
- **It is not always better.** On Jetson seed 2 it faults more than `first_candidate`
  (36331 against 27415; Belady 18100). That trace is nearly one model alone in a pool too
  small for it: 98 % of its accesses are Qwen's. The rule and its "two" were chosen on
  seed 1.
- **So a learned policy has to beat such a rule, not only LRU, LFU and ARC.** It needs to
  know which model a block belongs to and which model is running. The present policies
  and the learned policies' inputs have neither.
- **`over` is a bad place to be even with perfect eviction.** At Belady's count the run
  still pays for 2426 (Pi) or 13541 (Jetson) faults, and any memory saved comes at that
  price.

## Limits

- **The fill is a copy from RAM.** The loaded model stays in memory, so nothing is saved.
  The Jetson has no block driver at runtime (ADR 0002). From NVMe a block would take about
  1.4 ms to read (*estimate*: UEFI read 1.04 GiB in 780 ms), so about the cost of the
  copy.
- **CPU path only.** The GPU program maps whole models and can't take a fault, and Jetson
  prompts normally use the GPU. There, block eviction doesn't apply.
- **Under ADR 0019 the kernel would see less.** It maps a model into the process, so a
  missing block is an MMU fault and a hit is invisible. This pager tells LRU and LFU about
  every use of a block. LRU's and LFU's figures here are therefore a best case, and so are
  `model_aware`'s, which orders blocks by their last use. `first_candidate` and "which
  model is running" need no hit information.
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
