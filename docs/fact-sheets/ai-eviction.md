# AI Page Eviction — Fact Sheet

Pluggable page-eviction policies for the model-memory pools: classical
policies, two learned predictors and the CACHEUS ensemble. Reference:
[`eviction.md`](../eviction.md).

## Result in one paragraph

As shipped, the learned policies do not beat simple eviction. On the
caching literature's workloads they fault more than the best simple
policy at all 15 points; on fresh instances of their own training
scenarios they win four of eight, none of them held out from their
training or tuning. The e2e traces are the training traces (seed 42,
deterministic generators; for the MLP, five of the eight are); on new instances the MLP is within 0.0005 of
first_candidate's fault rate on five of eight scenarios, and the learned
policies beat the best simple policy on four, by up to about 7 points. The
MLP behaves as "evict the most recently loaded block", which is also
what `first_candidate` does under the first-fit allocator. Figures:
[`results.md`](../results.md#eviction-quality); review:
[`eviction-review-1`](../archive/structural/eviction-review-1.md).

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Framework (trait, registry, classical policies) | ✅ default build | Same | Same | Same |
| Classical policies | `lru` (default), `lfu`, `arc` (not ARC as published, #1528), `slm`, `first_candidate` | Same | Same | Same |
| Learned policies | `xgboost` (16 trees), `mlp` (int8, 4,417 parameters), only with `EVICTION_MODELS=ON`; a default build scores 0.5 for every candidate | Same | Same | Same |
| Ensemble | `cacheus` (XGBoost + MLP experts, online weights); `cacheus_all5` adds LRU, LFU, SLM | Same | Same | Same |
| Feature vector | 27 features; 8 of them (19-26) fixed at 0 in the kernel (`runtime/src/mm/eviction/features.rs:416-423`), though the models were trained with them populated | Same | Same | Same |
| Pools | Weight and workspace, each with its own policy (`eviction policy weight <name>`, `eviction policy workspace <name>`) | Same | Same | Same |
| Policy switch | `eviction policy <name>` at run time; compiled-in default from `EVICTION_DEFAULT_POLICY` | Same | Same | Same |
| Runtime models | XGBoost, MLP and CACHEUS-config blobs staged and activated at run time (`eviction model ...`), boot autoload | Same | Same | Same |
| Online adaptation | CACHEUS expert weights only; no retraining on the target ([status](../eviction-online-retraining.md)) | Same | Same | Same |
| GPU scoring | — | — | `mlp` and CACHEUS's MLP expert on GA10B with `gpu use inference on` and `gpu use eviction on`; latency not measured on UEFI-direct (#1358) | — |
| Decision latency, 64 candidates, p50 | — | XGBoost 31.6 µs, MLP 31.7 µs, CACHEUS 65.0 µs, LRU 148 ns | XGBoost 18.1 µs, MLP 18.1 µs, CACHEUS 37.3 µs, LRU 96 ns | not measured |
| Benches | `bench eviction`, `bench eviction-e2e`, `bench eviction-decide`, `bench xgb-equiv-evict [--baked]` | Same | Same | Same |
| Observability | `eviction stats`, `eviction trajectory [N]`, `eviction features`; Lua `slm.eviction_*` | Same | Same | Same |
| Build gate | Framework on unless `DISABLE_EVICTION=ON`; trained models need `EVICTION_MODELS=ON` (default OFF everywhere) | Same | Same | Same |

Decision latency: `bench eviction-decide`, 2026-12-14, jetson-nano-1
and pi-5-2 ([evidence](../evidence/eviction-review-1/decide/)).

## Skipped / Blocked

- **Demand-paged weights** (#980). SLM-OS keeps a model's weights
  resident, so eviction is exercised by replaying traces
  (`bench eviction-e2e`), not by live inference.
- **Retraining the learned policies** (#1534): not needed by that issue's
  gate. In the pool just under the largest model, a simple schedule-aware
  rule closes at least 98 % of the gap between the best shipped policy and
  perfect eviction on all ten traces, in offline replay. It is not in the
  kernel yet, and no board has run it (#1857).
- **Pi 5 GPU or NPU scoring.** VideoCore is not used, and the Hailo-8L
  work is [shelved](../hailo.md).
- **Per-address-space eviction.** The model pools are kernel-global, so
  a per-process policy has nothing to act on.

## See also

- [`eviction.md`](../eviction.md): the reference.
- [`eviction-xgboost-graduation.md`](../eviction-xgboost-graduation.md):
  promoting an XGBoost model, and the promotion rule.
- [`eviction-online-retraining.md`](../eviction-online-retraining.md):
  status of the online-learning plan.

*Last updated: 25 December 2026*
