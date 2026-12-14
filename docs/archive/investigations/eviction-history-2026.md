# Eviction: history moved out of `docs/eviction.md` (2026-04 to 2026-11)

Moved here on 2026-12-14 by docs refresh D2 batch 6. Nothing below is a
current result. Read it as a dated record:

- **The latency tables (2026-05-17)** timed the 200-tree XGBoost model,
  replaced by the 16-tree model in May 2026 (#961, #989). The Jetson rows were
  taken on the former kexec boot. The current per-decision figures are in
  [`docs/results.md`](../../results.md#eviction-quality) (eviction-review-1,
  `bench eviction-decide`).
- **The GPU dispatch measurements (2026-10-29 to 2026-11-02)** were taken on
  the former Jetson kexec boot, with Linux-side producers, both removed in
  ADR 0018 (#1252). GPU eviction on the UEFI-direct cold channel has not been
  measured (#1358).
- **The quality claims** ("the learned policies win the in-distribution
  sweeps") were scores on the training traces themselves; see
  [`eviction-review-1`](../structural/eviction-review-1.md) §2.2.

---

## Latency benchmarks (M9), 2026-05-17, 200-tree XGBoost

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

## GPU dispatch on the former kexec boot (2026-10-29 to 2026-11-02)

The GPU-served `cacheus` run, as first recorded in the GPU dispatch section:

  On jetson-nano-2 (2026-11-02, `EVICTION_MODELS=ON`, all three helpers
  preserved, the batched eviction producer), `bench eviction-e2e
  --policy cacheus` made one GPU attempt per decision (11 323 of 11 323)
  and 267 were GPU-served at 250 µs on average (216–292 µs, 64 rows),
  the same cost as `mlp`; the rest hit the 50 ms rate limit. With
  `gpu use eviction off` the same replay made 0 attempts over 10 722
  decisions. (That run needed a current producer build: the one in
  `/root/gpu-mnist` predates batching, #1063.)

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

## End-to-end replay result of 2026-05-22 (training traces)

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
(Later: on 2026-12-14 `--all --counts` completed on pi-5-2 on 3 of 3
boots, eviction-review-1 §3; #1074 was seen on pi-5-1.)

---

*Moved: 14 December 2026*
