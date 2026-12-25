# Graduating an XGBoost Eviction Model

Tracking ticket: [#952](https://github.com/SLM-OS/SLM-Operating-System/issues/952).

This document is the procedure for promoting a candidate XGBoost
page-eviction model from the runtime **blob path** (loaded at run time,
for experiments) to the **baked path** (compiled into the kernel image,
the model that ships with `EVICTION_MODELS=ON`). The procedure exists so
that a first-time graduation does not need the source code to work out
the steps.

Graduation is a different question from making XGBoost the default
eviction policy ([#953](https://github.com/SLM-OS/SLM-Operating-System/issues/953)):
a baked model is still opt-in until the default changes. Both are
gated by the promotion rule below.

## Two paths, one trained model

`XGBoostPolicy` (`runtime/src/mm/eviction/xgboost.rs`) has two
prediction sources for one trained model:

| Path | Storage | Loaded when | Use case |
|------|---------|-------------|----------|
| **Baked** | `runtime/src/mm/eviction/generated/xgb_policy_generated.rs` | Compile time, with `EVICTION_MODELS=ON` | Ship configuration; no card files needed |
| **Blob** | SEMB outer + XGB1 payload (`evict.smb`), `eviction model load xgboost <path>` then `eviction model activate xgboost` | Run time, by shell verb or boot-time autoload | Experiments; a different model without rebuilding the kernel |

`XGBoostPolicy::score_row` uses an active blob first and falls back to
the baked function when none is active. A kernel with both a baked
model and an active blob therefore uses the blob, and logs a warning
when it is activated (#983); `eviction model clear xgboost` returns to
the baked model. Both sources take the same `[f32; 27]` feature vector
and return the same `sigmoid(margin)`.

## When to graduate

**The promotion rule** (from
[#1534](https://github.com/SLM-OS/SLM-Operating-System/issues/1534)):
a learned policy ships only if

1. it beats the **best simple policy** (the lowest-fault of the
   classical and research baselines at each point, not LRU alone) on
   **held-out and out-of-distribution traces**, with 95 % intervals of
   the fault-rate difference excluding zero, from at least 10 seeds of
   independent instances and with a Bonferroni or similar correction; and
2. the fault reduction **pays for its decision cost**, measured on both
   boards with `bench eviction-decide` and compared with the measured
   cost of a fault (break-even as in
   [`results.md`](results.md#eviction-quality)).

A comparison with LRU on the eight `bench eviction-e2e` traces does not
qualify: seven of those traces are the training traces themselves
([eviction-review-1](archive/structural/eviction-review-1.md) §2.2). The
held-out and out-of-distribution sets must be fixed before training and
never used for tuning, including the choice of tree count; the shipped
16-tree model's tree count was chosen on every scenario, so none of
page-sim's scenarios is held out for it. The evaluation harness is the
review's (`runtime/src/mm/eviction/research.rs`,
`docs/evidence/eviction-review-1/`).

The shipped 16-tree model does not meet the rule: it faults more than
the best simple policy on all 15 out-of-distribution points of the
review. A candidate must also:

- pass [`bench xgb-equiv-evict`](benchmarks.md#eviction-equivalence-verification-bench-xgb-equiv-evict)
  on hardware (the blob's predictions match the trained Python model
  within tolerance); and
- be intended as the model a fresh card boots with, with no `evict.smb`
  staged. The blob path is the place for ongoing experiments;
  graduation is a commitment to ship the model.

## Procedure

### Step 1: Re-train, if anything changed

If the training data, feature definitions or hyper-parameters changed
since the candidate blob was exported, re-train and regenerate
everything. The blob that was evaluated must come from the same
`xgb_model.json` checkpoint that is being graduated.

```bash
cd ~/projects/slm-os-page-sim
python scripts/train_xgb.py --output data/models/xgb_model.json
```

(The canonical training flow is in `slm-os-page-sim`'s own
documentation; `scripts/train_all.py` trains XGBoost and the MLP on the
split in `src/training/dataset.py`.)

### Step 2: Verify the blob path once more

Before graduating, check on hardware that the trained model still
matches the blob's predictions:

```bash
# Re-export the blob + verification corpus from the trained model.
python ~/projects/slm-os-page-eviction/scripts/export_to_slmos.py \
    --xgb-model ~/projects/slm-os-page-sim/data/models/xgb_model.json \
    --smb-output-dir /tmp/evict-fixtures \
    --smb-corpus-size 1000
```

Stage the files on the board: on the Pi 5 through labctl's SD card
tools; on the Jetson, which boots UEFI-direct, through SD Linux and the
NVMe ESP (`scripts/jetson-uefi-deploy.sh`,
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)). The
shell-side recipe is in
[`benchmarks.md`](benchmarks.md#eviction-equivalence-verification-bench-xgb-equiv-evict).

If this fails, stop: a blob that does not match its source model has a
real bug, and graduating it would bake that bug into the kernel image.

### Step 3: Regenerate the baked Rust file

The page-sim exporter writes the `xgb_policy_generated.rs` if-else
chain alongside the blob:

```bash
cd ~/projects/slm-os-page-sim
python scripts/export_to_slmos.py
# Default output: data/export/xgb_policy_generated.rs
```

### Step 4: Import into SLM-OS

`scripts/import_eviction_weights.sh` copies the file from
`~/projects/slm-os-page-sim/data/export/` into
`runtime/src/mm/eviction/generated/`, rewriting the `use` path and the
`(expr).exp()` → `libm::expf(expr)` substitution:

```bash
cd ~/projects/CS-496-Capstone-SLM-Operating-System
./scripts/import_eviction_weights.sh
```

The build then checks the generated `GENERATED_FEATURE_NAMES` against
the runtime's `FEATURE_NAMES` (see
[Feature schema invariants](#feature-schema-invariants)).

### Step 5: Build, then verify the baked path on the device

```bash
make kernel-test PLATFORM=RASPI5 AI_SCHED=ON EVICTION_MODELS=ON
# Deploy with the /deploy-and-test skill (labctl on the Pi 5).
```

At the shell, run the baked-path equivalence verb:

```
bench xgb-equiv-evict --baked /slmstore/test_vectors_xgb_evict.bin \
                              /slmstore/expected_evict.bin
```

`--baked` routes the comparison through `generated::xgb_predict()` (the
just-imported function) instead of the runtime blob. **This is the
step that matters most**: it checks that the ARM64 / x86-64 compiler's
f32 code preserves the predictions, not only that the Python-to-Python
round trip matches (see
[Gotcha 4](#gotcha-4-the-baked-path-needs-its-own-on-device-equivalence-check)).

If it reports N/N matches within tolerance, the model is graduated.

### Step 6: Re-run the evaluation and the cost check

Run the review's evaluation on the new baked model (held-out and
out-of-distribution sets, best simple policy, intervals) and
`bench eviction-decide` on the Pi 5 and the Jetson, and record both in
the pull request. A model that fails the promotion rule above is not
merged as the baked default.

### Step 7: Commit

```bash
git add runtime/src/mm/eviction/generated/xgb_policy_generated.rs
git commit -m "eviction: graduate XGBoost model trained on <dataset> (vN)"
```

The pull request carries the bench output, the evaluation and the
decision-cost figures. The second-line provenance comment that
`import_eviction_weights.sh` writes into the generated file records the
import time; the commit message records the training dataset and
version. Together they answer "which model is in this kernel?" from
`git log`.

## Worked example: the #989 retrain (2026-05-26)

The model shipped today was graduated this way: the 200-tree model was
cut to its first 16 trees (#961, commit `77ae4a68`) and then retrained
on the 8-scenario dataset that added `multimodel_skew` (#989, commit
`2b0b5124`). The baked predictor matched the trainer on 1000/1000
corpus vectors at about 270 ns per prediction on pi-5-2. That graduation
predates the promotion rule: it was judged on simulator scores over all
eight scenarios, which the review later found to be in-distribution
results for a model whose tree count was chosen on them.

## Gotchas

These surface as quiet failures rather than errors.

### Gotcha 1: Feature ordering drift

The generated if-else chain indexes features by position, with the
name only in a comment:

```rust
if features[13] /* predicted_reuse_dist */ < 0.00700000022_f32 { ... }
```

If `slm-os-page-sim`'s `FeatureConfig` reorders or inserts a feature
without the same change to SLM-OS's `FEATURE_NAMES` and
`extract_features`, every node would read the wrong input. The build
catches this: the exporter emits `GENERATED_FEATURE_NAMES`, and
`runtime/src/mm/eviction/generated/mod.rs` compares it with
`FEATURE_NAMES` at compile time and stops on a difference in count,
name or order (#952). A graduation that changes the feature schema
therefore fails to build until both sides agree.

A related gap the guard cannot see: a feature that is present but fed a
constant. Slots 19-26 are fixed at 0 in the kernel
(`runtime/src/mm/eviction/features.rs:416-423`) while page-sim training
computes them, so a model trained on them sees different inputs in the
kernel.

### Gotcha 2: The floating-point compile boundary is implicit

`xgb_policy_generated.rs` is full of `f32` literals
(`0.199489996_f32`). Eviction code is not built with
`-mgeneral-regs-only` (that applies to kernel C code, not the Rust
runtime), but nothing pins the boundary. If a change moved eviction into
a no-FP build path (for example, to make it reachable from an IRQ
handler), the generated file would stop compiling at the next
graduation, not when the flag changed. Any change to the build path of
eviction code should be followed by an `EVICTION_MODELS=ON` build. The
option is `ENABLE_EVICTION_MODELS` in `CMakeLists.txt`; it adds
`CONFIG_AI_EVICTION_MODELS=1` and no compiler-flag change.

### Gotcha 3: Tests that assert model outputs change with the model

Tests in `kernel/tests/test_eviction.c`, `rust_eviction_run_tests`
(`runtime/src/lib.rs`) and the `#[cfg(test)]` modules of
`runtime/src/mm/eviction/` may assert specific scores for specific
inputs. A new baked model gives new scores. If a test fails after
Step 4, the assertion decides what to do: a "this model predicts X for
input Y" check is regenerated from the new model; a structural check
(finite output, within [0, 1], signs) should still pass, and its failure
is a real graduation problem.

### Gotcha 4: The baked path needs its own on-device equivalence check

`slm-os-page-eviction`'s `verify_predictions` cross-checks Python
predictions against the generated Rust code's logic, walked by a Python
interpreter: Python comparing Python. It does not check that the native
ARM64 / x86-64 code, with whatever rounding the compiler applied,
matches the source model on hardware. A toolchain upgrade, an
accidental `-ffast-math` or an LTO interaction would slip through it.
Step 5 (`bench xgb-equiv-evict --baked`) catches that class of bug. A
blob-path pass followed by a baked-path failure means the model
survived the Python export but not native compilation.

## Feature schema invariants

The SLM-OS-side definition of what the model sees:

| Element | Pinned by | Where |
|---------|-----------|-------|
| **Feature count** (27) | `BlockFeatures = [f32; 27]` | `runtime/src/mm/eviction/policy.rs:49` |
| **Feature names and order** | `FEATURE_NAMES`, and the order `extract_features()` fills the row | `runtime/src/mm/eviction/features.rs` |
| **Generated model's names** | `GENERATED_FEATURE_NAMES`, compared at compile time | `runtime/src/mm/eviction/generated/mod.rs` |
| **Feature normalisation** | `FeatureNormalizer` in the sibling repo | `slm-os-page-sim/src/features/normalizer.py` (mirrors what SLM-OS computes) |

`slm-os-page-sim`'s `FeatureConfig` must match these exactly. The
compile-time guard checks names and order; normalisation and the values
actually fed (see Gotcha 1) are not checked by any build step.

## Related

- [`eviction.md`](eviction.md): runtime layout, policies, build flags,
  the [Importing Trained Weights](eviction.md#importing-trained-weights)
  section, and the [status of the learned policies](eviction.md#status-of-the-learned-policies).
- [`results.md`](results.md#eviction-quality): the review's results and
  break-even.
- [`benchmarks.md` §Eviction equivalence verification](benchmarks.md#eviction-equivalence-verification-bench-xgb-equiv-evict):
  the equivalence verb used in Steps 2 and 5.
- [#932](https://github.com/SLM-OS/SLM-Operating-System/issues/932):
  the equivalence verb (closed by PR #959).
- [#920](https://github.com/SLM-OS/SLM-Operating-System/issues/920):
  the scheduler-side equivalence verb.
- [#448](https://github.com/SLM-OS/SLM-Operating-System/issues/448):
  the blob envelope (closed).
- [#953](https://github.com/SLM-OS/SLM-Operating-System/issues/953):
  making XGBoost the default eviction policy.
- [#961](https://github.com/SLM-OS/SLM-Operating-System/issues/961)
  (closed): the cut to 16 trees, about 270 ns per prediction on the
  Pi 5. A 64-candidate decision, with feature extraction, costs about
  18 µs on the Jetson and 32 µs on the Pi 5 (`bench eviction-decide`).
- [#1534](https://github.com/SLM-OS/SLM-Operating-System/issues/1534):
  the source of the promotion rule. It ended without new training,
  because a simple rule passed its gate in replay.

*Last updated: 25 December 2026*
